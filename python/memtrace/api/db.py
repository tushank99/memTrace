"""PostgreSQL persistence layer for MemTrace (single 'batches' table)."""

from __future__ import annotations

import json
import math
import os
from typing import Any, Dict, List, Optional

from psycopg import errors as pg_errors
from psycopg.types.json import Jsonb
from psycopg_pool import ConnectionPool

SCHEMA_SQL = """
CREATE TABLE IF NOT EXISTS batches (
    id TEXT PRIMARY KEY,
    created_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    valid_records BIGINT NOT NULL CHECK (valid_records >= 0),
    total_lines BIGINT NOT NULL CHECK (total_lines >= 0),
    malformed_records BIGINT NOT NULL CHECK (malformed_records >= 0),
    regression_detected BOOLEAN NOT NULL DEFAULT FALSE,
    report_json JSONB NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_batches_regression_created
    ON batches (regression_detected, created_at DESC, id DESC);

CREATE INDEX IF NOT EXISTS idx_batches_created_id
    ON batches (created_at DESC, id DESC);
"""


def _finite_float(val: Any) -> Optional[float]:
    if val is None:
        return None
    f = float(val)
    return f if math.isfinite(f) else None


class DuplicateBatchError(Exception):
    """Raised when inserting a batch_id that already exists."""


