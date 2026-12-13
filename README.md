# MemTrace

**Memory Test Telemetry & Automated Regression Analysis Engine**

MemTrace ingests simulated DRAM/HBM test telemetry through a **multithreaded C++17 parser**, runs statistical regression detection and failure-signature classification in **Python (Pandas/NumPy)** against a multi-batch **golden baseline**, persists reports in **PostgreSQL (JSONB)** via **FastAPI**, and verifies every change with **GoogleTest**, **pytest**, and **GitHub Actions**.

---

## Architecture

![MemTrace Architecture](docs/architecture.jpg)

---

## Core Pipeline

1. **C++17 Telemetry Ingestion & Time-Bucketed Index (`memtrace_parser`, `memtrace_query`)**
   - Splits input files into newline-aligned byte ranges across worker threads (`std::thread`), preserving deterministic output ordering and ensuring `\r\n` boundaries and EOF lines without trailing newlines are never split or duplicated.
   - Parses records zero-copy with `std::string_view` and strict `std::from_chars` validation (full-slice consumption, finite floats, bounded line length `<= 4096` bytes) plus lock-free arithmetic UTC `epoch_ms` conversion.
   - Streams validated rows into bounded per-worker buffers/spill files to keep Peak RSS flat, while categorizing malformed lines by failure reason without crashing.
   - Optionally builds a parallel **Structure-of-Arrays (SoA)** `TimeIndex` (`--index <path.idx>`) per worker and merges buckets deterministically, validating non-decreasing timestamps across chunk boundaries and storing per-bucket byte offsets plus per-bank `count`, `min/max latency_ns`, and ECC counts.
   - `memtrace_query` binary-searches bucket start times (`std::lower_bound` / `std::upper_bound`), answers covered middle buckets from stored SoA aggregates in $O(1)$ per bucket, and scans only the two edge buckets on disk.

2. **Verification, Regression Detection & Failure Signatures (`python/memtrace`)**
   - Computes global correctable/uncorrectable ECC rates, latency quantiles (`P50`, `P95`, `P99`), per-bank error rates (`min_bank_samples >= 30`), and high-temperature (`>= 80 °C`) vs. normal-temperature error deltas alongside Pearson correlation.
   - Guards against zero-variance baselines (using absolute floors when baseline `std == 0`), insufficient sample counts, and non-finite (`NaN`/`Inf`) JSON values.
   - Groups recurring faults into hardware signatures (`stack:channel:bank:ecc_status`) and parser quality signatures (`parser:<reason>`).

3. **REST API & Storage (`FastAPI` + `PostgreSQL`)**
   - Single `batches` table (`id`, `created_at`, `valid_records`, `total_lines`, `malformed_records`, `regression_detected`, `report_json` as `JSONB`) with parameterized queries via `psycopg`.
   - Endpoints: `GET /health`, `POST /batches` (`201 Created` / `409 Conflict` on duplicate IDs), `GET /batches/{id}/report`, and `GET /regressions`.

---

## Input Telemetry Format (Headerless TSV)

Each record contains 10 tab-separated (`\t`) fields (`\n` or `\r\n` terminated):

| Col | Field | Validation Rule | Example |
|---|---|---|---|
| 0 | `timestamp` | Fixed ISO-8601 UTC (`YYYY-MM-DDTHH:MM:SS.mmmZ`) | `2026-12-13T12:00:01.125Z` |
| 1 | `stack` | `[A-Za-z0-9_-]{1,32}` | `stack_01` |
| 2 | `channel` | Non-negative `uint16` | `3` |
| 3 | `bank` | Non-negative `uint16` | `12` |
| 4 | `row` | Non-negative `uint32` | `4096` |
| 5 | `column` | Non-negative `uint32` | `64` |
| 6 | `operation` | `READ`, `WRITE`, or `REFRESH` | `READ` |
| 7 | `latency_ns` | Non-negative `uint32` | `48` |
| 8 | `temperature_C` | Finite decimal float | `62.5` |
| 9 | `ecc_status` | `OK`, `correctable`, or `uncorrectable` | `OK` |

---

## How to Build & Run

### 1. C++17 Parser, TimeIndex Query & Sanitizers
```bash
# Release build + GoogleTest (includes 1,000-query brute-force parity test)
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# Parse + build parallel TimeIndex, then run an indexed time-range + bank query
./build/memtrace_parser --input batch.tsv --output batch.csv --index batch.idx --threads 8
./build/memtrace_query --input batch.tsv --index batch.idx \
  --from 2026-12-13T12:01:00.000Z --to 2026-12-13T12:05:00.000Z --bank 3

# Separate sanitizer builds (ASan+UBSan and ThreadSanitizer)
cmake -B build-asan -DCMAKE_BUILD_TYPE=Debug -DMEMTRACE_SANITIZER=ASAN_UBSAN && cmake --build build-asan -j && ctest --test-dir build-asan --output-on-failure
cmake -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DMEMTRACE_SANITIZER=TSAN && cmake --build build-tsan -j && ctest --test-dir build-tsan --output-on-failure
```

