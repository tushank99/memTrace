"""Batch telemetry verification, regression detection, and failure signature grouping."""

from __future__ import annotations

import argparse
import json
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Dict, List, Optional

import numpy as np
import pandas as pd

from memtrace.baseline import (
    compute_batch_core_metrics,
    load_baseline,
    load_clean_csv,
    sanitize_json_value,
)


@dataclass(frozen=True)
class DetectionThresholds:
    min_batch_records: int = 100
    min_quantile_samples: int = 100
    min_bank_samples: int = 30
    min_temp_bin_samples: int = 30
    z_score_threshold: float = 3.0
    abs_uncorrectable_floor: float = 0.0005
    abs_total_ecc_delta: float = 0.002
    bank_uncorrectable_threshold: float = 0.05
    p99_rel_threshold: float = 0.25
    p99_abs_threshold_ns: float = 20.0
    temp_high_c: float = 80.0
    temp_rate_delta_threshold: float = 0.015
    temp_high_rate_floor: float = 0.02
    malformed_rate_warning_threshold: float = 0.01


def _safe_z_score(value: Optional[float], mean: Optional[float], std: Optional[float]) -> Optional[float]:
    if value is None or mean is None or std is None or std <= 1e-12:
        return None
    return (value - mean) / std


def _safe_temp_error_corr(temps: np.ndarray, is_err: np.ndarray) -> Optional[float]:
    if temps.size < 2 or is_err.size < 2:
        return None
    t_std = float(np.std(temps))
    e_std = float(np.std(is_err))
    if t_std <= 1e-12 or e_std <= 1e-12:
        return None
    corr = float(np.corrcoef(temps, is_err)[0, 1])
    return corr if np.isfinite(corr) else None


