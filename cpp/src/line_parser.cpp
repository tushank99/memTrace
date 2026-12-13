#include "memtrace/line_parser.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <system_error>

namespace memtrace {

namespace {

constexpr bool is_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

constexpr bool is_stack_char(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '-';
}

bool parse_fixed_digits(std::string_view s, int& out) noexcept {
    int val = 0;
    for (char c : s) {
        if (!is_digit(c)) {
            return false;
        }
        val = val * 10 + (c - '0');
    }
    out = val;
    return true;
}

constexpr bool is_leap_year(int year) noexcept {
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

constexpr int days_in_month(int year, int month) noexcept {
    constexpr std::array<int, 12> kDays = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2 && is_leap_year(year)) {
        return 29;
    }
    return kDays[static_cast<size_t>(month - 1)];
}

constexpr int64_t days_from_civil(int y, int m, int d) noexcept {
    y -= (m <= 2);
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy =
        (153 * (static_cast<unsigned>(m) + (m > 2 ? -3 : 9)) + 2) / 5 +
        static_cast<unsigned>(d) - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

bool validate_and_extract_timestamp(std::string_view ts, int64_t& out_ms) noexcept {
    if (ts.size() != 24) {
        return false;
    }
    if (ts[4] != '-' || ts[7] != '-' || ts[10] != 'T' || ts[13] != ':' || ts[16] != ':' ||
        ts[19] != '.' || ts[23] != 'Z') {
        return false;
    }
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    int millis = 0;
    if (!parse_fixed_digits(ts.substr(0, 4), year) ||
        !parse_fixed_digits(ts.substr(5, 2), month) ||
        !parse_fixed_digits(ts.substr(8, 2), day) ||
        !parse_fixed_digits(ts.substr(11, 2), hour) ||
        !parse_fixed_digits(ts.substr(14, 2), minute) ||
        !parse_fixed_digits(ts.substr(17, 2), second) ||
        !parse_fixed_digits(ts.substr(20, 3), millis)) {
        return false;
    }
    if (year < 1970 || year > 9999) {
        return false;
    }
    if (month < 1 || month > 12) {
        return false;
    }
    if (day < 1 || day > days_in_month(year, month)) {
        return false;
    }
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) {
        return false;
    }
    if (millis < 0 || millis > 999) {
        return false;
    }
    int64_t days = days_from_civil(year, month, day);
    out_ms = days * 86400000LL +
             static_cast<int64_t>(hour) * 3600000LL +
             static_cast<int64_t>(minute) * 60000LL +
             static_cast<int64_t>(second) * 1000LL +
             static_cast<int64_t>(millis);
    return true;
}

bool validate_stack(std::string_view stack) noexcept {
    if (stack.empty() || stack.size() > 32) {
        return false;
    }
    for (char c : stack) {
        if (!is_stack_char(c)) {
            return false;
        }
    }
    return true;
}

template <typename UInt>
bool parse_strict_uint(std::string_view field, UInt& out, MalformedReason& reason) noexcept {
    if (field.empty()) {
        reason = MalformedReason::InvalidInt;
        return false;
    }
    for (char c : field) {
        if (!is_digit(c)) {
            reason = MalformedReason::InvalidInt;
            return false;
        }
    }
    UInt val = 0;
    const char* begin = field.data();
    const char* end = begin + field.size();
    auto [ptr, ec] = std::from_chars(begin, end, val, 10);
    if (ec == std::errc::result_out_of_range) {
        reason = MalformedReason::IntOverflow;
        return false;
    }
    if (ec != std::errc{} || ptr != end) {
        reason = MalformedReason::InvalidInt;
        return false;
    }
    out = val;
    return true;
}

// Strict decimal float grammar: [-]digits[.digits][(e|E)[+|-]digits]
bool is_strict_decimal_float(std::string_view s) noexcept {
    if (s.empty() || s.size() > 64) {
        return false;
    }
    size_t i = 0;
    if (s[i] == '-') {
        ++i;
        if (i >= s.size()) {
            return false;
        }
    }
    size_t int_digits = 0;
    while (i < s.size() && is_digit(s[i])) {
        ++i;
        ++int_digits;
    }
    if (int_digits == 0) {
        return false;
    }
    if (i < s.size() && s[i] == '.') {
        ++i;
        size_t frac_digits = 0;
        while (i < s.size() && is_digit(s[i])) {
            ++i;
            ++frac_digits;
        }
        if (frac_digits == 0) {
            return false;
        }
    }
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
            ++i;
        }
        size_t exp_digits = 0;
        while (i < s.size() && is_digit(s[i])) {
            ++i;
            ++exp_digits;
        }
        if (exp_digits == 0) {
            return false;
        }
    }
    return i == s.size();
}

