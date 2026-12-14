"""Unit tests for FastAPI endpoints using an in-memory repository."""

from datetime import datetime, timedelta, timezone
from typing import Any, Dict, List, Optional

from fastapi.testclient import TestClient

from memtrace.api.app import create_app
from memtrace.api.db import DuplicateBatchError


class FakeRepo:
    def __init__(self) -> None:
        self.rows: Dict[str, Dict[str, Any]] = {}
        self.healthy = True
        self._seq = 0

    def check_health(self) -> bool:
        return self.healthy

    def insert_batch(
        self,
        batch_id: str,
        valid_records: int,
        total_lines: int,
        malformed_records: int,
        regression_detected: bool,
        report_json: Dict[str, Any],
    ) -> Dict[str, Any]:
        if batch_id in self.rows:
            raise DuplicateBatchError(f"Batch '{batch_id}' already exists")
        self._seq += 1
        row = {
            "batch_id": batch_id,
            "created_at": datetime(2026, 12, 14, 12, 0, 0, tzinfo=timezone.utc)
            + timedelta(seconds=self._seq),
            "valid_records": valid_records,
            "total_lines": total_lines,
            "malformed_records": malformed_records,
            "regression_detected": regression_detected,
            "report_json": report_json,
        }
        self.rows[batch_id] = row
        return row

    def get_batch_report(self, batch_id: str) -> Optional[Dict[str, Any]]:
        return self.rows.get(batch_id)

    def list_batches(
        self,
        limit: int = 50,
        offset: int = 0,
        regression_only: bool = False,
    ) -> Dict[str, Any]:
        all_rows = sorted(
            self.rows.values(),
            key=lambda r: (r["created_at"], r["batch_id"]),
            reverse=True,
        )
        evaluated_total = sum(
            1 for r in all_rows if not bool(r["report_json"].get("insufficient_data", False))
        )
        regressions_total = sum(1 for r in all_rows if r["regression_detected"])
        filtered = [r for r in all_rows if r["regression_detected"]] if regression_only else all_rows
        page = filtered[offset : offset + limit]
        items = [
            {
                "batch_id": r["batch_id"],
                "created_at": r["created_at"],
                "valid_records": r["valid_records"],
                "total_lines": r["total_lines"],
                "malformed_records": r["malformed_records"],
                "regression_detected": r["regression_detected"],
                "data_quality_warning": bool(r["report_json"].get("data_quality_warning", False)),
                "insufficient_data": bool(r["report_json"].get("insufficient_data", False)),
                "p99_ns": r["report_json"].get("metrics", {}).get("p99_ns"),
                "uncorrectable_ecc_rate": r["report_json"]
                .get("metrics", {})
                .get("uncorrectable_ecc_rate"),
                "p99_baseline_mean_ns": r["report_json"]
                .get("baseline_comparison", {})
                .get("p99_baseline_mean_ns"),
                "baseline_id": r["report_json"].get("baseline_id"),
                "fault_flags": r["report_json"].get("fault_flags", []),
            }
            for r in page
        ]
        return {
            "items": items,
            "total": len(filtered),
            "evaluated_total": evaluated_total,
            "regressions_total": regressions_total,
            "limit": limit,
            "offset": offset,
        }

    def list_regressions(self, limit: int = 50, offset: int = 0) -> List[Dict[str, Any]]:
        regs = [
            {
                "batch_id": r["batch_id"],
                "created_at": r["created_at"],
                "valid_records": r["valid_records"],
                "total_lines": r["total_lines"],
                "malformed_records": r["malformed_records"],
                "fault_flags": r["report_json"].get("fault_flags", []),
            }
            for r in self.rows.values()
            if r["regression_detected"]
        ]
        regs.sort(key=lambda x: (x["created_at"], x["batch_id"]), reverse=True)
        return regs[offset : offset + limit]


