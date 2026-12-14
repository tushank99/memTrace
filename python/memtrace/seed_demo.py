"""Idempotent laptop-side seeder that generates, parses, analyzes, and POSTs synthetic demo batches."""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import urllib.error
import urllib.request
from pathlib import Path
from typing import List, Sequence, Tuple

from memtrace.analyzer import analyze_batch_files
from memtrace.baseline import fit_golden_baseline, save_baseline
from memtrace.generator import BASELINE_SEEDS, generate_batch_tsv

DEMO_BATCHES: List[Tuple[str, int, int, Sequence[str], int]] = [
    ("demo_clean_01", 801, 60_000, (), 0),
    ("demo_clean_02", 802, 60_000, (), 0),
    ("demo_stuck_bank_03", 803, 60_000, ("stuck_bank",), 0),
    ("demo_clean_04", 804, 60_000, (), 0),
    ("demo_latency_05", 805, 60_000, ("latency_regression",), 0),
    ("demo_temp_burst_06", 806, 60_000, ("temp_burst",), 0),
    ("demo_clean_07", 807, 60_000, (), 0),
    ("demo_mixed_08", 808, 60_000, ("stuck_bank", "latency_regression"), 0),
    ("demo_malformed_warn_09", 809, 60_000, (), 1200),
    ("demo_clean_10", 810, 60_000, (), 0),
]


def _post_batch(api_url: str, api_key: str, report: dict) -> str:
    payload = {
        "batch_id": report["batch_id"],
        "valid_records": report["valid_records"],
        "total_lines": report["total_lines"],
        "malformed_records": report["malformed_records"],
        "regression_detected": report["regression_detected"],
        "report_json": report,
    }
    headers = {"Content-Type": "application/json"}
    if api_key:
        headers["X-API-Key"] = api_key
    req = urllib.request.Request(
        f"{api_url.rstrip('/')}/batches",
        data=json.dumps(payload, allow_nan=False).encode("utf-8"),
        headers=headers,
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=30) as resp:
            return f"created (HTTP {resp.status})"
    except urllib.error.HTTPError as exc:
        if exc.code == 409:
            return "already exists (HTTP 409 skipped)"
        detail = exc.read().decode("utf-8", errors="replace")
        raise RuntimeError(f"POST /batches failed for {report['batch_id']}: HTTP {exc.code} {detail}") from exc


def _load_dotenv(env_path: Path) -> None:
    if not env_path.is_file():
        return
    for raw_line in env_path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        key = key.strip()
        value = value.strip().strip('"').strip("'")
        if key and key not in os.environ:
            os.environ[key] = value


def main() -> None:
    _load_dotenv(Path(__file__).resolve().parents[2] / ".env")
    parser = argparse.ArgumentParser(description="Seed MemTrace API with deterministic synthetic batches")
    parser.add_argument("--api-url", default=os.environ.get("API_URL", "http://127.0.0.1:8000"))
    parser.add_argument("--parser", type=Path, required=True, help="Path to memtrace_parser binary")
    parser.add_argument("--work-dir", type=Path, default=Path("outputs/seed_demo"))
    parser.add_argument("--threads", type=int, default=4)
    args = parser.parse_args()

    api_key = os.environ.get("INGEST_API_KEY", "").strip()

    with urllib.request.urlopen(f"{args.api_url.rstrip('/')}/health", timeout=60) as h:
        health = json.loads(h.read().decode("utf-8"))
        if health.get("database") != "connected":
            raise RuntimeError(f"API database not connected: {health}")

    base_dir = args.work_dir / "baseline"
    base_dir.mkdir(parents=True, exist_ok=True)
    baseline_path = args.work_dir / "golden_baseline.json"
    if not baseline_path.exists():
        csvs: List[Path] = []
        for seed in BASELINE_SEEDS:
            tsv = base_dir / f"baseline_{seed}.tsv"
            csv = base_dir / f"baseline_{seed}.csv"
            generate_batch_tsv(tsv, seed=seed, num_records=60_000, batch_id=f"baseline_{seed}")
            subprocess.run(
                [str(args.parser), "--input", str(tsv), "--output", str(csv), "--threads", str(args.threads)],
                check=True,
                stdout=subprocess.DEVNULL,
            )
            csvs.append(csv)
        save_baseline(fit_golden_baseline(csvs), baseline_path)

    batch_dir = args.work_dir / "batches"
    batch_dir.mkdir(parents=True, exist_ok=True)
    for bid, seed, records, faults, mal in DEMO_BATCHES:
        tsv = batch_dir / f"{bid}.tsv"
        csv = batch_dir / f"{bid}.csv"
        summary = batch_dir / f"{bid}.summary.json"
        generate_batch_tsv(
            tsv,
            seed=seed,
            num_records=records,
            fault_types=faults,
            malformed_count=mal,
            batch_id=bid,
        )
        subprocess.run(
            [
                str(args.parser),
                "--input", str(tsv),
                "--output", str(csv),
                "--summary", str(summary),
                "--threads", str(args.threads),
            ],
            check=True,
            stdout=subprocess.DEVNULL,
        )
        report = analyze_batch_files(
            csv_path=csv,
            baseline_path=baseline_path,
            batch_id=bid,
            summary_path=summary,
        )
        report["synthetic_demo"] = True
        status_msg = _post_batch(args.api_url, api_key, report)
        print(f"{bid}: {status_msg} (regression={report['regression_detected']})")


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"Error: {exc}", file=sys.stderr)
        sys.exit(1)