bool parse_strict_double(std::string_view field, double& out) noexcept {
    if (!is_strict_decimal_float(field)) {
        return false;
    }
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
    double val = 0.0;
    const char* begin = field.data();
    const char* end = begin + field.size();
    auto [ptr, ec] = std::from_chars(begin, end, val, std::chars_format::general);
    if (ec != std::errc{} || ptr != end || !std::isfinite(val)) {
        return false;
    }
    out = val;
    return true;
#else
    char buf[65];
    for (size_t i = 0; i < field.size(); ++i) {
        buf[i] = field[i];
    }
    buf[field.size()] = '\0';
    char* end_ptr = nullptr;
    double val = std::strtod(buf, &end_ptr);
    if (end_ptr != buf + field.size() || !std::isfinite(val)) {
        return false;
    }
    out = val;
    return true;
#endif
}

template <typename UInt>
void append_uint(std::string& dst, UInt value) {
    char buf[32];
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), value, 10);
    if (ec == std::errc{}) {
        dst.append(buf, static_cast<size_t>(ptr - buf));
    }
}

void append_double(std::string& dst, double value) {
    if (value == 0.0) {
        value = 0.0;  // Normalize -0.0 -> 0.0
    }
    char buf[64];
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), value, std::chars_format::general, 6);
    if (ec == std::errc{}) {
        dst.append(buf, static_cast<size_t>(ptr - buf));
        return;
    }
#endif
    int len = std::snprintf(buf, sizeof(buf), "%.6g", value);
    if (len > 0) {
        dst.append(buf, static_cast<size_t>(len));
    }
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char hex[8];
                    std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned char>(c));
                    out += hex;
                } else {
                    out += c;
                }
        }
    }
    return out;
}

}  // namespace

std::string_view to_string(Operation op) noexcept {
    switch (op) {
        case Operation::Read:
            return "READ";
        case Operation::Write:
            return "WRITE";
        case Operation::Refresh:
            return "REFRESH";
    }
    return "READ";
}

std::string_view to_string(EccStatus ecc) noexcept {
    switch (ecc) {
        case EccStatus::Ok:
            return "OK";
        case EccStatus::Correctable:
            return "correctable";
        case EccStatus::Uncorrectable:
            return "uncorrectable";
    }
    return "OK";
}

std::string_view to_string(MalformedReason reason) noexcept {
    switch (reason) {
        case MalformedReason::EmptyLine:
            return "EMPTY_LINE";
        case MalformedReason::WrongFieldCount:
            return "WRONG_FIELD_COUNT";
        case MalformedReason::InvalidTimestamp:
            return "INVALID_TIMESTAMP";
        case MalformedReason::InvalidStack:
            return "INVALID_STACK";
        case MalformedReason::InvalidInt:
            return "INVALID_INT";
        case MalformedReason::IntOverflow:
            return "INT_OVERFLOW";
        case MalformedReason::InvalidTemp:
            return "INVALID_TEMP";
        case MalformedReason::InvalidOperation:
            return "INVALID_OPERATION";
        case MalformedReason::InvalidEcc:
            return "INVALID_ECC";
        case MalformedReason::LineTooLong:
            return "LINE_TOO_LONG";
        case MalformedReason::Count:
            return "UNKNOWN";
    }
    return "UNKNOWN";
}

bool parse_timestamp_utc_ms(std::string_view ts, int64_t& out_ms) noexcept {
    return validate_and_extract_timestamp(ts, out_ms);
}

bool parse_query_timestamp_utc_ms(std::string_view ts, int64_t& out_ms) noexcept {
    if (ts.size() == 24) {
        return validate_and_extract_timestamp(ts, out_ms);
    }
    if (ts.size() == 20 && ts[19] == 'Z') {
        char buf[24];
        for (size_t i = 0; i < 19; ++i) {
            buf[i] = ts[i];
        }
        buf[19] = '.';
        buf[20] = '0';
        buf[21] = '0';
        buf[22] = '0';
        buf[23] = 'Z';
        return validate_and_extract_timestamp(std::string_view(buf, 24), out_ms);
    }
    return false;
}

