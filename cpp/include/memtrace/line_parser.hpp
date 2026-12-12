#pragma once

#include <string>
#include <string_view>

#include "memtrace/record.hpp"

namespace memtrace {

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
