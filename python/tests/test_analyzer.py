"""Tests for baseline fitting, zero-variance handling, NaN safety, and fault detection."""

import json
from pathlib import Path

import pandas as pd

from memtrace.analyzer import analyze_batch_files, analyze_dataframe
from memtrace.baseline import fit_golden_baseline, load_clean_csv, save_baseline
from memtrace.generator import generate_batch_tsv


def _tsv_to_clean_csv(tsv_path: Path, csv_path: Path) -> None:
    cols = [
        "timestamp", "stack", "channel", "bank", "row",
        "column", "operation", "latency_ns", "temperature_C", "ecc_status",
    ]
    df = pd.read_csv(tsv_path, sep="\t", names=cols, header=None)
    df.to_csv(csv_path, index=False)


def _fit_test_baseline(tmp_path: Path, num_records: int = 40_000) -> Path:
    csvs = []
    for seed in (100, 101, 102):
        tsv = tmp_path / f"base_{seed}.tsv"
        csv = tmp_path / f"base_{seed}.csv"
        generate_batch_tsv(tsv, seed=seed, num_records=num_records, batch_id=f"base_{seed}")
        _tsv_to_clean_csv(tsv, csv)
        csvs.append(csv)
    baseline = fit_golden_baseline(csvs)
    b_path = tmp_path / "golden_baseline.json"
    save_baseline(baseline, b_path)
    return b_path


def test_clean_batch_passes_and_zero_variance_uncorrectable_safe(tmp_path: Path) -> None:
    b_path = _fit_test_baseline(tmp_path, num_records=40_000)
    tsv = tmp_path / "clean.tsv"
    csv = tmp_path / "clean.csv"
    generate_batch_tsv(tsv, seed=205, num_records=40_000, batch_id="clean_205")
    _tsv_to_clean_csv(tsv, csv)

    report = analyze_batch_files(csv, b_path, batch_id="clean_205")
    assert report["valid_records"] == 40_000
    assert report["total_lines"] == 40_000
    assert report["regression_detected"] is False
    assert report["fault_flags"] == []
    # Baseline had 0 uncorrectable errors -> z-score must be None, never NaN
    assert report["baseline_comparison"]["uncorrectable_ecc_rate_z"] is None
    json.dumps(report, allow_nan=False)


def test_stuck_bank_latency_and_temp_burst_detected(tmp_path: Path) -> None:
    b_path = _fit_test_baseline(tmp_path, num_records=60_000)

    for fault, expected_flag in [
        ("stuck_bank", "STUCK_BANK"),
        ("latency_regression", "LATENCY_P99_REGRESSION"),
        ("temp_burst", "TEMPERATURE_LINKED_BURST"),
    ]:
        tsv = tmp_path / f"{fault}.tsv"
        csv = tmp_path / f"{fault}.csv"
        generate_batch_tsv(tsv, seed=310, num_records=60_000, fault_types=[fault], batch_id=fault)
        _tsv_to_clean_csv(tsv, csv)
        report = analyze_batch_files(csv, b_path, batch_id=fault)
        assert report["regression_detected"] is True, f"Missed {fault}"
        assert expected_flag in report["fault_flags"], f"Expected {expected_flag}, got {report['fault_flags']}"
        json.dumps(report, allow_nan=False)


def test_insufficient_records_and_constant_temp_no_nan(tmp_path: Path) -> None:
    b_path = _fit_test_baseline(tmp_path, num_records=500)
    baseline = json.loads(b_path.read_text(encoding="utf-8"))

    empty_df = pd.DataFrame(
        columns=[
            "timestamp", "stack", "channel", "bank", "row",
            "column", "operation", "latency_ns", "temperature_C", "ecc_status",
        ]
    )
    report = analyze_dataframe(
        empty_df,
        baseline=baseline,
        batch_id="empty_batch",
        parse_summary={"total_lines": 10, "valid_records": 0, "malformed_records": 10, "malformed_by_reason": {"EMPTY_LINE": 10}},
    )
    assert report["valid_records"] == 0
    assert report["total_lines"] == 10
    assert report["malformed_records"] == 10
    assert report["insufficient_data"] is True
    assert report["data_quality_warning"] is True
    assert report["regression_detected"] is False
    assert report["failure_signatures"]["parser"][0]["signature_id"] == "parser:EMPTY_LINE"
    json.dumps(report, allow_nan=False)

    # Constant temperature + 0 errors -> correlation is None, not NaN
    tsv = tmp_path / "const_temp.tsv"
    csv = tmp_path / "const_temp.csv"
    generate_batch_tsv(tsv, seed=401, num_records=300, batch_id="const_temp")
    _tsv_to_clean_csv(tsv, csv)
    df = load_clean_csv(csv)
    df["temperature_C"] = 55.0
    df["ecc_status"] = "OK"
    r2 = analyze_dataframe(df, baseline=baseline, batch_id="const_temp")
    assert r2["metrics"]["temp_error_correlation"] is None
    json.dumps(r2, allow_nan=False)
