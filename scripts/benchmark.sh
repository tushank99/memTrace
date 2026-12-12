#!/usr/bin/env bash
set -euo pipefail

# Benchmark C++17 parser on native Linux filesystem (e.g. ~/memtrace_bench in WSL2, NOT /mnt/c).
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BENCH_DIR="${BENCH_DIR:-$HOME/memtrace_bench}"
BUILD_DIR="${BUILD_DIR:-$BENCH_DIR/build_release}"
NUM_RECORDS="${NUM_RECORDS:-8000000}"
SEED="${SEED:-9001}"
RUNS="${RUNS:-5}"
THREAD_COUNTS=(1 2 4 8)

if [[ "$BENCH_DIR" == /mnt/* ]]; then
  echo "ERROR: BENCH_DIR ($BENCH_DIR) is on a Windows /mnt/ mount, which distorts I/O benchmarks." >&2
  echo "Set BENCH_DIR to a native Linux filesystem path (e.g. \$HOME/memtrace_bench)." >&2
  exit 1
fi

if ! command -v /usr/bin/time >/dev/null 2>&1; then
  echo "ERROR: /usr/bin/time is required for Peak RSS measurement." >&2
  exit 1
fi

mkdir -p "$BENCH_DIR"
export PYTHONPATH="$ROOT_DIR/python"

echo "=== System & Build Info ==="
echo "OS: $(uname -srm)"
echo "Logical CPU cores (nproc): $(nproc)"
if command -v lscpu >/dev/null 2>&1; then
  lscpu | grep -E "Model name|Core\(s\) per socket|Socket\(s\)|CPU\(s\):" || true
fi
free -h | head -n 2
CXX_VER="$(c++ --version | head -n 1)"
echo "Compiler: $CXX_VER"
echo "Benchmark dir: $BENCH_DIR"

echo "=== Building Release Binary (-O3 -DNDEBUG) ==="
cmake -B "$BUILD_DIR" -S "$ROOT_DIR" -DCMAKE_BUILD_TYPE=Release -DMEMTRACE_BUILD_TESTS=OFF
cmake --build "$BUILD_DIR" -j
PARSER_BIN="$BUILD_DIR/memtrace_parser"

TSV_FILE="$BENCH_DIR/bench_${NUM_RECORDS}.tsv"
if [[ ! -f "$TSV_FILE" ]]; then
  echo "=== Generating $NUM_RECORDS synthetic records (seed=$SEED) ==="
  python3 -m memtrace.generator batch --output "$TSV_FILE" --seed "$SEED" --records "$NUM_RECORDS" --batch-id "bench_${SEED}"
fi

FILE_BYTES="$(stat -c%s "$TSV_FILE")"
LINE_COUNT="$(wc -l < "$TSV_FILE")"
echo "Dataset: $TSV_FILE ($LINE_COUNT lines, $FILE_BYTES bytes)"

declare -A MEDIAN_SEC
declare -A MEDIAN_RSS_KB
BASELINE_HASH=""

echo ""
echo "| Threads | Median Time (s) | Throughput (rec/s) | Speedup | Peak RSS (MB) |"
echo "|---:|---:|---:|---:|---:|"

for t in "${THREAD_COUNTS[@]}"; do
  OUT_CSV="$BENCH_DIR/out_t${t}.csv"
  SUM_JSON="$BENCH_DIR/sum_t${t}.json"

  # 1 warm-up run
  "$PARSER_BIN" --input "$TSV_FILE" --output "$OUT_CSV" --summary "$SUM_JSON" --threads "$t" >/dev/null

  # Verify deterministic output hash across all thread counts
  CUR_HASH="$(sha256sum "$OUT_CSV" | awk '{print $1}')"
  if [[ -z "$BASELINE_HASH" ]]; then
    BASELINE_HASH="$CUR_HASH"
  elif [[ "$CUR_HASH" != "$BASELINE_HASH" ]]; then
    echo "ERROR: Output CSV hash mismatch for threads=$t ($CUR_HASH != $BASELINE_HASH)" >&2
    exit 1
  fi

  times=()
  rss_vals=()
  for r in $(seq 1 "$RUNS"); do
    TIME_LOG="$BENCH_DIR/time_t${t}_r${r}.log"
    /usr/bin/time -v -o "$TIME_LOG" \
      "$PARSER_BIN" --input "$TSV_FILE" --output "$OUT_CSV" --summary "$SUM_JSON" --threads "$t" >/dev/null

    python3 - "$SUM_JSON" "$LINE_COUNT" <<'PY'
import json, sys
from pathlib import Path
s = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
expected = int(sys.argv[2])
assert s["valid_records"] + s["malformed_records"] == s["total_lines"] == expected, s
PY

    elapsed_s="$(python3 - "$SUM_JSON" <<'PY'
import json, sys
from pathlib import Path
s = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
print(f"{s['elapsed_ms'] / 1000.0:.6f}")
PY
)"
    rss_kb="$(grep -F "Maximum resident set size" "$TIME_LOG" | awk -F: '{gsub(/ /, "", $2); print $2}')"
    times+=("$elapsed_s")
    rss_vals+=("$rss_kb")
  done

  read -r med_t med_rss_mb tput <<<"$(python3 - "${times[*]}" "${rss_vals[*]}" "$LINE_COUNT" <<'PY'
import statistics, sys
ts = [float(x) for x in sys.argv[1].split()]
rs = [float(x) for x in sys.argv[2].split()]
n = int(sys.argv[3])
mt = statistics.median(ts)
mr = statistics.median(rs) / 1024.0
print(f"{mt:.4f} {mr:.2f} {n / mt:.0f}")
PY
)"
  MEDIAN_SEC[$t]="$med_t"
  MEDIAN_RSS_KB[$t]="$med_rss_mb"
  speedup="$(python3 - "${MEDIAN_SEC[1]}" "$med_t" <<'PY'
import sys
print(f"{float(sys.argv[1]) / float(sys.argv[2]):.2f}x")
PY
)"
  echo "| $t | $med_t | $tput | $speedup | $med_rss_mb |"
done
