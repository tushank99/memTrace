"""Tests for synthetic telemetry generator and fault injector."""

from pathlib import Path

from memtrace.generator import generate_batch_tsv


def test_generator_deterministic(tmp_path: Path) -> None:
    p1 = tmp_path / "b1.tsv"
    p2 = tmp_path / "b2.tsv"
    l1 = generate_batch_tsv(p1, seed=101, num_records=500, fault_types=[], batch_id="b1")
    l2 = generate_batch_tsv(p2, seed=101, num_records=500, fault_types=[], batch_id="b1")

    assert p1.read_text(encoding="ascii") == p2.read_text(encoding="ascii")
    assert l1.num_records == 500
    assert not l1.has_hardware_fault


def test_generator_malformed_injection_counts(tmp_path: Path) -> None:
    out = tmp_path / "mixed.tsv"
    lbl = generate_batch_tsv(
        out,
        seed=77,
        num_records=200,
        fault_types=["stuck_bank"],
        malformed_count=15,
        batch_id="mixed_77",
    )
    lines = out.read_text(encoding="ascii").splitlines()
    assert lbl.num_records == 200
    assert lbl.injected_malformed_lines == 15
    assert lbl.has_hardware_fault is True
    assert lbl.stuck_bank is not None
    assert len(lines) == 215
