"""PostgreSQL persistence layer for MemTrace (single 'batches' table)."""

from __future__ import annotations

import json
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
    ON batches (regression_detected, created_at DESC);
"""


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
        # Strict JSON serialization check (forbids NaN/Infinity before DB JSONB cast)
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

    def list_regressions(self, limit: int = 50, offset: int = 0) -> List[Dict[str, Any]]:
        sql = """
            SELECT id, created_at, valid_records, total_lines, malformed_records,
                   COALESCE(report_json->'fault_flags', '[]'::jsonb)
            FROM batches
            WHERE regression_detected = TRUE
            ORDER BY created_at DESC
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