bool parse_line(std::string_view line, ParsedRecord& out, MalformedReason& reason) noexcept {
    if (line.empty()) {
        reason = MalformedReason::EmptyLine;
        return false;
    }
    if (line.size() > kMaxLineLength) {
        reason = MalformedReason::LineTooLong;
        return false;
    }

    std::array<std::string_view, 10> fields{};
    size_t field_idx = 0;
    size_t start = 0;
    while (start <= line.size()) {
        size_t tab = line.find('\t', start);
        if (field_idx >= fields.size()) {
            reason = MalformedReason::WrongFieldCount;
            return false;
        }
        if (tab == std::string_view::npos) {
            fields[field_idx++] = line.substr(start);
            break;
        }
        fields[field_idx++] = line.substr(start, tab - start);
        start = tab + 1;
        // Trailing tab produces an empty final field if start == line.size()
        if (start == line.size()) {
            if (field_idx >= fields.size()) {
                reason = MalformedReason::WrongFieldCount;
                return false;
            }
            fields[field_idx++] = std::string_view{};
            break;
        }
    }

    if (field_idx != fields.size()) {
        reason = MalformedReason::WrongFieldCount;
        return false;
    }

    int64_t timestamp_ms = 0;
    if (!validate_and_extract_timestamp(fields[0], timestamp_ms)) {
        reason = MalformedReason::InvalidTimestamp;
        return false;
    }
    if (!validate_stack(fields[1])) {
        reason = MalformedReason::InvalidStack;
        return false;
    }

    uint16_t channel = 0;
    uint16_t bank = 0;
    uint32_t row = 0;
    uint32_t column = 0;
    uint32_t latency_ns = 0;
    if (!parse_strict_uint(fields[2], channel, reason) ||
        !parse_strict_uint(fields[3], bank, reason) ||
        !parse_strict_uint(fields[4], row, reason) ||
        !parse_strict_uint(fields[5], column, reason)) {
        return false;
    }

    Operation op = Operation::Read;
    if (fields[6] == "READ") {
        op = Operation::Read;
    } else if (fields[6] == "WRITE") {
        op = Operation::Write;
    } else if (fields[6] == "REFRESH") {
        op = Operation::Refresh;
    } else {
        reason = MalformedReason::InvalidOperation;
        return false;
    }

    if (!parse_strict_uint(fields[7], latency_ns, reason)) {
        return false;
    }

    double temp = 0.0;
    if (!parse_strict_double(fields[8], temp)) {
        reason = MalformedReason::InvalidTemp;
        return false;
    }

    EccStatus ecc = EccStatus::Ok;
    if (fields[9] == "OK") {
        ecc = EccStatus::Ok;
    } else if (fields[9] == "correctable") {
        ecc = EccStatus::Correctable;
    } else if (fields[9] == "uncorrectable") {
        ecc = EccStatus::Uncorrectable;
    } else {
        reason = MalformedReason::InvalidEcc;
        return false;
    }

    out.timestamp = fields[0];
    out.stack = fields[1];
    out.timestamp_ms = timestamp_ms;
    out.channel = channel;
    out.bank = bank;
    out.row = row;
    out.column = column;
    out.operation = op;
    out.latency_ns = latency_ns;
    out.temperature_c = temp;
    out.ecc_status = ecc;
    return true;
}

void append_csv_row(std::string& dst, const ParsedRecord& rec) {
    dst.append(rec.timestamp);
    dst.push_back(',');
    dst.append(rec.stack);
    dst.push_back(',');
    append_uint(dst, rec.channel);
    dst.push_back(',');
    append_uint(dst, rec.bank);
    dst.push_back(',');
    append_uint(dst, rec.row);
    dst.push_back(',');
    append_uint(dst, rec.column);
    dst.push_back(',');
    dst.append(to_string(rec.operation));
    dst.push_back(',');
    append_uint(dst, rec.latency_ns);
    dst.push_back(',');
    append_double(dst, rec.temperature_c);
    dst.push_back(',');
    dst.append(to_string(rec.ecc_status));
    dst.push_back('\n');
}

std::string summary_to_json(const ParseSummary& summary) {
    std::ostringstream oss;
    oss << "{\n";
    oss << "  \"input_file\": \"" << json_escape(summary.input_file) << "\",\n";
    oss << "  \"threads\": " << summary.threads << ",\n";
    oss << "  \"elapsed_ms\": " << summary.elapsed_ms << ",\n";
    oss << "  \"total_lines\": " << summary.total_lines << ",\n";
    oss << "  \"valid_records\": " << summary.valid_records << ",\n";
    oss << "  \"malformed_records\": " << summary.malformed_records << ",\n";
    oss << "  \"records_per_sec\": " << summary.records_per_sec() << ",\n";
    oss << "  \"malformed_by_reason\": {\n";
    constexpr size_t kReasonCount = static_cast<size_t>(MalformedReason::Count);
    for (size_t i = 0; i < kReasonCount; ++i) {
        auto reason = static_cast<MalformedReason>(i);
        oss << "    \"" << to_string(reason) << "\": " << summary.malformed_by_reason[i];
        if (i + 1 < kReasonCount) {
            oss << ",";
        }
        oss << "\n";
    }
    oss << "  }\n";
    oss << "}\n";
    return oss.str();
}

}  // namespace memtrace