def analyze_dataframe(
    df: pd.DataFrame,
    baseline: Dict[str, Any],
    batch_id: str,
    parse_summary: Optional[Dict[str, Any]] = None,
    thresholds: DetectionThresholds = DetectionThresholds(),
) -> Dict[str, Any]:
    """Run statistical regression checks and failure signature grouping on a batch."""
    core = compute_batch_core_metrics(df)
    valid_records = int(core["valid_records"])

    if parse_summary is not None:
        total_lines = int(parse_summary.get("total_lines", valid_records))
        malformed_records = int(parse_summary.get("malformed_records", 0))
        malformed_by_reason = dict(parse_summary.get("malformed_by_reason", {}))
    else:
        total_lines = valid_records
        malformed_records = 0
        malformed_by_reason = {}

    malformed_rate = (malformed_records / total_lines) if total_lines > 0 else 0.0
    data_quality_warning = (
        valid_records < thresholds.min_batch_records
        or malformed_rate > thresholds.malformed_rate_warning_threshold
    )

    parser_signatures = sorted(
        [
            {"signature_id": f"parser:{reason}", "reason": reason, "count": int(cnt)}
            for reason, cnt in malformed_by_reason.items()
            if int(cnt) > 0
        ],
        key=lambda x: (-x["count"], x["signature_id"]),
    )

    baseline_id = str(
        baseline.get("baseline_id") or f"golden_{baseline.get('num_batches', 0)}b"
    )

    if valid_records < thresholds.min_batch_records:
        report = {
            "batch_id": batch_id,
            "baseline_id": baseline_id,
            "total_lines": total_lines,
            "valid_records": valid_records,
            "malformed_records": malformed_records,
            "malformed_rate": malformed_rate,
            "regression_detected": False,
            "data_quality_warning": True,
            "insufficient_data": True,
            "fault_flags": [],
            "metrics": {
                **core,
                "temp_error_correlation": None,
                "high_temp_ecc_rate": None,
                "normal_temp_ecc_rate": None,
                "high_temp_samples": 0,
                "normal_temp_samples": 0,
            },
            "baseline_comparison": {},
            "stuck_banks": [],
            "failure_signatures": {
                "hardware": [],
                "parser": parser_signatures,
            },
        }
        return sanitize_json_value(report)

    # Temperature analysis (correlation as supporting evidence + binned rates)
    temps = df["temperature_C"].to_numpy(dtype=np.float64)
    is_err = (df["ecc_status"] != "OK").to_numpy(dtype=np.float64)
    temp_corr = _safe_temp_error_corr(temps, is_err)

    high_mask = temps >= thresholds.temp_high_c
    norm_mask = ~high_mask
    high_samples = int(high_mask.sum())
    norm_samples = int(norm_mask.sum())
    high_rate = float(is_err[high_mask].mean()) if high_samples > 0 else None
    norm_rate = float(is_err[norm_mask].mean()) if norm_samples > 0 else None

    # Per-bank ECC rates with minimum sample guard
    df_bank = df.assign(
        is_corr=(df["ecc_status"] == "correctable").astype(np.int64),
        is_uncorr=(df["ecc_status"] == "uncorrectable").astype(np.int64),
    )
    bank_agg = (
        df_bank.groupby(["stack", "channel", "bank"], as_index=False)
        .agg(
            sample_count=("ecc_status", "size"),
            correctable_count=("is_corr", "sum"),
            uncorrectable_count=("is_uncorr", "sum"),
        )
    )
    bank_agg["uncorrectable_rate"] = bank_agg["uncorrectable_count"] / bank_agg["sample_count"]
    bank_agg["correctable_rate"] = bank_agg["correctable_count"] / bank_agg["sample_count"]

    eligible_banks = bank_agg[bank_agg["sample_count"] >= thresholds.min_bank_samples]
    stuck_df = eligible_banks[
        eligible_banks["uncorrectable_rate"] >= thresholds.bank_uncorrectable_threshold
    ].sort_values("uncorrectable_rate", ascending=False)

    stuck_banks = [
        {
            "stack": str(row.stack),
            "channel": int(row.channel),
            "bank": int(row.bank),
            "sample_count": int(row.sample_count),
            "uncorrectable_count": int(row.uncorrectable_count),
            "uncorrectable_rate": float(row.uncorrectable_rate),
        }
        for row in stuck_df.itertuples(index=False)
    ]

    # Hardware failure signatures grouped by (stack, channel, bank, ecc_status)
    err_df = df[df["ecc_status"] != "OK"]
    hw_signatures: List[Dict[str, Any]] = []
    if not err_df.empty:
        sig_agg = (
            err_df.groupby(["stack", "channel", "bank", "ecc_status"], as_index=False)
            .size()
            .sort_values("size", ascending=False)
        )
        hw_signatures = [
            {
                "signature_id": f"{row.stack}:{int(row.channel)}:{int(row.bank)}:{row.ecc_status}",
                "stack": str(row.stack),
                "channel": int(row.channel),
                "bank": int(row.bank),
                "error_type": str(row.ecc_status),
                "count": int(row.size),
            }
            for row in sig_agg.itertuples(index=False)
        ]

    # Baseline comparison with zero-variance protection
    b_metrics = baseline["metrics"]
    uncorr_b = b_metrics["uncorrectable_ecc_rate"]
    total_ecc_b = b_metrics["total_ecc_rate"]
    p99_b = b_metrics["p99_ns"]

    z_uncorr = _safe_z_score(core["uncorrectable_ecc_rate"], uncorr_b["mean"], uncorr_b["std"])
    z_total_ecc = _safe_z_score(core["total_ecc_rate"], total_ecc_b["mean"], total_ecc_b["std"])
    z_p99 = _safe_z_score(core["p99_ns"], p99_b["mean"], p99_b["std"])

    fault_flags: List[str] = []

    uncorr_rate = float(core["uncorrectable_ecc_rate"])
    total_ecc_rate = float(core["total_ecc_rate"])
    uncorr_trigger = (
        (z_uncorr is not None and z_uncorr > thresholds.z_score_threshold and uncorr_rate > thresholds.abs_uncorrectable_floor)
        or (z_uncorr is None and uncorr_rate > thresholds.abs_uncorrectable_floor)
    )
    total_ecc_trigger = (
        (z_total_ecc is not None and z_total_ecc > thresholds.z_score_threshold and total_ecc_rate > float(total_ecc_b["mean"]) + thresholds.abs_total_ecc_delta)
        or (z_total_ecc is None and total_ecc_rate > float(total_ecc_b["mean"]) + thresholds.abs_total_ecc_delta)
    )
    if uncorr_trigger or total_ecc_trigger:
        fault_flags.append("ECC_RATE_REGRESSION")

    if stuck_banks:
        fault_flags.append("STUCK_BANK")

    p99_ns = core["p99_ns"]
    p99_base_mean = float(p99_b["mean"]) if p99_b["mean"] is not None else None
    if (
        valid_records >= thresholds.min_quantile_samples
        and p99_ns is not None
        and p99_base_mean is not None
        and p99_ns > p99_base_mean * (1.0 + thresholds.p99_rel_threshold)
        and (p99_ns - p99_base_mean) >= thresholds.p99_abs_threshold_ns
    ):
        fault_flags.append("LATENCY_P99_REGRESSION")

    if (
        high_samples >= thresholds.min_temp_bin_samples
        and norm_samples >= thresholds.min_temp_bin_samples
        and high_rate is not None
        and norm_rate is not None
        and (high_rate - norm_rate) >= thresholds.temp_rate_delta_threshold
        and high_rate >= thresholds.temp_high_rate_floor
    ):
        fault_flags.append("TEMPERATURE_LINKED_BURST")

    report = {
        "batch_id": batch_id,
        "baseline_id": baseline_id,
        "total_lines": total_lines,
        "valid_records": valid_records,
        "malformed_records": malformed_records,
        "malformed_rate": malformed_rate,
        "regression_detected": len(fault_flags) > 0,
        "data_quality_warning": data_quality_warning,
        "insufficient_data": False,
        "fault_flags": fault_flags,
        "metrics": {
            **core,
            "temp_error_correlation": temp_corr,
            "high_temp_ecc_rate": high_rate,
            "normal_temp_ecc_rate": norm_rate,
            "high_temp_samples": high_samples,
            "normal_temp_samples": norm_samples,
        },
        "baseline_comparison": {
            "uncorrectable_ecc_rate_z": z_uncorr,
            "total_ecc_rate_z": z_total_ecc,
            "p99_ns_z": z_p99,
            "p99_delta_ns": (float(p99_ns) - p99_base_mean) if (p99_ns is not None and p99_base_mean is not None) else None,
            "p99_baseline_mean_ns": p99_base_mean,
            "total_ecc_baseline_mean": float(total_ecc_b["mean"]) if total_ecc_b["mean"] is not None else None,
        },
        "stuck_banks": stuck_banks,
        "failure_signatures": {
            "hardware": hw_signatures,
            "parser": parser_signatures,
        },
    }
    return sanitize_json_value(report)


