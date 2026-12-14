#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT_DIR/build}"
PARSER_BIN="${PARSER_BIN:-$BUILD_DIR/memtrace_parser}"
WORK_DIR="${WORK_DIR:-$ROOT_DIR/outputs/pipeline_run}"
THREADS="${THREADS:-4}"
RECORDS="${RECORDS:-60000}"
API_URL="${API_URL:-http://127.0.0.1:8000}"
POST_TO_API="${POST_TO_API:-0}"

RUN_TS="$(date -u +%Y%m%dT%H%M%SZ)"
CLEAN_SEED="${CLEAN_SEED:-501}"
FAULT_SEED="${FAULT_SEED:-502}"
CLEAN_BATCH_ID="${CLEAN_BATCH_ID:-clean_${CLEAN_SEED}_${RUN_TS}}"
FAULT_BATCH_ID="${FAULT_BATCH_ID:-fault_${FAULT_SEED}_${RUN_TS}}"

export PYTHONPATH="$ROOT_DIR/python"

if [[ ! -x "$PARSER_BIN" ]]; then
  echo "[memtrace] Building C++17 parser (Release)..."
  cmake -B "$BUILD_DIR" -S "$ROOT_DIR" -DCMAKE_BUILD_TYPE=Release -DMEMTRACE_BUILD_TESTS=OFF
  cmake --build "$BUILD_DIR" -j
fi

mkdir -p "$WORK_DIR/baseline" "$WORK_DIR/batches"

BASELINE_JSON="$WORK_DIR/golden_baseline.json"
if [[ ! -f "$BASELINE_JSON" ]]; then
  echo "[memtrace] Fitting golden baseline across 10 clean batches ($RECORDS records each)..."
  python3 -m memtrace.generator suite --split baseline --out-dir "$WORK_DIR/baseline" --records "$RECORDS"
  BASE_CSVS=()
  for tsv in "$WORK_DIR"/baseline/baseline_*.tsv; do
    csv="${tsv%.tsv}.csv"
    "$PARSER_BIN" --input "$tsv" --output "$csv" --threads "$THREADS" >/dev/null
    BASE_CSVS+=("$csv")
  done
  python3 -m memtrace.baseline --csvs "${BASE_CSVS[@]}" --output "$BASELINE_JSON"
fi

run_single_batch() {
  local batch_id="$1"
  local seed="$2"
  shift 2
  local faults=("$@")

  local tsv="$WORK_DIR/batches/${batch_id}.tsv"
  local csv="$WORK_DIR/batches/${batch_id}.csv"
  local sum="$WORK_DIR/batches/${batch_id}.summary.json"
  local rep="$WORK_DIR/batches/${batch_id}.report.json"

  echo "[memtrace] Generating batch '$batch_id' (seed=$seed, faults=${faults[*]:-none})..."
  if [[ ${#faults[@]} -gt 0 ]]; then
    python3 -m memtrace.generator batch --output "$tsv" --seed "$seed" --records "$RECORDS" --batch-id "$batch_id" --faults "${faults[@]}"
  else
    python3 -m memtrace.generator batch --output "$tsv" --seed "$seed" --records "$RECORDS" --batch-id "$batch_id"
  fi

  "$PARSER_BIN" --input "$tsv" --output "$csv" --summary "$sum" --threads "$THREADS"

  python3 - "$tsv" "$sum" <<'PY'
import json, sys
from pathlib import Path
tsv_lines = sum(1 for _ in Path(sys.argv[1]).open("rb"))
s = json.loads(Path(sys.argv[2]).read_text(encoding="utf-8"))
assert s["valid_records"] + s["malformed_records"] == s["total_lines"], "Summary count mismatch"
assert s["total_lines"] == tsv_lines, f"Line count mismatch: {s['total_lines']} != {tsv_lines}"
print(f"  Parsed {s['valid_records']}/{s['total_lines']} valid lines in {s['elapsed_ms']:.2f} ms ({s['records_per_sec']:.0f} rec/s)")
PY

  python3 -m memtrace.analyzer --csv "$csv" --baseline "$BASELINE_JSON" --batch-id "$batch_id" --summary "$sum" --output "$rep"

  if [[ "$POST_TO_API" == "1" ]]; then
    python3 - "$rep" "$API_URL" <<'PY'
import json, os, sys, urllib.request
from pathlib import Path

rep = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
api = sys.argv[2].rstrip("/")
api_key = os.environ.get("INGEST_API_KEY", "").strip()

with urllib.request.urlopen(f"{api}/health", timeout=10) as h:
    if h.status != 200:
        raise RuntimeError(f"API healthcheck failed: {h.status}")

payload = {
    "batch_id": rep["batch_id"],
    "valid_records": rep["valid_records"],
    "total_lines": rep["total_lines"],
    "malformed_records": rep["malformed_records"],
    "regression_detected": rep["regression_detected"],
    "report_json": rep,
}
headers = {"Content-Type": "application/json"}
if api_key:
    headers["X-API-Key"] = api_key
req = urllib.request.Request(
    f"{api}/batches",
    data=json.dumps(payload, allow_nan=False).encode("utf-8"),
    headers=headers,
    method="POST",
)
with urllib.request.urlopen(req, timeout=15) as resp:
    print(f"  POST /batches -> HTTP {resp.status} (batch_id={rep['batch_id']})")
PY
  fi
}

run_single_batch "$CLEAN_BATCH_ID" "$CLEAN_SEED"
run_single_batch "$FAULT_BATCH_ID" "$FAULT_SEED" stuck_bank latency_regression

echo "[memtrace] Pipeline finished. Reports in $WORK_DIR/batches/"
