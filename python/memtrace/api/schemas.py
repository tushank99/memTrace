"""Pydantic schemas for MemTrace REST API."""

from __future__ import annotations

import math
import re
from datetime import datetime
from typing import Any, Dict, List, Optional

from pydantic import BaseModel, Field, field_validator

BATCH_ID_PATTERN = re.compile(r"^[A-Za-z0-9_-]{1,64}$")


def _check_finite_recursive(val: Any) -> Any:
    if isinstance(val, float) and not math.isfinite(val):
        raise ValueError("Non-finite float values (NaN/Inf) are not allowed")
    if isinstance(val, dict):
        for v in val.values():
            _check_finite_recursive(v)
    elif isinstance(val, list):
        for v in val:
            _check_finite_recursive(v)
    return val


class BatchCreateRequest(BaseModel):
    batch_id: str = Field(..., min_length=1, max_length=64)
    valid_records: int = Field(..., ge=0)
    total_lines: int = Field(..., ge=0)
    malformed_records: int = Field(..., ge=0)
    regression_detected: bool
    report_json: Dict[str, Any]

    @field_validator("batch_id")
    @classmethod
    def validate_batch_id(cls, v: str) -> str:
        if not BATCH_ID_PATTERN.match(v):
            raise ValueError("batch_id must match ^[A-Za-z0-9_-]{1,64}$")
        return v

    @field_validator("report_json")
    @classmethod
    def validate_finite_report(cls, v: Dict[str, Any]) -> Dict[str, Any]:
        _check_finite_recursive(v)
        return v


class BatchRecordResponse(BaseModel):
    batch_id: str
    created_at: datetime
    valid_records: int
    total_lines: int
    malformed_records: int
    regression_detected: bool
    report_json: Dict[str, Any]


class BatchSummaryItem(BaseModel):
    batch_id: str
    created_at: datetime
    valid_records: int
    total_lines: int
    malformed_records: int
    regression_detected: bool
    data_quality_warning: bool
    insufficient_data: bool
    p99_ns: Optional[float]
    uncorrectable_ecc_rate: Optional[float]
    p99_baseline_mean_ns: Optional[float]
    baseline_id: Optional[str]
    fault_flags: List[str]


class BatchListResponse(BaseModel):
    items: List[BatchSummaryItem]
    total: int
    evaluated_total: int
    regressions_total: int
    limit: int
    offset: int


class RegressionSummaryItem(BaseModel):
    batch_id: str
    created_at: datetime
    valid_records: int
    total_lines: int
    malformed_records: int
    fault_flags: List[str]


class HealthResponse(BaseModel):
    status: str
    api: str
    database: str
