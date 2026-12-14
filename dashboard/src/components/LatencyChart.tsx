import React from "react";
import type { BatchSummaryItem } from "../types";

interface LatencyChartProps {
  items: BatchSummaryItem[];
  selectedBatchId: string | null;
  onSelectBatch: (batchId: string) => void;
}

export const LatencyChart: React.FC<LatencyChartProps> = ({
  items,
  selectedBatchId,
  onSelectBatch,
}) => {
  const ordered = [...items].reverse();
  const validValues: number[] = [];
  for (const item of ordered) {
    if (item.p99_ns !== null && Number.isFinite(item.p99_ns)) {
      validValues.push(item.p99_ns);
    }
    if (
      item.p99_baseline_mean_ns !== null &&
      Number.isFinite(item.p99_baseline_mean_ns)
    ) {
      validValues.push(item.p99_baseline_mean_ns);
    }
  }

  const baselineIds = Array.from(
    new Set(ordered.map((i) => i.baseline_id).filter((x): x is string => Boolean(x)))
  );
  const baselineLabel =
    baselineIds.length === 1
      ? `Baseline (${baselineIds[0]})`
      : baselineIds.length > 1
      ? `Applicable batch baseline (${baselineIds.length} profiles)`
      : "Baseline reference";

  if (ordered.length === 0 || validValues.length === 0) {
    return (
      <section className="panel chart-panel">
        <div className="panel-header">
          <h2 className="panel-title">P99 Latency Trend</h2>
          <span className="muted mono">No valid P99 measurements in window</span>
        </div>
        <div className="empty-state">
          No P99 latency measurements available to plot.
        </div>
      </section>
    );
  }

  const width = 920;
  const height = 210;
  const padLeft = 52;
  const padRight = 18;
  const padTop = 16;
  const padBottom = 28;
  const plotW = width - padLeft - padRight;
  const plotH = height - padTop - padBottom;

  const rawMin = Math.min(...validValues);
  const rawMax = Math.max(...validValues);
  const span = Math.max(10, rawMax - rawMin);
  const yMin = Math.max(0, Math.floor(rawMin - span * 0.15));
  const yMax = Math.ceil(rawMax + span * 0.15);

  const xAt = (idx: number) =>
    ordered.length === 1
      ? padLeft + plotW / 2
      : padLeft + (idx / (ordered.length - 1)) * plotW;

  const yAt = (val: number) =>
    padTop + plotH - ((val - yMin) / Math.max(1, yMax - yMin)) * plotH;

  // Build contiguous polyline segments so missing (null) P99 values create visible gaps rather than 0
  const p99Segments: string[] = [];
  let currentSeg: string[] = [];
  ordered.forEach((item, idx) => {
    if (item.p99_ns !== null && Number.isFinite(item.p99_ns)) {
      currentSeg.push(`${xAt(idx).toFixed(1)},${yAt(item.p99_ns).toFixed(1)}`);
    } else if (currentSeg.length > 0) {
      p99Segments.push(currentSeg.join(" "));
      currentSeg = [];
    }
  });
  if (currentSeg.length > 0) {
    p99Segments.push(currentSeg.join(" "));
  }

  const baseSegments: string[] = [];
  let currentBaseSeg: string[] = [];
  ordered.forEach((item, idx) => {
    if (
      item.p99_baseline_mean_ns !== null &&
      Number.isFinite(item.p99_baseline_mean_ns)
    ) {
      currentBaseSeg.push(
        `${xAt(idx).toFixed(1)},${yAt(item.p99_baseline_mean_ns).toFixed(1)}`
      );
    } else if (currentBaseSeg.length > 0) {
      baseSegments.push(currentBaseSeg.join(" "));
      currentBaseSeg = [];
    }
  });
  if (currentBaseSeg.length > 0) {
    baseSegments.push(currentBaseSeg.join(" "));
  }

  const yTicks = [yMin, Math.round((yMin + yMax) / 2), yMax];

  return (
    <section className="panel chart-panel">
      <div className="panel-header">
        <div className="panel-title-group">
          <h2 className="panel-title">P99 Latency Across Loaded Window</h2>
          <span className="muted mono">
            {ordered.length} {ordered.length === 1 ? "batch" : "batches"} (oldest &rarr; newest)
          </span>
        </div>
        <div className="chart-legend">
          <span className="legend-item">
            <span className="legend-swatch swatch-p99" /> P99 (ns)
          </span>
          <span className="legend-item">
            <span className="legend-swatch swatch-base" /> {baselineLabel}
          </span>
          <span className="legend-item">
            <span className="legend-dot dot-reg" /> Regression
          </span>
        </div>
      </div>

      <div className="chart-wrap">
        <svg
          viewBox={`0 0 ${width} ${height}`}
          className="latency-svg"
          role="img"
          aria-label="Batch P99 latency trend"
        >
          {yTicks.map((tick) => {
            const y = yAt(tick);
            return (
              <g key={tick}>
                <line
                  x1={padLeft}
                  y1={y}
                  x2={width - padRight}
                  y2={y}
                  stroke="#E2E8F0"
                  strokeWidth={1}
                />
                <text
                  x={padLeft - 8}
                  y={y + 4}
                  textAnchor="end"
                  className="chart-axis-label"
                >
                  {tick}
                </text>
              </g>
            );
          })}

          <text x={8} y={padTop + 10} className="chart-axis-label">
            ns
          </text>

          {baseSegments.map((pts, i) => (
            <polyline
              key={`base-${i}`}
              fill="none"
              stroke="#64748B"
              strokeWidth={1.5}
              strokeDasharray="4 4"
              points={pts}
            />
          ))}

          {p99Segments.map((pts, i) => (
            <polyline
              key={`p99-${i}`}
              fill="none"
              stroke="#0F172A"
              strokeWidth={1.75}
              points={pts}
            />
          ))}

          {ordered.map((item, idx) => {
            if (item.p99_ns === null || !Number.isFinite(item.p99_ns)) {
              return null;
            }
            const cx = xAt(idx);
            const cy = yAt(item.p99_ns);
            const isSelected = item.batch_id === selectedBatchId;
            const fill = item.regression_detected ? "#DC2626" : "#0F172A";
            return (
              <g
                key={item.batch_id}
                className="chart-point"
                onClick={() => onSelectBatch(item.batch_id)}
              >
                {isSelected && (
                  <circle
                    cx={cx}
                    cy={cy}
                    r={6.5}
                    fill="none"
                    stroke="#0F172A"
                    strokeWidth={1.5}
                  />
                )}
                <circle cx={cx} cy={cy} r={item.regression_detected ? 4 : 3} fill={fill}>
                  <title>
                    {`${item.batch_id}\nP99: ${item.p99_ns.toFixed(1)} ns\nBaseline: ${
                      item.p99_baseline_mean_ns !== null
                        ? `${item.p99_baseline_mean_ns.toFixed(1)} ns`
                        : "N/A"
                    }`}
                  </title>
                </circle>
              </g>
            );
          })}

          <text
            x={padLeft}
            y={height - 6}
            textAnchor="start"
            className="chart-axis-label"
          >
            #1 ({ordered[0].batch_id.slice(0, 18)})
          </text>
          {ordered.length > 1 && (
            <text
              x={width - padRight}
              y={height - 6}
              textAnchor="end"
              className="chart-axis-label"
            >
              #{ordered.length} ({ordered[ordered.length - 1].batch_id.slice(0, 18)})
            </text>
          )}
        </svg>
      </div>
    </section>
  );
};
