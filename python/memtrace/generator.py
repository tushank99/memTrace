"""Deterministic synthetic DRAM telemetry generator and fault injector."""

from __future__ import annotations

import argparse
import json
from dataclasses import dataclass, asdict
from pathlib import Path
from typing import Dict, List, Optional, Sequence

import numpy as np

DEFAULT_NUM_STACKS = 8
DEFAULT_NUM_CHANNELS = 8
DEFAULT_NUM_BANKS = 16
DEFAULT_RECORDS_PER_BATCH = 60_000  # ~58.6 samples per (stack, channel, bank) across 1,024 groups

OPERATIONS = np.array(["READ", "WRITE", "REFRESH"])
OP_PROBS = np.array([0.65, 0.25, 0.10])

# Fixed seed splits to prevent threshold tuning leakage
BASELINE_SEEDS = list(range(100, 110))       # 10 clean batches
DEV_SEEDS = list(range(200, 220))            # 20 mixed calibration batches
EVAL_SEEDS = list(range(300, 350))           # 50 held-out evaluation batches


@dataclass
class BatchLabel:
    batch_id: str
    seed: int
    num_records: int
    fault_types: List[str]
    has_hardware_fault: bool
    injected_malformed_lines: int
    stuck_bank: Optional[Dict[str, object]] = None
    notes: str = ""


