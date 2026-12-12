"""Unit tests for FastAPI endpoints using an in-memory repository."""

from datetime import datetime, timezone
from typing import Any, Dict, List, Optional

from fastapi.testclient import TestClient

from memtrace.api.app import create_app
from memtrace.api.db import DuplicateBatchError


class FakeRepo:
    def __init__(self) -> None:
        self.rows: Dict[str, Dict[str, Any]] = {}
        self.healthy = True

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
        row = {
            "batch_id": batch_id,
            "created_at": datetime.now(timezone.utc),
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
        regs.sort(key=lambda x: x["created_at"], reverse=True)
        return regs[offset : offset + limit]


def test_api_health_and_crud_lifecycle() -> None:
    repo = FakeRepo()
    with TestClient(create_app(repo=repo)) as client:
        _run_crud_assertions(client)


def _run_crud_assertions(client: TestClient) -> None:
    r = client.get("/health")
    assert r.status_code == 200
    assert r.json() == {"status": "ok", "database": "connected"}

    payload_clean = {
        "batch_id": "clean_batch_01",
        "valid_records": 60000,
        "total_lines": 60000,
        "malformed_records": 0,
        "regression_detected": False,
        "report_json": {"batch_id": "clean_batch_01", "fault_flags": []},
    }
    res = client.post("/batches", json=payload_clean)
    assert res.status_code == 201
    assert res.json()["valid_records"] == 60000
    assert res.json()["total_lines"] == 60000

    # Duplicate batch_id must return 409 Conflict
    dup = client.post("/batches", json=payload_clean)
    assert dup.status_code == 409

    # Faulty batch
    payload_fault = {
        "batch_id": "fault_batch_01",
        "valid_records": 59990,
        "total_lines": 60000,
        "malformed_records": 10,
        "regression_detected": True,
        "report_json": {"batch_id": "fault_batch_01", "fault_flags": ["STUCK_BANK"]},
    }
    res2 = client.post("/batches", json=payload_fault)
    assert res2.status_code == 201

    rep = client.get("/batches/fault_batch_01/report")
    assert rep.status_code == 200
    assert rep.json()["regression_detected"] is True

    missing = client.get("/batches/does_not_exist/report")
    assert missing.status_code == 404

    bad_id = client.get("/batches/bad$id/report")
    assert bad_id.status_code == 422

    regs = client.get("/regressions")
    assert regs.status_code == 200
    data = regs.json()
    assert len(data) == 1
    assert data[0]["batch_id"] == "fault_batch_01"
    assert data[0]["fault_flags"] == ["STUCK_BANK"]


def test_api_health_503_when_db_down() -> None:
    repo = FakeRepo()
    repo.healthy = False
    with TestClient(create_app(repo=repo)) as client:
        r = client.get("/health")
        assert r.status_code == 503