class BatchRepository:
    def __init__(self, dsn: Optional[str] = None) -> None:
        self.dsn = dsn or os.environ.get(
            "DATABASE_URL",
            "postgresql://memtrace:memtrace@localhost:5432/memtrace",
        )
        self.pool = ConnectionPool(conninfo=self.dsn, min_size=1, max_size=5, open=False)

    def open(self) -> None:
        self.pool.open(wait=True, timeout=10.0)

    def close(self) -> None:
        self.pool.close()

    def init_schema(self) -> None:
        with self.pool.connection() as conn:
            with conn.cursor() as cur:
                cur.execute(SCHEMA_SQL)
            conn.commit()

    def check_health(self) -> bool:
        try:
            with self.pool.connection() as conn:
                with conn.cursor() as cur:
                    cur.execute("SELECT 1;")
                    cur.fetchone()
            return True
        except Exception:
            return False

    def insert_batch(
        self,
        batch_id: str,
        valid_records: int,
        total_lines: int,
        malformed_records: int,
        regression_detected: bool,
        report_json: Dict[str, Any],
    ) -> Dict[str, Any]:
        serialized = json.dumps(report_json, allow_nan=False)
        parsed_safe = json.loads(serialized)

        sql = """
            INSERT INTO batches (
                id, valid_records, total_lines, malformed_records, regression_detected, report_json
            )
            VALUES (%s, %s, %s, %s, %s, %s)
            RETURNING id, created_at, valid_records, total_lines, malformed_records, regression_detected, report_json;
        """
        try:
            with self.pool.connection() as conn:
                with conn.cursor() as cur:
                    cur.execute(
                        sql,
                        (
                            batch_id,
                            valid_records,
                            total_lines,
                            malformed_records,
                            regression_detected,
                            Jsonb(parsed_safe),
                        ),
                    )
                    row = cur.fetchone()
                conn.commit()
        except pg_errors.UniqueViolation as exc:
            raise DuplicateBatchError(f"Batch '{batch_id}' already exists") from exc

        return {
            "batch_id": row[0],
            "created_at": row[1],
            "valid_records": row[2],
            "total_lines": row[3],
            "malformed_records": row[4],
            "regression_detected": row[5],
            "report_json": row[6],
        }

    def get_batch_report(self, batch_id: str) -> Optional[Dict[str, Any]]:
        sql = """
            SELECT id, created_at, valid_records, total_lines, malformed_records, regression_detected, report_json
            FROM batches
            WHERE id = %s;
        """
        with self.pool.connection() as conn:
            with conn.cursor() as cur:
                cur.execute(sql, (batch_id,))
                row = cur.fetchone()
        if row is None:
            return None
        return {
            "batch_id": row[0],
            "created_at": row[1],
            "valid_records": row[2],
            "total_lines": row[3],
            "malformed_records": row[4],
            "regression_detected": row[5],
            "report_json": row[6],
        }

    def list_batches(
        self,
        limit: int = 50,
        offset: int = 0,
        regression_only: bool = False,
    ) -> Dict[str, Any]:
        counts_sql = """
            SELECT
                COUNT(*)::bigint,
                COUNT(*) FILTER (
                    WHERE NOT COALESCE((report_json->>'insufficient_data')::boolean, FALSE)
                )::bigint,
                COUNT(*) FILTER (WHERE regression_detected = TRUE)::bigint
            FROM batches;
        """
        where_clause = "WHERE regression_detected = TRUE" if regression_only else ""
        items_sql = f"""
            SELECT
                id,
                created_at,
                valid_records,
                total_lines,
                malformed_records,
                regression_detected,
                COALESCE((report_json->>'data_quality_warning')::boolean, FALSE) AS data_quality_warning,
                COALESCE((report_json->>'insufficient_data')::boolean, FALSE) AS insufficient_data,
                (report_json->'metrics'->>'p99_ns')::double precision AS p99_ns,
                (report_json->'metrics'->>'uncorrectable_ecc_rate')::double precision AS uncorrectable_ecc_rate,
                (report_json->'baseline_comparison'->>'p99_baseline_mean_ns')::double precision AS p99_baseline_mean_ns,
                report_json->>'baseline_id' AS baseline_id,
                COALESCE(report_json->'fault_flags', '[]'::jsonb) AS fault_flags
            FROM batches
            {where_clause}
            ORDER BY created_at DESC, id DESC
            LIMIT %s OFFSET %s;
        """
        with self.pool.connection() as conn:
            with conn.cursor() as cur:
                cur.execute(counts_sql)
                total_all, evaluated_total, regressions_total = cur.fetchone()
                cur.execute(items_sql, (limit, offset))
                rows = cur.fetchall()

        total_filtered = int(regressions_total if regression_only else total_all)
        items = [
            {
                "batch_id": r[0],
                "created_at": r[1],
                "valid_records": int(r[2]),
                "total_lines": int(r[3]),
                "malformed_records": int(r[4]),
                "regression_detected": bool(r[5]),
                "data_quality_warning": bool(r[6]),
                "insufficient_data": bool(r[7]),
                "p99_ns": _finite_float(r[8]),
                "uncorrectable_ecc_rate": _finite_float(r[9]),
                "p99_baseline_mean_ns": _finite_float(r[10]),
                "baseline_id": r[11],
                "fault_flags": list(r[12]) if r[12] is not None else [],
            }
            for r in rows
        ]
        return {
            "items": items,
            "total": total_filtered,
            "evaluated_total": int(evaluated_total),
            "regressions_total": int(regressions_total),
            "limit": limit,
            "offset": offset,
        }

    def list_regressions(self, limit: int = 50, offset: int = 0) -> List[Dict[str, Any]]:
        sql = """
            SELECT id, created_at, valid_records, total_lines, malformed_records,
                   COALESCE(report_json->'fault_flags', '[]'::jsonb)
            FROM batches
            WHERE regression_detected = TRUE
            ORDER BY created_at DESC, id DESC
            LIMIT %s OFFSET %s;
        """
        with self.pool.connection() as conn:
            with conn.cursor() as cur:
                cur.execute(sql, (limit, offset))
                rows = cur.fetchall()
        return [
            {
                "batch_id": r[0],
                "created_at": r[1],
                "valid_records": r[2],
                "total_lines": r[3],
                "malformed_records": r[4],
                "fault_flags": list(r[5]) if r[5] is not None else [],
            }
            for r in rows
        ]
