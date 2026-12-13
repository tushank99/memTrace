#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "memtrace/record.hpp"

namespace memtrace {

/**
 * Parse a fixed 24-char ISO-8601 UTC timestamp (YYYY-MM-DDTHH:MM:SS.mmmZ)
 * into milliseconds since Unix epoch (1970-01-01T00:00:00.000Z).
 */
bool parse_timestamp_utc_ms(std::string_view ts, int64_t& out_ms) noexcept;

/**
 * Parse a CLI query timestamp: accepts YYYY-MM-DDTHH:MM:SS.mmmZ or YYYY-MM-DDTHH:MM:SSZ.
 */
bool parse_query_timestamp_utc_ms(std::string_view ts, int64_t& out_ms) noexcept;

/**
 * Parse a single TSV telemetry record (without trailing line terminator).
 * Validates all 10 fields strictly with zero heap allocations.
 */
bool parse_line(std::string_view line, ParsedRecord& out, MalformedReason& reason) noexcept;

/**
 * Append a validated record as a CSV line (terminated by '\n') to dst.
 */
void append_csv_row(std::string& dst, const ParsedRecord& rec);

/**
 * Serialize a ParseSummary into JSON (all finite numbers, deterministic keys).
 */
std::string summary_to_json(const ParseSummary& summary);

}  // namespace memtrace
