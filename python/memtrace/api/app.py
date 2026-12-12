"""FastAPI application exposing MemTrace telemetry reports and regressions."""

from __future__ import annotations

import time
from contextlib import asynccontextmanager
from typing import List, Optional

from fastapi import FastAPI, HTTPException, Query, Request, status

from memtrace.api.db import BatchRepository, DuplicateBatchError
from memtrace.api.schemas import (
    BATCH_ID_PATTERN,
    BatchCreateRequest,
    BatchRecordResponse,
    HealthResponse,
    RegressionSummaryItem,
)


def create_app(repo: Optional[BatchRepository] = None) -> FastAPI:
    repository = repo or BatchRepository()

    @asynccontextmanager
    async def lifespan(app: FastAPI):
        app.state.repo = repository
        if repo is None:
            # Retry connection briefly in case PostgreSQL container is still finishing startup
            last_err: Optional[Exception] = None
            for _ in range(15):
                try:
                    repository.open()
                    repository.init_schema()
                    last_err = None
                    break
                except Exception as exc:
                    last_err = exc
                    time.sleep(1.0)
            if last_err is not None:
                raise last_err
        yield
        if repo is None:
            repository.close()

    app = FastAPI(
        title="MemTrace Telemetry API",
        version="0.1.0",
        lifespan=lifespan,
    )
    app.state.repo = repository

    @app.get("/health", response_model=HealthResponse, status_code=status.HTTP_200_OK)
    def health_check(request: Request) -> HealthResponse:
        db: BatchRepository = request.app.state.repo
        if not db.check_health():
            raise HTTPException(
                status_code=status.HTTP_503_SERVICE_UNAVAILABLE,
                detail="Database unreachable",
            )
        return HealthResponse(status="ok", database="connected")

    @app.post(
        "/batches",
        response_model=BatchRecordResponse,
        status_code=status.HTTP_201_CREATED,
    )
    def create_batch(payload: BatchCreateRequest, request: Request) -> BatchRecordResponse:
        db: BatchRepository = request.app.state.repo
        try:
            created = db.insert_batch(
                batch_id=payload.batch_id,
                valid_records=payload.valid_records,
                total_lines=payload.total_lines,
                malformed_records=payload.malformed_records,
                regression_detected=payload.regression_detected,
                report_json=payload.report_json,
            )
        except DuplicateBatchError as exc:
            raise HTTPException(
                status_code=status.HTTP_409_CONFLICT,
                detail=str(exc),
            ) from exc
        return BatchRecordResponse(**created)

    @app.get("/batches/{batch_id}/report", response_model=BatchRecordResponse)
    def get_batch_report(batch_id: str, request: Request) -> BatchRecordResponse:
        if not BATCH_ID_PATTERN.match(batch_id):
            raise HTTPException(
                status_code=status.HTTP_422_UNPROCESSABLE_ENTITY,
                detail="Invalid batch_id format",
            )
        db: BatchRepository = request.app.state.repo
        record = db.get_batch_report(batch_id)
        if record is None:
            raise HTTPException(
                status_code=status.HTTP_404_NOT_FOUND,
                detail=f"Batch '{batch_id}' not found",
            )
        return BatchRecordResponse(**record)

    @app.get("/regressions", response_model=List[RegressionSummaryItem])
    def list_regressions(
        request: Request,
        limit: int = Query(50, ge=1, le=500),
        offset: int = Query(0, ge=0),
    ) -> List[RegressionSummaryItem]:
        db: BatchRepository = request.app.state.repo
        rows = db.list_regressions(limit=limit, offset=offset)
        return [RegressionSummaryItem(**row) for row in rows]

    return app


app = create_app()
