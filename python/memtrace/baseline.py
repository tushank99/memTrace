"""Golden baseline computation and persistence across multiple clean batches."""

from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence

import numpy as np
import pandas as pd

CSV_DTYPES = {
    "timestamp": "string",
    "stack": "string",
    "channel": "uint16",
    "bank": "uint16",
    "row": "uint32",
    "column": "uint32",
    "operation": "string",
    "latency_ns": "uint32",
    "temperature_C": "float64",
    "ecc_status": "string",
}


def sanitize_json_value(obj: Any) -> Any:
    """Recursively replace non-finite floats (NaN/Inf) with None for strict JSON/JSONB."""
    if isinstance(obj, dict):
        return {k: sanitize_json_value(v) for k, v in obj.items()}
    if isinstance(obj, list):
        return [sanitize_json_value(v) for v in obj]
    if isinstance(obj, tuple):
        return [sanitize_json_value(v) for v in obj]
    if isinstance(obj, (np.floating, float)):
        val = float(obj)
        return val if math.isfinite(val) else None
    if isinstance(obj, np.integer):
        return int(obj)
    if isinstance(obj, np.bool_):
        return bool(obj)
    return obj


def load_clean_csv(csv_path: Path) -> pd.DataFrame:
    """Load parser-validated CSV with explicit dtypes."""
    return pd.read_csv(csv_path, dtype=CSV_DTYPES)


def compute_batch_core_metrics(df: pd.DataFrame) -> Dict[str, Any]:
    """Compute core batch-level ECC and latency metrics from a validated DataFrame."""
    valid_records = int(len(df))
    if valid_records == 0:
        return {
            "valid_records": 0,
            "correctable_count": 0,
            "uncorrectable_count": 0,
            "correctable_ecc_rate": None,
            "uncorrectable_ecc_rate": None,
            "total_ecc_rate": None,
            "p50_ns": None,
            "p95_ns": None,
            "p99_ns": None,
        }

    ecc = df["ecc_status"]
    correctable_count = int((ecc == "correctable").sum())
    uncorrectable_count = int((ecc == "uncorrectable").sum())
    total_err = correctable_count + uncorrectable_count

    lat = df["latency_ns"].to_numpy(dtype=np.float64)
    p50, p95, p99 = np.percentile(lat, [50.0, 95.0, 99.0])

    return {
        "valid_records": valid_records,
        "correctable_count": correctable_count,
        "uncorrectable_count": uncorrectable_count,
        "correctable_ecc_rate": correctable_count / valid_records,
        "uncorrectable_ecc_rate": uncorrectable_count / valid_records,
        "total_ecc_rate": total_err / valid_records,
        "p50_ns": float(p50),
        "p95_ns": float(p95),
        "p99_ns": float(p99),
    }


def _summarize_metric(values: Sequence[float]) -> Dict[str, Any]:
    arr = np.asarray(values, dtype=np.float64)
    n = int(arr.size)
    if n == 0:
        return {"count": 0, "mean": None, "std": None, "min": None, "max": None}
    std = float(np.std(arr, ddof=1)) if n > 1 else 0.0
    return {
        "count": n,
        "mean": float(np.mean(arr)),
        "std": std,
        "min": float(np.min(arr)),
        "max": float(np.max(arr)),
    }


def fit_golden_baseline(
    csv_paths: Sequence[Path],
    baseline_id: Optional[str] = None,
) -> Dict[str, Any]:
    """Fit golden baseline statistics across K clean batches."""
    if not csv_paths:
        raise ValueError("At least one clean CSV file is required to fit the golden baseline")

    metric_keys = [
        "correctable_ecc_rate",
        "uncorrectable_ecc_rate",
        "total_ecc_rate",
        "p50_ns",
        "p95_ns",
        "p99_ns",
    ]
    series: Dict[str, List[float]] = {k: [] for k in metric_keys}

    for p in csv_paths:
        df = load_clean_csv(p)
        m = compute_batch_core_metrics(df)
        if m["valid_records"] == 0:
            raise ValueError(f"Baseline CSV '{p}' contains 0 valid records")
        for k in metric_keys:
            series[k].append(float(m[k]))

    metrics_summary = {k: _summarize_metric(series[k]) for k in metric_keys}
    if baseline_id is None:
        digest = hashlib.sha256(
            json.dumps(metrics_summary, sort_keys=True, allow_nan=False).encode("utf-8")
        ).hexdigest()[:8]
        resolved_id = f"golden_{len(csv_paths)}b_{digest}"
    else:
        resolved_id = baseline_id

    baseline = {
        "baseline_id": resolved_id,
        "num_batches": len(csv_paths),
        "metrics": metrics_summary,
    }
    return sanitize_json_value(baseline)


def save_baseline(baseline: Dict[str, Any], output_path: Path) -> None:
    output_path.parent.mkdir(parents=True, exist_ok=True)
    clean = sanitize_json_value(baseline)
    output_path.write_text(json.dumps(clean, indent=2, allow_nan=False) + "\n", encoding="utf-8")


def load_baseline(path: Path) -> Dict[str, Any]:
    return json.loads(path.read_text(encoding="utf-8"))


def main() -> None:
    parser = argparse.ArgumentParser(description="Fit MemTrace golden baseline from clean CSVs")
    parser.add_argument("--csvs", nargs="+", type=Path, required=True, help="Clean CSV paths")
    parser.add_argument("--output", type=Path, required=True, help="Output golden_baseline.json")
    args = parser.parse_args()

    baseline = fit_golden_baseline(args.csvs)
    save_baseline(baseline, args.output)


if __name__ == "__main__":
    main()
