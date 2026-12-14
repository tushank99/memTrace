export interface HealthResponse {
  status: string;
  api: string;
  database: string;
}

export interface BatchSummaryItem {
  batch_id: string;
  created_at: string;
  valid_records: number;
  total_lines: number;
  malformed_records: number;
  regression_detected: boolean;
  data_quality_warning: boolean;
  insufficient_data: boolean;
  p99_ns: number | null;
  uncorrectable_ecc_rate: number | null;
  p99_baseline_mean_ns: number | null;
  baseline_id: string | null;
  fault_flags: string[];
}

export interface BatchListResponse {
  items: BatchSummaryItem[];
  total: number;
  evaluated_total: number;
  regressions_total: number;
  limit: number;
  offset: number;
}

export interface StuckBank {
  stack: string;
  channel: number;
  bank: number;
  sample_count: number;
  uncorrectable_count: number;
  uncorrectable_rate: number;
}

export interface HardwareSignature {
  signature_id: string;
  stack: string;
  channel: number;
  bank: number;
  error_type: string;
  count: number;
}

export interface ParserSignature {
  signature_id: string;
  reason: string;
  count: number;
}

export interface BatchReportJson {
  batch_id: string;
  baseline_id?: string | null;
  total_lines: number;
  valid_records: number;
  malformed_records: number;
  malformed_rate: number;
  regression_detected: boolean;
  data_quality_warning: boolean;
  insufficient_data: boolean;
  fault_flags: string[];
  metrics: {
    valid_records: number;
    correctable_count: number;
    uncorrectable_count: number;
    correctable_ecc_rate: number | null;
    uncorrectable_ecc_rate: number | null;
    total_ecc_rate: number | null;
    p50_ns: number | null;
    p95_ns: number | null;
    p99_ns: number | null;
    temp_error_correlation: number | null;
    high_temp_ecc_rate: number | null;
    normal_temp_ecc_rate: number | null;
    high_temp_samples: number;
    normal_temp_samples: number;
  };
  baseline_comparison: {
    uncorrectable_ecc_rate_z?: number | null;
    total_ecc_rate_z?: number | null;
    p99_ns_z?: number | null;
    p99_delta_ns?: number | null;
    p99_baseline_mean_ns?: number | null;
    total_ecc_baseline_mean?: number | null;
  };
  stuck_banks: StuckBank[];
  failure_signatures: {
    hardware: HardwareSignature[];
    parser: ParserSignature[];
  };
}

export interface BatchRecordResponse {
  batch_id: string;
  created_at: string;
  valid_records: number;
  total_lines: number;
  malformed_records: number;
  regression_detected: boolean;
  report_json: BatchReportJson;
}
