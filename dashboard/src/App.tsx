import React, { useCallback, useEffect, useState } from "react";
import { ApiError, getBatchReport, getHealth, listBatches } from "./api";
import { LatencyChart } from "./components/LatencyChart";
import { ReportPanel } from "./components/ReportPanel";
import type {
  BatchListResponse,
  BatchRecordResponse,
  HealthResponse,
} from "./types";

const PAGE_LIMIT = 50;
const GITHUB_URL =
  ((import.meta.env.VITE_GITHUB_URL as string | undefined) ?? "").trim() ||
  "https://github.com";
const README_URL = `${GITHUB_URL.replace(/\/+$/, "")}#readme`;

type ConnectionState = "checking" | "connected" | "waking" | "db_down" | "unreachable";

function formatTimestamp(iso: string): string {
  const d = new Date(iso);
  if (Number.isNaN(d.getTime())) {
    return iso;
  }
  return d.toISOString().replace("T", " ").slice(0, 19) + "Z";
}

function formatEccRate(rate: number | null): string {
  if (rate === null || !Number.isFinite(rate)) {
    return "N/A";
  }
  if (rate === 0) {
    return "0.0000%";
  }
  return `${(rate * 100).toFixed(4)}%`;
}

export const App: React.FC = () => {
  const [connState, setConnState] = useState<ConnectionState>("checking");
  const [health, setHealth] = useState<HealthResponse | null>(null);
  const [batchData, setBatchData] = useState<BatchListResponse | null>(null);
  const [regressionOnly, setRegressionOnly] = useState(false);
  const [offset, setOffset] = useState(0);
  const [initialLoading, setInitialLoading] = useState(true);
  const [refreshing, setRefreshing] = useState(false);
  const [staleError, setStaleError] = useState<string | null>(null);
  const [lastUpdated, setLastUpdated] = useState<string | null>(null);

  const [selectedBatchId, setSelectedBatchId] = useState<string | null>(null);
  const [selectedReport, setSelectedReport] = useState<BatchRecordResponse | null>(null);
  const [reportLoading, setReportLoading] = useState(false);
  const [reportError, setReportError] = useState<string | null>(null);
  const [copiedId, setCopiedId] = useState<string | null>(null);

  const loadData = useCallback(
    async (
      targetOffset: number,
      targetRegOnly: boolean,
      wakeRetryCount = 0
    ): Promise<void> => {
      if (batchData === null) {
        setInitialLoading(true);
      } else {
        setRefreshing(true);
      }

      try {
        const h = await getHealth();
        setHealth(h);
        if (h.database !== "connected") {
          setConnState("db_down");
          setStaleError("API is running, but PostgreSQL is unreachable.");
          setInitialLoading(false);
          setRefreshing(false);
          return;
        }

        const list = await listBatches(PAGE_LIMIT, targetOffset, targetRegOnly);
        setConnState("connected");
        setBatchData(list);
        setStaleError(null);
        setLastUpdated(new Date().toISOString());

        if (list.items.length > 0) {
          setSelectedBatchId((prev) =>
            prev && list.items.some((i) => i.batch_id === prev)
              ? prev
              : list.items[0].batch_id
          );
        } else {
          setSelectedBatchId(null);
          setSelectedReport(null);
        }
        setInitialLoading(false);
        setRefreshing(false);
      } catch (err) {
        const isTransientWake =
          batchData === null &&
          wakeRetryCount < 2 &&
          (!(err instanceof ApiError) || err.status >= 500);

        if (isTransientWake) {
          setConnState("waking");
          setInitialLoading(false);
          setRefreshing(false);
          // Bounded cold-start wake retry (20s spacing, max 2 retries) to avoid request spam
          window.setTimeout(() => {
            void loadData(targetOffset, targetRegOnly, wakeRetryCount + 1);
          }, 20000);
          return;
        }

        setConnState("unreachable");
        const msg = err instanceof Error ? err.message : "Failed to reach API";
        setStaleError(batchData ? `Stale data — refresh failed (${msg})` : msg);
        setInitialLoading(false);
        setRefreshing(false);
      }
    },
    [batchData]
  );

  useEffect(() => {
    void loadData(offset, regressionOnly, 0);
    // Run only on mount and explicit filter/pagination changes (no periodic polling)
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [offset, regressionOnly]);

  useEffect(() => {
    if (!selectedBatchId) {
      setSelectedReport(null);
      setReportError(null);
      return;
    }
    let cancelled = false;
    setReportLoading(true);
    setReportError(null);
    getBatchReport(selectedBatchId)
      .then((res) => {
        if (!cancelled) {
          setSelectedReport(res);
          setReportLoading(false);
        }
      })
      .catch((err) => {
        if (!cancelled) {
          setSelectedReport(null);
          setReportError(
            err instanceof ApiError && err.status === 404
              ? `Batch '${selectedBatchId}' was not found.`
              : err instanceof Error
              ? err.message
              : "Failed to load batch report"
          );
          setReportLoading(false);
        }
      });
    return () => {
      cancelled = true;
    };
  }, [selectedBatchId]);

  const handleCopy = (id: string) => {
    if (navigator.clipboard) {
      void navigator.clipboard.writeText(id);
      setCopiedId(id);
      window.setTimeout(() => setCopiedId(null), 1500);
    }
  };

  const items = batchData?.items ?? [];
  const totalCount = batchData?.total ?? 0;
  const evaluatedTotal = batchData?.evaluated_total ?? 0;
  const regressionsTotal = batchData?.regressions_total ?? 0;
  const latestItem = items.length > 0 ? items[0] : null;

  const regressionPct =
    evaluatedTotal > 0 ? `${((regressionsTotal / evaluatedTotal) * 100).toFixed(1)}%` : "N/A";

  const latestP99Delta =
    latestItem &&
    latestItem.p99_ns !== null &&
    latestItem.p99_baseline_mean_ns !== null
      ? latestItem.p99_ns - latestItem.p99_baseline_mean_ns
      : null;

  const statusText =
    connState === "connected"
      ? `API: ${health?.api ?? "ok"} | DB: ${health?.database ?? "connected"}`
      : connState === "waking"
      ? "Waking the API, about 1 minute..."
      : connState === "db_down"
      ? "API: ok | DB: unreachable"
      : connState === "checking"
      ? "Checking API & DB..."
      : "API unreachable";

  return (
    <div className="page">
      <header className="topbar">
        <div className="topbar-left">
          <span className="brand">MemTrace</span>
          <span className="subtitle">Memory Test Telemetry &amp; Regression Console</span>
        </div>
        <div className="topbar-right">
          <span
            className={`status-pill mono ${
              connState === "connected"
                ? "badge-pass"
                : connState === "waking" || connState === "checking"
                ? "badge-warn"
                : "badge-fail"
            }`}
          >
            {statusText}
          </span>
          {lastUpdated && (
            <span className="muted mono small">
              Updated {formatTimestamp(lastUpdated)}
            </span>
          )}
          <button
            type="button"
            className="btn"
            disabled={refreshing || initialLoading}
            onClick={() => void loadData(offset, regressionOnly, 0)}
          >
            {refreshing ? "Refreshing..." : "Refresh"}
          </button>
          <a
            className="header-link"
            href={GITHUB_URL}
            target="_blank"
            rel="noreferrer"
          >
            GitHub
          </a>
          <a
            className="header-link"
            href={README_URL}
            target="_blank"
            rel="noreferrer"
          >
            README
          </a>
        </div>
      </header>

      {staleError && (
        <div className="banner-warn mono">
          {staleError}
        </div>
      )}

      <main className="main-content">
        {initialLoading && batchData === null ? (
          <section className="panel empty-state">Loading telemetry batches...</section>
        ) : connState === "waking" && batchData === null ? (
          <section className="panel empty-state">
            Waking the API, about 1 minute. Retrying automatically...
          </section>
        ) : batchData === null ? (
          <section className="panel empty-state">
            Unable to connect to the telemetry API. Check backend status and click Refresh.
          </section>
        ) : (
          <>
            <section className="kpi-strip">
              <div className="kpi-cell">
                <span className="kpi-label">Total Batches</span>
                <span className="kpi-value mono">{totalCount.toLocaleString()}</span>
              </div>
              <div className="kpi-cell">
                <span className="kpi-label">Regressions (of {evaluatedTotal} evaluated)</span>
                <span className="kpi-value mono">
                  {evaluatedTotal > 0 ? `${regressionsTotal} (${regressionPct})` : "N/A"}
                </span>
              </div>
              <div className="kpi-cell">
                <span
                  className="kpi-label"
                  title="Latest batch P99 minus its applicable golden baseline P99 mean"
                >
                  Latest P99 Latency
                </span>
                <span className="kpi-value mono">
                  {latestItem && latestItem.p99_ns !== null
                    ? `${latestItem.p99_ns.toFixed(1)} ns${
                        latestP99Delta !== null
                          ? ` (${latestP99Delta >= 0 ? "+" : ""}${latestP99Delta.toFixed(1)} ns vs ref)`
                          : ""
                      }`
                    : "N/A"}
                </span>
              </div>
              <div className="kpi-cell">
                <span
                  className="kpi-label"
                  title="Denominator: uncorrectable ECC count divided by valid_records"
                >
                  Latest Uncorr ECC / Valid Rec
                </span>
                <span className="kpi-value mono">
                  {latestItem ? formatEccRate(latestItem.uncorrectable_ecc_rate) : "N/A"}
                </span>
              </div>
            </section>

            <LatencyChart
              items={items}
              selectedBatchId={selectedBatchId}
              onSelectBatch={(id) => setSelectedBatchId(id)}
            />

            <section className="workspace-grid">
              <div className="panel table-panel">
                <div className="panel-header">
                  <div className="panel-title-group">
                    <h2 className="panel-title">Test Batches</h2>
                    <span className="muted mono small">
                      Sorted newest first (tie-break: batch_id)
                    </span>
                  </div>
                  <div className="filter-group">
                    <button
                      type="button"
                      className={`btn ${!regressionOnly ? "btn-active" : ""}`}
                      onClick={() => {
                        setOffset(0);
                        setRegressionOnly(false);
                      }}
                    >
                      All
                    </button>
                    <button
                      type="button"
                      className={`btn ${regressionOnly ? "btn-active" : ""}`}
                      onClick={() => {
                        setOffset(0);
                        setRegressionOnly(true);
                      }}
                    >
                      Regressions Only
                    </button>
                  </div>
                </div>

                {items.length === 0 ? (
                  <div className="empty-state">
                    {regressionOnly
                      ? "No regressions detected in evaluated batches."
                      : "No batches ingested yet. Run the pipeline with POST_TO_API=1 to ingest batches."}
                  </div>
                ) : (
                  <>
                    <div className="table-scroll">
                      <table className="batch-table">
                        <thead>
                          <tr>
                            <th>Batch ID</th>
                            <th>Created (UTC)</th>
                            <th className="num">Valid / Total</th>
                            <th className="num">Malformed</th>
                            <th className="num">P99 (ns)</th>
                            <th
                              className="num"
                              title="Uncorrectable ECC errors divided by valid_records"
                            >
                              Uncorr / rec
                            </th>
                            <th>Regression</th>
                            <th>Quality</th>
                          </tr>
                        </thead>
                        <tbody>
                          {items.map((item) => {
                            const isSelected = item.batch_id === selectedBatchId;
                            return (
                              <tr
                                key={item.batch_id}
                                className={isSelected ? "row-selected" : ""}
                                onClick={() => setSelectedBatchId(item.batch_id)}
                              >
                                <td className="mono">
                                  <div className="id-cell">
                                    <span className="truncate-id" title={item.batch_id}>
                                      {item.batch_id}
                                    </span>
                                    <button
                                      type="button"
                                      className="copy-btn"
                                      onClick={(e) => {
                                        e.stopPropagation();
                                        handleCopy(item.batch_id);
                                      }}
                                    >
                                      {copiedId === item.batch_id ? "Copied" : "Copy"}
                                    </button>
                                  </div>
                                </td>
                                <td className="mono small">
                                  {formatTimestamp(item.created_at)}
                                </td>
                                <td className="num mono">
                                  {item.valid_records.toLocaleString()} /{" "}
                                  {item.total_lines.toLocaleString()}
                                </td>
                                <td className="num mono">
                                  {item.malformed_records.toLocaleString()}
                                </td>
                                <td className="num mono">
                                  {item.p99_ns !== null ? item.p99_ns.toFixed(1) : "N/A"}
                                </td>
                                <td className="num mono">
                                  {formatEccRate(item.uncorrectable_ecc_rate)}
                                </td>
                                <td>
                                  {item.insufficient_data ? (
                                    <span className="badge badge-neutral">UNEVALUATED</span>
                                  ) : item.regression_detected ? (
                                    <span className="badge badge-fail">REGRESSION</span>
                                  ) : (
                                    <span className="badge badge-pass">PASS</span>
                                  )}
                                </td>
                                <td>
                                  {item.data_quality_warning ? (
                                    <span className="badge badge-warn">DATA WARNING</span>
                                  ) : (
                                    <span className="badge badge-neutral">OK</span>
                                  )}
                                </td>
                              </tr>
                            );
                          })}
                        </tbody>
                      </table>
                    </div>

                    <div className="pagination-bar">
                      <span className="muted mono small">
                        Showing {offset + 1}&ndash;{offset + items.length} of {totalCount}
                      </span>
                      <div className="filter-group">
                        <button
                          type="button"
                          className="btn"
                          disabled={offset === 0}
                          onClick={() => setOffset(Math.max(0, offset - PAGE_LIMIT))}
                        >
                          Prev
                        </button>
                        <button
                          type="button"
                          className="btn"
                          disabled={offset + items.length >= totalCount}
                          onClick={() => setOffset(offset + PAGE_LIMIT)}
                        >
                          Next
                        </button>
                      </div>
                    </div>
                  </>
                )}
              </div>

              <ReportPanel
                selectedBatchId={selectedBatchId}
                report={selectedReport}
                loading={reportLoading}
                error={reportError}
              />
            </section>
          </>
        )}
      </main>

      <footer className="footer">
        Simulated DRAM telemetry, not collected from real hardware.
      </footer>
    </div>
  );
};
