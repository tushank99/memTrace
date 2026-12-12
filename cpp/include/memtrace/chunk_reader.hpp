#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "memtrace/record.hpp"

namespace memtrace {

/**
 * Parse a TSV log file using newline-aligned byte chunks across `threads` workers.
 * Writes validated CSV records (with header) deterministically to `output_csv_path`
 * (or discards row output if `output_csv_path` is empty).
 * Throws std::runtime_error on I/O failure.
 */
ParseSummary parse_file_multithreaded(const std::string& input_path,
                                      const std::string& output_csv_path,
                                      size_t threads);

}  // namespace memtrace
