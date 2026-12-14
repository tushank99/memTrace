import type {
  BatchListResponse,
  BatchRecordResponse,
  HealthResponse,
} from "./types";

const RAW_BASE = (import.meta.env.VITE_API_URL as string | undefined) ?? "http://localhost:8000";
export const API_BASE_URL = RAW_BASE.replace(/\/+$/, "");

export class ApiError extends Error {
  status: number;
  constructor(message: string, status: number) {
    super(message);
    this.status = status;
  }
}

async function fetchJson<T>(path: string, timeoutMs = 10000): Promise<T> {
  const controller = new AbortController();
  const timer = window.setTimeout(() => controller.abort(), timeoutMs);
  try {
    const resp = await fetch(`${API_BASE_URL}${path}`, {
      method: "GET",
      signal: controller.signal,
    });
    const text = await resp.text();
    const parsed = text ? JSON.parse(text) : null;
    if (!resp.ok) {
      const detail =
        parsed && typeof parsed.detail === "string"
          ? parsed.detail
          : `HTTP ${resp.status}`;
      throw new ApiError(detail, resp.status);
    }
    return parsed as T;
  } finally {
    window.clearTimeout(timer);
  }
}

export async function getHealth(): Promise<HealthResponse> {
  const controller = new AbortController();
  const timer = window.setTimeout(() => controller.abort(), 8000);
  try {
    const resp = await fetch(`${API_BASE_URL}/health`, {
      method: "GET",
      signal: controller.signal,
    });
    const text = await resp.text();
    const body = text ? (JSON.parse(text) as HealthResponse) : null;
    if (body && typeof body.database === "string") {
      return body;
    }
    throw new ApiError(`HTTP ${resp.status}`, resp.status);
  } finally {
    window.clearTimeout(timer);
  }
}

export function listBatches(
  limit: number,
  offset: number,
  regressionOnly: boolean
): Promise<BatchListResponse> {
  const params = new URLSearchParams({
    limit: String(limit),
    offset: String(offset),
    regression_only: String(regressionOnly),
  });
  return fetchJson<BatchListResponse>(`/batches?${params.toString()}`);
}

export function getBatchReport(batchId: string): Promise<BatchRecordResponse> {
  return fetchJson<BatchRecordResponse>(
    `/batches/${encodeURIComponent(batchId)}/report`
  );
}
