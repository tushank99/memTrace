"""FastAPI application exposing MemTrace telemetry reports and regressions."""

from __future__ import annotations

import hmac
import os
import time
from contextlib import asynccontextmanager
from typing import List, Optional

from fastapi import FastAPI, Header, HTTPException, Query, Request, status
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import JSONResponse

from memtrace.api.db import BatchRepository, DuplicateBatchError
from memtrace.api.schemas import (
    BATCH_ID_PATTERN,
    BatchCreateRequest,
    BatchListResponse,
    BatchRecordResponse,
    HealthResponse,
    RegressionSummaryItem,
)

MAX_POST_BYTES = 2 * 1024 * 1024  # 2 MB cap on POST /batches payload


def _parse_cors_origins(raw: Optional[str]) -> List[str]:
    source = raw if raw is not None else os.environ.get(
        "CORS_ORIGINS",
        "http://localhost:5173,http://127.0.0.1:5173",
    )
    origins: List[str] = []
    for item in source.split(","):
        cleaned = item.strip().rstrip("/")
        if cleaned and cleaned != "*":
            origins.append(cleaned)
    return origins


def create_app(
    repo: Optional[BatchRepository] = None,
    ingest_api_key: Optional[str] = None,
    cors_origins: Optional[List[str]] = None,
) -> FastAPI:
    repository = repo or BatchRepository()
    resolved_key = (
        ingest_api_key
        if ingest_api_key is not None
        else os.environ.get("INGEST_API_KEY", "").strip()
    )
    is_prod = os.environ.get("ENVIRONMENT", "").strip().lower() == "production"
    allowed_origins = cors_origins if cors_origins is not None else _parse_cors_origins(None)

    @asynccontextmanager
    async def lifespan(app: FastAPI):
        app.state.repo = repository
        if repo is None:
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
        version="0.2.0",
        lifespan=lifespan,
    )
    app.state.repo = repository

    if allowed_origins:
        app.add_middleware(
            CORSMiddleware,
            allow_origins=allowed_origins,
            allow_credentials=False,
            allow_methods=["GET", "POST", "OPTIONS"],
            allow_headers=["Content-Type", "X-API-Key"],
        )

    @app.middleware("http")
    async def limit_post_payload(request: Request, call_next):
        if request.method == "POST":
            content_length = request.headers.get("content-length")
            if content_length is not None:
                try:
                    if int(content_length) > MAX_POST_BYTES:
                        return JSONResponse(
                            status_code=status.HTTP_413_CONTENT_TOO_LARGE,
                            content={"detail": f"Payload exceeds {MAX_POST_BYTES} bytes limit"},
                        )
                except ValueError:
                    return JSONResponse(
                        status_code=status.HTTP_400_BAD_REQUEST,
                        content={"detail": "Invalid Content-Length header"},
                    )
            body = await request.body()
            if len(body) > MAX_POST_BYTES:
                return JSONResponse(
                    status_code=status.HTTP_413_CONTENT_TOO_LARGE,
                    content={"detail": f"Payload exceeds {MAX_POST_BYTES} bytes limit"},
                )
        return await call_next(request)

    @app.get("/health", response_model=HealthResponse, status_code=status.HTTP_200_OK)
    def health_check(request: Request):
        db: BatchRepository = request.app.state.repo
        if not db.check_health():
            return JSONResponse(
                status_code=status.HTTP_503_SERVICE_UNAVAILABLE,
                content={"status": "degraded", "api": "ok", "database": "unreachable"},
            )
        return HealthResponse(status="ok", api="ok", database="connected")

    @app.post(
        "/batches",
        response_model=BatchRecordResponse,
        status_code=status.HTTP_201_CREATED,
    )
    def create_batch(
        payload: BatchCreateRequest,
        request: Request,
        x_api_key: Optional[str] = Header(default=None, alias="X-API-Key"),
    ) -> BatchRecordResponse:
        if is_prod and not resolved_key:
            raise HTTPException(
                status_code=status.HTTP_503_SERVICE_UNAVAILABLE,
                detail="Ingestion API key is not configured",
            )
        if resolved_key:
            if not x_api_key:
                raise HTTPException(
                    status_code=status.HTTP_401_UNAUTHORIZED,
                    detail="Missing X-API-Key header",
                )
            if not hmac.compare_digest(x_api_key, resolved_key):
                raise HTTPException(
                    status_code=status.HTTP_403_FORBIDDEN,
                    detail="Invalid X-API-Key header",
                )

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

    @app.get("/batches", response_model=BatchListResponse)
    def list_batches(
        request: Request,
        limit: int = Query(50, ge=1, le=100),
        offset: int = Query(0, ge=0),
        regression_only: bool = Query(False),
    ) -> BatchListResponse:
        db: BatchRepository = request.app.state.repo
        res = db.list_batches(limit=limit, offset=offset, regression_only=regression_only)
        return BatchListResponse(**res)

    @app.get("/batches/{batch_id}/report", response_model=BatchRecordResponse)
    def get_batch_report(batch_id: str, request: Request) -> BatchRecordResponse:
        if not BATCH_ID_PATTERN.match(batch_id):
            raise HTTPException(
                status_code=status.HTTP_422_UNPROCESSABLE_CONTENT,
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
        limit: int = Query(50, ge=1, le=100),
        offset: int = Query(0, ge=0),
    ) -> List[RegressionSummaryItem]:
        db: BatchRepository = request.app.state.repo
        rows = db.list_regressions(limit=limit, offset=offset)
        return [RegressionSummaryItem(**row) for row in rows]

    return app


app = create_app()
