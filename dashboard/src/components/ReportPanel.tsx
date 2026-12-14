import React, { useState } from "react";
import type { BatchRecordResponse } from "../types";

interface ReportPanelProps {
  selectedBatchId: string | null;
  report: BatchRecordResponse | null;
  loading: boolean;
  error: string | null;
}

function fmtNum(val: number | null | undefined, digits = 1, suffix = ""): string {
  if (val === null || val === undefined || !Number.isFinite(val)) {
    return "N/A";
  }
  return `${val.toFixed(digits)}${suffix}`;
}

function fmtRate(val: number | null | undefined): string {
  if (val === null || val === undefined || !Number.isFinite(val)) {
    return "N/A";
  }
  if (val === 0) {
    return "0.0000%";
  }
  return `${(val * 100).toFixed(4)}%`;
}

export const ReportPanel: React.FC<ReportPanelProps> = ({
  selectedBatchId,
  report,
  loading,
  error,
}) => {
  const [copiedKey, setCopiedKey] = useState<string | null>(null);

  const handleCopy = (key: string, value: string) => {
    if (navigator.clipboard) {
      void navigator.clipboard.writeText(value);
      setCopiedKey(key);
      window.setTimeout(() => setCopiedKey(null), 1500);
    }
  };

  if (!selectedBatchId) {
    return (
      <aside className="panel detail-panel">
        <div className="panel-header">
          <h2 className="panel-title">Batch Inspection</h2>
        </div>
        <div className="empty-state">Select a batch from the table to inspect its report.</div>
      </aside>
    );
  }

  if (loading) {
    return (
      <aside className="panel detail-panel">
        <div className="panel-header">
          <h2 className="panel-title">Batch Inspection</h2>
        </div>
        <div className="empty-state">Loading report for {selectedBatchId}...</div>
      </aside>
    );
  }

  if (error || !report) {
    return (
      <aside className="panel detail-panel">
        <div className="panel-header">
          <h2 className="panel-title">Batch Inspection</h2>
        </div>
        <div className="error-box">
          {error ?? `Report for '${selectedBatchId}' could not be loaded.`}
        </div>
      </aside>
    );
  }

  const r = report.report_json;
  const m = r.metrics;
  const bc = r.baseline_comparison ?? {};

  return (
    <aside className="panel detail-panel">
      <div className="panel-header">
        <h2 className="panel-title">Batch Inspection</h2>
        <div className="badge-group">
          {r.insufficient_data ? (
            <span className="badge badge-neutral">UNEVALUATED</span>
          ) : r.regression_detected ? (
            <span className="badge badge-fail">REGRESSION</span>
          ) : (
            <span className="badge badge-pass">PASS</span>
          )}
          {r.data_quality_warning && (
            <span className="badge badge-warn">DATA WARNING</span>
          )}
        </div>
      </div>

      <div className="detail-section">
        <div className="kv-row">
          <span className="kv-key">Batch ID</span>
          <span className="kv-val mono">
            <span className="truncate-id" title={report.batch_id}>
              {report.batch_id}
            </span>
            <button
              type="button"
              className="copy-btn"
              onClick={() => handleCopy("batch", report.batch_id)}
            >
              {copiedKey === "batch" ? "Copied" : "Copy"}
            </button>
          </span>
        </div>
        <div className="kv-row">
          <span className="kv-key">Baseline Reference</span>
          <span className="kv-val mono">{r.baseline_id ?? "N/A"}</span>
        </div>
        <div className="kv-row">
          <span className="kv-key">Records (Valid / Total)</span>
          <span className="kv-val mono">
            {report.valid_records.toLocaleString()} / {report.total_lines.toLocaleString()}
          </span>
        </div>
        <div className="kv-row">
          <span className="kv-key">Malformed Lines</span>
          <span className="kv-val mono">
            {report.malformed_records.toLocaleString()} ({fmtRate(r.malformed_rate)})
          </span>
        </div>
        <div className="kv-row">
          <span className="kv-key">Fault Flags</span>
          <span className="kv-val mono">
            {r.fault_flags.length > 0 ? r.fault_flags.join(", ") : "None"}
          </span>
        </div>
      </div>

      <div className="detail-section">
        <h3 className="section-heading">Latency &amp; Baseline Comparison</h3>
        <div className="kv-row">
          <span className="kv-key">P50 / P95 / P99</span>
          <span className="kv-val mono">
            {fmtNum(m.p50_ns, 1)} / {fmtNum(m.p95_ns, 1)} / {fmtNum(m.p99_ns, 1)} ns
          </span>
        </div>
        <div className="kv-row">
          <span className="kv-key">Baseline P99 Mean</span>
          <span className="kv-val mono">{fmtNum(bc.p99_baseline_mean_ns, 1, " ns")}</span>
        </div>
        <div className="kv-row">
          <span className="kv-key">P99 Delta (Batch &minus; Ref)</span>
          <span className="kv-val mono">
            {bc.p99_delta_ns !== null && bc.p99_delta_ns !== undefined
              ? `${bc.p99_delta_ns >= 0 ? "+" : ""}${bc.p99_delta_ns.toFixed(1)} ns`
              : "N/A"}
          </span>
        </div>
        <div className="kv-row">
          <span className="kv-key">P99 Z-Score</span>
          <span className="kv-val mono">{fmtNum(bc.p99_ns_z, 2)}</span>
        </div>
      </div>

      <div className="detail-section">
        <h3 className="section-heading">ECC &amp; Thermal Analysis</h3>
        <div className="kv-row">
          <span className="kv-key" title="uncorrectable_count / valid_records">
            Uncorrectable Rate (per valid rec)
          </span>
          <span className="kv-val mono">
            {fmtRate(m.uncorrectable_ecc_rate)} ({m.uncorrectable_count.toLocaleString()})
          </span>
        </div>
        <div className="kv-row">
          <span className="kv-key">Correctable Rate (per valid rec)</span>
          <span className="kv-val mono">
            {fmtRate(m.correctable_ecc_rate)} ({m.correctable_count.toLocaleString()})
          </span>
        </div>
        <div className="kv-row">
          <span className="kv-key">Total ECC Z-Score</span>
          <span className="kv-val mono">{fmtNum(bc.total_ecc_rate_z, 2)}</span>
        </div>
        <div className="kv-row">
          <span className="kv-key">High Temp (&ge;80&deg;C) ECC</span>
          <span className="kv-val mono">
            {fmtRate(m.high_temp_ecc_rate)} (n={m.high_temp_samples.toLocaleString()})
          </span>
        </div>
        <div className="kv-row">
          <span className="kv-key">Normal Temp (&lt;80&deg;C) ECC</span>
          <span className="kv-val mono">
            {fmtRate(m.normal_temp_ecc_rate)} (n={m.normal_temp_samples.toLocaleString()})
          </span>
        </div>
        <div className="kv-row">
          <span className="kv-key">Temp-Error Pearson r</span>
          <span className="kv-val mono">{fmtNum(m.temp_error_correlation, 4)}</span>
        </div>
      </div>

      <div className="detail-section">
        <h3 className="section-heading">Stuck Banks ({r.stuck_banks.length})</h3>
        {r.stuck_banks.length === 0 ? (
          <p className="muted small">No banks exceeded the uncorrectable ECC threshold.</p>
        ) : (
          <table className="mini-table">
            <thead>
              <tr>
                <th>Bank</th>
                <th className="num">Samples</th>
                <th className="num">Uncorr</th>
                <th className="num">Rate</th>
              </tr>
            </thead>
            <tbody>
              {r.stuck_banks.map((sb) => (
                <tr key={`${sb.stack}-${sb.channel}-${sb.bank}`}>
                  <td className="mono">{`${sb.stack}:c${sb.channel}:b${sb.bank}`}</td>
                  <td className="num mono">{sb.sample_count}</td>
                  <td className="num mono">{sb.uncorrectable_count}</td>
                  <td className="num mono">{fmtRate(sb.uncorrectable_rate)}</td>
                </tr>
              ))}
            </tbody>
          </table>
        )}
      </div>

      <div className="detail-section">
        <h3 className="section-heading">
          Failure Signatures ({r.failure_signatures.hardware.length} HW,{" "}
          {r.failure_signatures.parser.length} Parser)
        </h3>
        {r.failure_signatures.hardware.length === 0 &&
        r.failure_signatures.parser.length === 0 ? (
          <p className="muted small">No recurring hardware or parser signatures.</p>
        ) : (
          <div className="sig-list">
            {r.failure_signatures.hardware.slice(0, 8).map((sig) => (
              <div key={sig.signature_id} className="kv-row">
                <span className="kv-val mono">
                  <span className="truncate-id" title={sig.signature_id}>
                    {sig.signature_id}
                  </span>
                  <button
                    type="button"
                    className="copy-btn"
                    onClick={() => handleCopy(sig.signature_id, sig.signature_id)}
                  >
                    {copiedKey === sig.signature_id ? "Copied" : "Copy"}
                  </button>
                </span>
                <span className="kv-val mono">{sig.count.toLocaleString()}</span>
              </div>
            ))}
            {r.failure_signatures.parser.slice(0, 5).map((sig) => (
              <div key={sig.signature_id} className="kv-row">
                <span className="kv-val mono">{sig.signature_id}</span>
                <span className="kv-val mono">{sig.count.toLocaleString()}</span>
              </div>
            ))}
          </div>
        )}
      </div>
    </aside>
  );
};