def _format_timestamps_fast(offsets_ms: np.ndarray) -> List[str]:
    """Fast timestamp formatting for chunked generation."""
    sec_total = offsets_ms // 1000
    ms = offsets_ms % 1000
    minutes = (sec_total // 60) % 60
    secs = sec_total % 60
    hours = (12 + (sec_total // 3600)) % 24
    return [
        f"2026-12-13T{int(h):02d}:{int(m):02d}:{int(s):02d}.{int(mi):03d}Z"
        for h, m, s, mi in zip(hours, minutes, secs, ms)
    ]


def generate_batch_tsv(
    output_path: Path,
    seed: int,
    num_records: int = DEFAULT_RECORDS_PER_BATCH,
    fault_types: Optional[Sequence[str]] = None,
    malformed_count: int = 0,
    batch_id: Optional[str] = None,
    num_stacks: int = DEFAULT_NUM_STACKS,
    num_channels: int = DEFAULT_NUM_CHANNELS,
    num_banks: int = DEFAULT_NUM_BANKS,
    chunk_size: int = 250_000,
) -> BatchLabel:
    """
    Generate a headerless TSV telemetry batch with optional synthetic faults.

    Supported fault_types:
      - "stuck_bank": one (stack, channel, bank) gets ~20% uncorrectable ECC rate
      - "latency_regression": global latency shifts up (P99 ~190 ns vs ~85 ns baseline)
      - "temp_burst": high-temperature window (>= 85 C) triggers ~8% ECC burst
    """
    faults = sorted(set(fault_types or []))
    valid_faults = {"stuck_bank", "latency_regression", "temp_burst"}
    unknown = set(faults) - valid_faults
    if unknown:
        raise ValueError(f"Unknown fault types: {sorted(unknown)}")

    rng = np.random.default_rng(seed)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    bid = batch_id or f"batch_seed_{seed}"

    stuck_target = None
    if "stuck_bank" in faults:
        stuck_target = {
            "stack": f"stack_{int(rng.integers(0, num_stacks)):02d}",
            "channel": int(rng.integers(0, num_channels)),
            "bank": int(rng.integers(0, num_banks)),
        }

    # Decide temperature burst window [0.55, 0.75] of batch timeline
    burst_start_idx = int(num_records * 0.55)
    burst_end_idx = int(num_records * 0.75)

    malformed_templates = [
        "TRUNCATED_LINE_ONLY",
        "2026-12-13T01:30:00.125Z\tstack_00\t-1\t0\t10\t20\tREAD\t45\t55.0\tOK",
        "2026-99-13T01:30:00.125Z\tstack_00\t0\t0\t10\t20\tREAD\t45\t55.0\tOK",
        "2026-12-13T01:30:00.125Z\tstack_00\t0\t0\t10\t20\tBAD_OP\t45\t55.0\tOK",
        "2026-12-13T01:30:00.125Z\tstack_00\t0\t0\t10\t20\tREAD\t45\tnan\tOK",
        "2026-12-13T01:30:00.125Z\tstack_00\t0\t0\t10\t20\tREAD\t45\t55.0\tUNKNOWN",
        "",
    ]

    if malformed_count > 0:
        chosen = rng.integers(0, max(1, num_records), size=malformed_count)
        malformed_at: Dict[int, int] = {}
        for pos in chosen:
            malformed_at[int(pos)] = malformed_at.get(int(pos), 0) + 1
    else:
        malformed_at = {}

    written_valid = 0
    written_malformed = 0

    with output_path.open("w", encoding="ascii", newline="\n") as fh:
        if num_records == 0 and malformed_count > 0:
            for m in range(malformed_count):
                fh.write(malformed_templates[m % len(malformed_templates)] + "\n")
                written_malformed += 1

        global_idx = 0
        while written_valid < num_records:
            n = min(chunk_size, num_records - written_valid)
            start_ms = int((global_idx / max(1, num_records)) * 600_000)
            end_ms = int(((global_idx + n) / max(1, num_records)) * 600_000) + 1
            offsets_ms = np.sort(rng.integers(start_ms, max(start_ms + 1, end_ms), size=n, dtype=np.int64))
            timestamps = _format_timestamps_fast(offsets_ms)

            stack_ids = rng.integers(0, num_stacks, size=n)
            channels = rng.integers(0, num_channels, size=n)
            banks = rng.integers(0, num_banks, size=n)
            rows = rng.integers(0, 65536, size=n)
            cols = rng.integers(0, 1024, size=n)
            op_idx = rng.choice(3, size=n, p=OP_PROBS)

            if "latency_regression" in faults:
                latencies = np.clip(
                    np.round(rng.lognormal(mean=4.45, sigma=0.38, size=n)),
                    20, 5000
                ).astype(np.int64)
            else:
                latencies = np.clip(
                    np.round(rng.lognormal(mean=3.80, sigma=0.25, size=n)),
                    15, 2000
                ).astype(np.int64)

            temps = np.round(rng.normal(loc=57.0, scale=4.5, size=n), 2)
            temps = np.clip(temps, 35.0, 74.0)

            indices = np.arange(global_idx, global_idx + n)
            in_burst = np.zeros(n, dtype=bool)
            if "temp_burst" in faults:
                in_burst = (indices >= burst_start_idx) & (indices < burst_end_idx)
                temps[in_burst] = np.round(rng.uniform(84.0, 96.0, size=int(in_burst.sum())), 2)
            else:
                # Natural high-temperature tail with baseline ECC rate to guard against false positives
                nat_warm = rng.random(size=n) < 0.03
                temps[nat_warm] = np.round(rng.uniform(80.5, 84.0, size=int(nat_warm.sum())), 2)

            ecc_rolls = rng.random(size=n)
            ecc_codes = np.zeros(n, dtype=np.int8)
            ecc_codes[ecc_rolls < 0.0005] = 1

            if stuck_target is not None:
                s_idx = int(str(stuck_target["stack"]).split("_")[1])
                mask_stuck = (
                    (stack_ids == s_idx)
                    & (channels == stuck_target["channel"])
                    & (banks == stuck_target["bank"])
                )
                stuck_rolls = rng.random(size=int(mask_stuck.sum()))
                stuck_vals = np.zeros(stuck_rolls.size, dtype=np.int8)
                stuck_vals[stuck_rolls < 0.22] = 2
                stuck_vals[(stuck_rolls >= 0.22) & (stuck_rolls < 0.30)] = 1
                ecc_codes[mask_stuck] = stuck_vals

            if "temp_burst" in faults and in_burst.any():
                burst_rolls = rng.random(size=int(in_burst.sum()))
                burst_vals = np.zeros(burst_rolls.size, dtype=np.int8)
                burst_vals[burst_rolls < 0.08] = 1
                burst_vals[burst_rolls < 0.015] = 2
                ecc_codes[in_burst] = np.maximum(ecc_codes[in_burst], burst_vals)

            ecc_labels = np.array(["OK", "correctable", "uncorrectable"])

            lines: List[str] = []
            append = lines.append
            for i in range(n):
                rec_idx = global_idx + i
                if rec_idx in malformed_at:
                    for m in range(malformed_at[rec_idx]):
                        append(malformed_templates[(rec_idx + m) % len(malformed_templates)])
                        written_malformed += 1
                append(
                    f"{timestamps[i]}\tstack_{int(stack_ids[i]):02d}\t{int(channels[i])}\t"
                    f"{int(banks[i])}\t{int(rows[i])}\t{int(cols[i])}\t"
                    f"{OPERATIONS[op_idx[i]]}\t{int(latencies[i])}\t{temps[i]:.2f}\t"
                    f"{ecc_labels[ecc_codes[i]]}"
                )
            fh.write("\n".join(lines) + "\n")
            written_valid += n
            global_idx += n

    return BatchLabel(
        batch_id=bid,
        seed=seed,
        num_records=written_valid,
        fault_types=faults,
        has_hardware_fault=len(faults) > 0,
        injected_malformed_lines=written_malformed,
        stuck_bank=stuck_target,
    )


def generate_dataset_suite(
    out_dir: Path,
    split: str,
    num_records: int = DEFAULT_RECORDS_PER_BATCH,
) -> List[BatchLabel]:
    """Generate baseline, dev, or held-out evaluation batches with a manifest JSON."""
    out_dir.mkdir(parents=True, exist_ok=True)
    labels: List[BatchLabel] = []

    if split == "baseline":
        specs = [(s, [], 0) for s in BASELINE_SEEDS]
    elif split == "dev":
        # 6 clean, 4 stuck_bank, 4 latency_regression, 4 temp_burst, 2 mixed
        fault_plan: List[List[str]] = (
            [[] for _ in range(6)]
            + [["stuck_bank"] for _ in range(4)]
            + [["latency_regression"] for _ in range(4)]
            + [["temp_burst"] for _ in range(4)]
            + [["stuck_bank", "latency_regression"], ["latency_regression", "temp_burst"]]
        )
        specs = [(s, f, 0) for s, f in zip(DEV_SEEDS, fault_plan)]
    elif split == "eval":
        # 15 clean, 10 stuck_bank, 10 latency_regression, 10 temp_burst, 5 mixed
        fault_plan = (
            [[] for _ in range(15)]
            + [["stuck_bank"] for _ in range(10)]
            + [["latency_regression"] for _ in range(10)]
            + [["temp_burst"] for _ in range(10)]
            + [
                ["stuck_bank", "latency_regression"],
                ["stuck_bank", "temp_burst"],
                ["latency_regression", "temp_burst"],
                ["stuck_bank", "latency_regression", "temp_burst"],
                ["stuck_bank", "temp_burst"],
            ]
        )
        specs = [(s, f, 0) for s, f in zip(EVAL_SEEDS, fault_plan)]
    else:
        raise ValueError(f"Unknown split '{split}'; expected baseline, dev, or eval")

    for seed, faults, mal in specs:
        bid = f"{split}_{seed}"
        tsv_path = out_dir / f"{bid}.tsv"
        lbl = generate_batch_tsv(
            output_path=tsv_path,
            seed=seed,
            num_records=num_records,
            fault_types=faults,
            malformed_count=mal,
            batch_id=bid,
        )
        labels.append(lbl)

    manifest_path = out_dir / f"{split}_manifest.json"
    manifest_path.write_text(
        json.dumps([asdict(l) for l in labels], indent=2),
        encoding="utf-8",
    )
    return labels


def main() -> None:
    parser = argparse.ArgumentParser(description="MemTrace synthetic DRAM telemetry generator")
    sub = parser.add_subparsers(dest="cmd", required=True)

    single = sub.add_parser("batch", help="Generate a single TSV batch")
    single.add_argument("--output", type=Path, required=True)
    single.add_argument("--seed", type=int, default=42)
    single.add_argument("--records", type=int, default=DEFAULT_RECORDS_PER_BATCH)
    single.add_argument("--faults", nargs="*", default=[])
    single.add_argument("--malformed", type=int, default=0)
    single.add_argument("--batch-id", type=str, default=None)
    single.add_argument("--label-out", type=Path, default=None)

    suite = sub.add_parser("suite", help="Generate a multi-batch suite (baseline/dev/eval)")
    suite.add_argument("--split", choices=["baseline", "dev", "eval"], required=True)
    suite.add_argument("--out-dir", type=Path, required=True)
    suite.add_argument("--records", type=int, default=DEFAULT_RECORDS_PER_BATCH)

    args = parser.parse_args()
    if args.cmd == "batch":
        lbl = generate_batch_tsv(
            output_path=args.output,
            seed=args.seed,
            num_records=args.records,
            fault_types=args.faults,
            malformed_count=args.malformed,
            batch_id=args.batch_id,
        )
        if args.label_out is not None:
            args.label_out.parent.mkdir(parents=True, exist_ok=True)
            args.label_out.write_text(json.dumps(asdict(lbl), indent=2), encoding="utf-8")
    elif args.cmd == "suite":
        generate_dataset_suite(out_dir=args.out_dir, split=args.split, num_records=args.records)


if __name__ == "__main__":
    main()
