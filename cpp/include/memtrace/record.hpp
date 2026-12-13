#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace memtrace {

constexpr size_t kMaxLineLength = 4096;

enum class Operation : uint8_t {
    Read = 0,
    Write = 1,
    Refresh = 2,
};

enum class EccStatus : uint8_t {
    Ok = 0,
    Correctable = 1,
    Uncorrectable = 2,
};

enum class MalformedReason : uint8_t {
    EmptyLine = 0,
    WrongFieldCount,
    InvalidTimestamp,
    InvalidStack,
    InvalidInt,
    IntOverflow,
    InvalidTemp,
    InvalidOperation,
    InvalidEcc,
    LineTooLong,
    Count
};

struct ParsedRecord {
    std::string_view timestamp;
    std::string_view stack;
    int64_t timestamp_ms = 0;
    uint16_t channel = 0;
    uint16_t bank = 0;
    uint32_t row = 0;
    uint32_t column = 0;
    Operation operation = Operation::Read;
    uint32_t latency_ns = 0;
    double temperature_c = 0.0;
    EccStatus ecc_status = EccStatus::Ok;
};

struct ParseSummary {
    std::string input_file;
    size_t threads = 1;
    double elapsed_ms = 0.0;
    uint64_t total_lines = 0;
    uint64_t valid_records = 0;
    uint64_t malformed_records = 0;
    std::array<uint64_t, static_cast<size_t>(MalformedReason::Count)> malformed_by_reason{};

    double records_per_sec() const noexcept {
        if (elapsed_ms <= 0.0) {
            return 0.0;
        }
        return static_cast<double>(total_lines) / (elapsed_ms / 1000.0);
    }
};

std::string_view to_string(Operation op) noexcept;
std::string_view to_string(EccStatus ecc) noexcept;
std::string_view to_string(MalformedReason reason) noexcept;

}  // namespace memtrace
