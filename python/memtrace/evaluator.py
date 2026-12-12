"""Evaluate batch-level regression detector precision, recall, and F1 on held-out datasets."""

from __future__ import annotations

import argparse
import json
import subprocess
from pathlib import Path
from typing import Any, Dict, List

from memtrace.analyzer import analyze_batch_files


def evaluate_suite(
    manifest_path: Path,
    baseline_path: Path,
    parser_bin: Path,
    work_dir: Path,
    threads: int = 4,
) -> Dict[str, Any]:
    """Run C++ parser + Python analyzer across all batches in a manifest and score P/R/F1."""
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    tsv_dir = manifest_path.parent
    work_dir.mkdir(parents=True, exist_ok=True)

    tp = fp = tn = fn = 0
    per_fault: Dict[str, Dict[str, int]] = {}
    batch_results: List[Dict[str, Any]] = []

    for entry in manifest:
        bid = entry["batch_id"]
        tsv_path = tsv_dir / f"{bid}.tsv"
        csv_path = work_dir / f"{bid}.csv"
        sum_path = work_dir / f"{bid}.summary.json"

        subprocess.run(
            [
                str(parser_bin),
                "--input", str(tsv_path),
                "--output", str(csv_path),
                "--summary", str(sum_path),
                "--threads", str(threads),
            ],
            check=True,
        )

        report = analyze_batch_files(
            csv_path=csv_path,
            baseline_path=baseline_path,
            batch_id=bid,
            summary_path=sum_path,
        )

        actual = bool(entry["has_hardware_fault"])
        pred = bool(report["regression_detected"])

        if actual and pred:
            tp += 1
        elif not actual and pred:
            fp += 1
        elif not actual and not pred:
            tn += 1
        else:
            fn += 1

        for ft in entry.get("fault_types", []):
            stats = per_fault.setdefault(ft, {"total": 0, "detected": 0})
            stats["total"] += 1
            if pred:
                stats["detected"] += 1

        batch_results.append({
            "batch_id": bid,
            "actual_fault": actual,
            "predicted_regression": pred,
            "fault_types": entry.get("fault_types", []),
            "fault_flags": report["fault_flags"],
        })

    precision = tp / (tp + fp) if (tp + fp) > 0 else 0.0
    recall = tp / (tp + fn) if (tp + fn) > 0 else 0.0
    f1 = (2 * precision * recall / (precision + recall)) if (precision + recall) > 0 else 0.0

    return {
        "manifest": str(manifest_path),
        "total_batches": len(manifest),
        "confusion_matrix": {"tp": tp, "fp": fp, "tn": tn, "fn": fn},
        "precision": precision,
        "recall": recall,
        "f1": f1,
        "per_fault_recall": {
            ft: (v["detected"] / v["total"] if v["total"] > 0 else 0.0)
            for ft, v in per_fault.items()
        },
        "batches": batch_results,
    }


def main() -> None:
    parser = argparse.ArgumentParser(description="Score MemTrace regression detector on a suite")
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--parser", type=Path, required=True)
    parser.add_argument("--work-dir", type=Path, required=True)
    parser.add_argument("--threads", type=int, default=4)
    parser.add_argument("--output", type=Path, default=None)
    args = parser.parse_args()

    res = evaluate_suite(
        manifest_path=args.manifest,
        baseline_path=args.baseline,
        parser_bin=args.parser,
        work_dir=args.work_dir,
        threads=args.threads,
    )
    payload = json.dumps(res, indent=2) + "\n"
    if args.output is not None:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(payload, encoding="utf-8")
    else:
        print(payload, end="")


if __name__ == "__main__":
    main()