def analyze_batch_files(
    csv_path: Path,
    baseline_path: Path,
    batch_id: str,
    summary_path: Optional[Path] = None,
    thresholds: DetectionThresholds = DetectionThresholds(),
) -> Dict[str, Any]:
    df = load_clean_csv(csv_path)
    baseline = load_baseline(baseline_path)
    parse_summary = (
        json.loads(summary_path.read_text(encoding="utf-8"))
        if summary_path is not None
        else None
    )
    return analyze_dataframe(
        df=df,
        baseline=baseline,
        batch_id=batch_id,
        parse_summary=parse_summary,
        thresholds=thresholds,
    )


def main() -> None:
    parser = argparse.ArgumentParser(description="Analyze parsed telemetry CSV against golden baseline")
    parser.add_argument("--csv", type=Path, required=True)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--batch-id", type=str, required=True)
    parser.add_argument("--summary", type=Path, default=None)
    parser.add_argument("--output", type=Path, default=None)
    args = parser.parse_args()

    report = analyze_batch_files(
        csv_path=args.csv,
        baseline_path=args.baseline,
        batch_id=args.batch_id,
        summary_path=args.summary,
    )
    payload = json.dumps(report, indent=2, allow_nan=False) + "\n"
    if args.output is not None:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(payload, encoding="utf-8")
    else:
        print(payload, end="")


if __name__ == "__main__":
    main()