### 2. Python Tests & End-to-End Pipeline
```bash
pip install -r python/requirements.txt
export PYTHONPATH="$PWD/python"
pytest python/tests -v

bash scripts/run_pipeline.sh
```

### 3. Docker Compose (PostgreSQL + FastAPI)
```bash
docker compose up --build -d
curl -sf http://localhost:8000/health
POST_TO_API=1 bash scripts/run_pipeline.sh
```

### 4. Held-Out Evaluation (Precision / Recall / F1)
```bash
python3 -m memtrace.generator suite --split eval --out-dir outputs/eval_data --records 60000
python3 -m memtrace.evaluator \
  --manifest outputs/eval_data/eval_manifest.json \
  --baseline outputs/pipeline_run/golden_baseline.json \
  --parser ./build/memtrace_parser \
  --work-dir outputs/eval_work \
  --threads 4
```

---

## Benchmark (Linux Container, `/usr/bin/time -v`)

Measured inside a Docker Desktop Linux container (`BENCH_DIR=/tmp/memtrace_bench`, 1 warm-up + 5 measured runs per thread count, deterministic `sha256sum` verified across all runs):

- **CPU:** AMD Ryzen 5 7520U — **4 physical cores / 8 logical CPUs** (`nproc=8`)
- **Kernel / RAM:** Linux `6.6.87.2-microsoft-standard-WSL2 x86_64`, `7.4 GiB` RAM
- **Compiler & Flags:** `g++ (Debian 14.2.0-19) 14.2.0`, CMake `Release` (`-O3 -DNDEBUG`, `-std=c++17`)
- **Dataset:** `8,000,000` records (`525,415,467` bytes / ~501 MiB TSV, seed `9001`)

```bash
docker run --rm -e BENCH_DIR=/tmp/memtrace_bench -e NUM_RECORDS=8000000 -e RUNS=5 memtrace-api:latest bash /app/scripts/benchmark.sh
```

| Threads | Median Time (s) | Throughput (rec/s) | Speedup | Peak RSS (MB) |
|---:|---:|---:|---:|---:|
| 1 | 18.0757 | 442,583 | 1.00x | 12.21 |
| 2 | 12.1977 | 655,861 | 1.48x | 17.66 |
| 4 | 19.8538 | 402,946 | 0.91x | 31.02 |
| 8 | 7.7455 | 1,032,855 | 2.33x | 57.77 |

Peak RSS remains bounded (`12.2–57.8 MB`) on a ~501 MiB input file via 1 MB streaming read blocks and bounded 4 MB spill buffers. Because each run writes a full validated CSV output to container overlayfs, dirty-page writeback introduces I/O contention at 4 threads, while 8 threads reaches **1.03M records/s** (`2.33x` speedup on 4 physical / 8 logical cores).

### TimeIndex Query Latency (8,000,000 Records)

Measured in Release mode (`memtrace_bench_index`) on the same `8,000,000`-record (`525.4 MB`) dataset across `1,000` random `[T1, T2]` + optional `--bank B` queries (`601` 1-second buckets, `9,607` per-bank entries):

| Metric | Indexed (`TimeIndex`) | Brute-Force Full Scan |
|---|---:|---:|
| Index Build Time (8 threads) | `885.55 ms` | — |
| Index File Size (`.idx`) | `365,151 bytes` (~357 KB) | — |
| Median Query Latency | `11.70 ms` | `3,762.28 ms` (`321.6x` slower) |
| P95 Query Latency | `17.52 ms` | `3,982.63 ms` |

### Memory Layout Optimization (`valgrind --tool=massif`)

Profiled on a `1,000,000`-record, 10-hour telemetry span (`36,000` 1s buckets, `474,749` per-bank entries) comparing a `std::map<int64_t, std::map<uint16_t, ...>>` Array-of-Structs (AoS) builder against the contiguous Structure-of-Arrays (SoA) `TimeIndex` with `reserve()` and O(1) move-merge:

| Implementation | Peak Heap (`valgrind --tool=massif`) | Build Time (Release) |
|---|---:|---:|
| Before: `std::map` AoS (1 thread) | `45.14 MB` | `647.67 ms` |
| **After: SoA + `reserve()` + O(1) move-merge** | **`22.10 MB` (-51.0%)** | **`566.40 ms` (1T) / `255.73 ms` (8T)** |

---

## Held-Out Regression Detection Evaluation

Evaluated on **50 held-out batches** (`eval` split, seeds `300..349`, `60,000` records/batch = `3,000,000` records total: 15 clean, 10 stuck bank, 10 latency regression, 10 temperature-linked burst, 5 mixed fault) against a 10-batch golden baseline (`seeds 100..109`):

| Metric | Result |
|---|---:|
| Confusion Matrix (`TP / FP / TN / FN`) | `35 / 0 / 15 / 0` |
| Precision | `1.00` |
| Recall | `1.00` |
| F1 Score | `1.00` |
| Per-Fault Recall (`stuck_bank`, `latency_regression`, `temp_burst`) | `1.00` / `1.00` / `1.00` |