def test_api_health_and_crud_lifecycle() -> None:
    repo = FakeRepo()
    with TestClient(create_app(repo=repo, ingest_api_key="secret-test-key")) as client:
        r = client.get("/health")
        assert r.status_code == 200
        assert r.json() == {"status": "ok", "api": "ok", "database": "connected"}

        payload_clean = {
            "batch_id": "clean_batch_01",
            "valid_records": 60000,
            "total_lines": 60000,
            "malformed_records": 0,
            "regression_detected": False,
            "report_json": {
                "batch_id": "clean_batch_01",
                "baseline_id": "golden_10b_abc",
                "fault_flags": [],
                "data_quality_warning": False,
                "insufficient_data": False,
                "metrics": {"p99_ns": 84.0, "uncorrectable_ecc_rate": 0.0},
                "baseline_comparison": {"p99_baseline_mean_ns": 85.0},
            },
        }

        # Auth check on POST /batches
        assert client.post("/batches", json=payload_clean).status_code == 401
        assert (
            client.post(
                "/batches", json=payload_clean, headers={"X-API-Key": "wrong"}
            ).status_code
            == 403
        )

        headers = {"X-API-Key": "secret-test-key"}
        res = client.post("/batches", json=payload_clean, headers=headers)
        assert res.status_code == 201
        assert res.json()["valid_records"] == 60000

        # Duplicate batch_id must return 409 Conflict
        assert client.post("/batches", json=payload_clean, headers=headers).status_code == 409

        # Faulty batch + unevaluated data-warning batch
        payload_fault = {
            "batch_id": "fault_batch_01",
            "valid_records": 59990,
            "total_lines": 60000,
            "malformed_records": 10,
            "regression_detected": True,
            "report_json": {
                "batch_id": "fault_batch_01",
                "baseline_id": "golden_10b_abc",
                "fault_flags": ["STUCK_BANK"],
                "data_quality_warning": False,
                "insufficient_data": False,
                "metrics": {"p99_ns": 180.0, "uncorrectable_ecc_rate": 0.002},
                "baseline_comparison": {"p99_baseline_mean_ns": 85.0},
            },
        }
        assert client.post("/batches", json=payload_fault, headers=headers).status_code == 201

        payload_uneval = {
            "batch_id": "uneval_batch_01",
            "valid_records": 0,
            "total_lines": 20,
            "malformed_records": 20,
            "regression_detected": False,
            "report_json": {
                "batch_id": "uneval_batch_01",
                "baseline_id": "golden_10b_abc",
                "fault_flags": [],
                "data_quality_warning": True,
                "insufficient_data": True,
                "metrics": {"p99_ns": None, "uncorrectable_ecc_rate": None},
                "baseline_comparison": {},
            },
        }
        assert client.post("/batches", json=payload_uneval, headers=headers).status_code == 201

        listed = client.get("/batches?limit=10&offset=0")
        assert listed.status_code == 200
        body = listed.json()
        assert body["total"] == 3
        assert body["evaluated_total"] == 2
        assert body["regressions_total"] == 1
        assert [i["batch_id"] for i in body["items"]] == [
            "uneval_batch_01",
            "fault_batch_01",
            "clean_batch_01",
        ]
        assert body["items"][0]["p99_ns"] is None

        only_reg = client.get("/batches?regression_only=true")
        assert only_reg.status_code == 200
        assert len(only_reg.json()["items"]) == 1

        beyond = client.get("/batches?offset=100")
        assert beyond.status_code == 200
        assert beyond.json()["items"] == []

        rep = client.get("/batches/fault_batch_01/report")
        assert rep.status_code == 200
        assert rep.json()["regression_detected"] is True

        assert client.get("/batches/does_not_exist/report").status_code == 404
        assert client.get("/batches/bad$id/report").status_code == 422

        regs = client.get("/regressions")
        assert regs.status_code == 200
        assert len(regs.json()) == 1


def test_api_health_503_when_db_down() -> None:
    repo = FakeRepo()
    repo.healthy = False
    with TestClient(create_app(repo=repo)) as client:
        r = client.get("/health")
        assert r.status_code == 503
        assert r.json() == {"status": "degraded", "api": "ok", "database": "unreachable"}


def test_api_rejects_oversized_payload() -> None:
    repo = FakeRepo()
    with TestClient(create_app(repo=repo)) as client:
        huge = {"batch_id": "b1", "pad": "x" * (2 * 1024 * 1024 + 64)}
        r = client.post("/batches", json=huge)
        assert r.status_code == 413
