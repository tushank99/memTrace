#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "memtrace/chunk_reader.hpp"
#include "memtrace/line_parser.hpp"

namespace {

using memtrace::EccStatus;
using memtrace::MalformedReason;
using memtrace::Operation;
using memtrace::ParsedRecord;
using memtrace::ParseSummary;

class TempFile {
public:
    explicit TempFile(const std::string& name, const std::string& content) {
        auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() /
                ("memtrace_gtest_" + std::to_string(now) + "_" + name);
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
    }

    explicit TempFile(const std::string& name) {
        auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() /
                ("memtrace_gtest_" + std::to_string(now) + "_" + name);
    }

    ~TempFile() {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }

    std::string str() const { return path_.string(); }

    std::string read_all() const {
        std::ifstream in(path_, std::ios::binary);
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

private:
    std::filesystem::path path_;
};

TEST(LineParserTest, ValidRecordAllFields) {
    ParsedRecord rec{};
    MalformedReason reason = MalformedReason::Count;
    const std::string line =
        "2026-12-13T01:30:00.125Z\tstack_01\t3\t12\t4096\t64\tREAD\t48\t62.5\tOK";
    ASSERT_TRUE(memtrace::parse_line(line, rec, reason));
    EXPECT_EQ(rec.timestamp, "2026-12-13T01:30:00.125Z");
    EXPECT_EQ(rec.stack, "stack_01");
    EXPECT_EQ(rec.channel, 3);
    EXPECT_EQ(rec.bank, 12);
    EXPECT_EQ(rec.row, 4096u);
    EXPECT_EQ(rec.column, 64u);
    EXPECT_EQ(rec.operation, Operation::Read);
    EXPECT_EQ(rec.latency_ns, 48u);
    EXPECT_DOUBLE_EQ(rec.temperature_c, 62.5);
    EXPECT_EQ(rec.ecc_status, EccStatus::Ok);
}

TEST(LineParserTest, RejectsGarbageSuffixAndPrefix) {
    ParsedRecord rec{};
    MalformedReason reason = MalformedReason::Count;

    EXPECT_FALSE(memtrace::parse_line(
        "2026-12-13T01:30:00.125Z\tstack_01\t3abc\t12\t4096\t64\tREAD\t48\t62.5\tOK",
        rec, reason));
    EXPECT_EQ(reason, MalformedReason::InvalidInt);

    EXPECT_FALSE(memtrace::parse_line(
        "2026-12-13T01:30:00.125Z\tstack_01\t 3\t12\t4096\t64\tREAD\t48\t62.5\tOK",
        rec, reason));
    EXPECT_EQ(reason, MalformedReason::InvalidInt);
}

TEST(LineParserTest, RejectsNegativeOverflowAndSpecialFloats) {
    ParsedRecord rec{};
    MalformedReason reason = MalformedReason::Count;

    EXPECT_FALSE(memtrace::parse_line(
        "2026-12-13T01:30:00.125Z\tstack_01\t-1\t12\t4096\t64\tREAD\t48\t62.5\tOK",
        rec, reason));
    EXPECT_EQ(reason, MalformedReason::InvalidInt);

    EXPECT_FALSE(memtrace::parse_line(
        "2026-12-13T01:30:00.125Z\tstack_01\t99999\t12\t4096\t64\tREAD\t48\t62.5\tOK",
        rec, reason));
    EXPECT_EQ(reason, MalformedReason::IntOverflow);

    for (const char* bad_temp : {"nan", "inf", "-inf", "0x1.8p1", "62.5C", " 62.5"}) {
        std::string line =
            std::string("2026-12-13T01:30:00.125Z\tstack_01\t1\t2\t10\t20\tWRITE\t50\t") +
            bad_temp + "\tcorrectable";
        EXPECT_FALSE(memtrace::parse_line(line, rec, reason)) << bad_temp;
        EXPECT_EQ(reason, MalformedReason::InvalidTemp) << bad_temp;
    }
}

TEST(LineParserTest, RejectsBadTimestampEnumsAndFieldCount) {
    ParsedRecord rec{};
    MalformedReason reason = MalformedReason::Count;

    EXPECT_FALSE(memtrace::parse_line("", rec, reason));
    EXPECT_EQ(reason, MalformedReason::EmptyLine);

    EXPECT_FALSE(memtrace::parse_line(
        "2026-13-13T01:30:00.125Z\tstack_01\t1\t2\t10\t20\tREAD\t50\t60.0\tOK",
        rec, reason));
    EXPECT_EQ(reason, MalformedReason::InvalidTimestamp);

    EXPECT_FALSE(memtrace::parse_line(
        "2026-12-13T01:30:00.125Z\tstack_01\t1\t2\t10\t20\tERASE\t50\t60.0\tOK",
        rec, reason));
    EXPECT_EQ(reason, MalformedReason::InvalidOperation);

    EXPECT_FALSE(memtrace::parse_line(
        "2026-12-13T01:30:00.125Z\tstack_01\t1\t2\t10\t20\tREFRESH\t50\t60.0\tFATAL",
        rec, reason));
    EXPECT_EQ(reason, MalformedReason::InvalidEcc);

    EXPECT_FALSE(memtrace::parse_line(
        "2026-12-13T01:30:00.125Z\tstack_01\t1\t2\t10\t20\tREAD\t50\t60.0",
        rec, reason));
    EXPECT_EQ(reason, MalformedReason::WrongFieldCount);

    EXPECT_FALSE(memtrace::parse_line(
        "2026-12-13T01:30:00.125Z\tstack_01\t1\t2\t10\t20\tREAD\t50\t60.0\tOK\textra",
        rec, reason));
    EXPECT_EQ(reason, MalformedReason::WrongFieldCount);

    std::string oversized(memtrace::kMaxLineLength + 10, 'A');
    EXPECT_FALSE(memtrace::parse_line(oversized, rec, reason));
    EXPECT_EQ(reason, MalformedReason::LineTooLong);
}

TEST(ChunkReaderTest, EmptyFileProducesHeaderOnly) {
    TempFile in("empty.tsv", "");
    TempFile out("empty.csv");

    ParseSummary s = memtrace::parse_file_multithreaded(in.str(), out.str(), 4);
    EXPECT_EQ(s.total_lines, 0u);
    EXPECT_EQ(s.valid_records, 0u);
    EXPECT_EQ(s.malformed_records, 0u);
    EXPECT_EQ(out.read_all(),
              "timestamp,stack,channel,bank,row,column,operation,latency_ns,temperature_C,ecc_status\n");
}

TEST(ChunkReaderTest, HandlesCrlfAndNoTrailingNewlineAndMalformed) {
    const std::string content =
        "2026-12-13T01:30:00.001Z\tstack_00\t0\t0\t1\t2\tREAD\t40\t55.0\tOK\r\n"
        "\r\n"
        "bad_line_truncated\r\n"
        "2026-12-13T01:30:00.002Z\tstack_01\t1\t2\t3\t4\tWRITE\t75\t68.25\tuncorrectable";

    TempFile in("crlf.tsv", content);
    TempFile out("crlf.csv");

    ParseSummary s = memtrace::parse_file_multithreaded(in.str(), out.str(), 8);
    EXPECT_EQ(s.total_lines, 4u);
    EXPECT_EQ(s.valid_records, 2u);
    EXPECT_EQ(s.malformed_records, 2u);
    EXPECT_EQ(s.malformed_by_reason[static_cast<size_t>(MalformedReason::EmptyLine)], 1u);
    EXPECT_EQ(s.malformed_by_reason[static_cast<size_t>(MalformedReason::WrongFieldCount)], 1u);
}

TEST(ChunkReaderTest, MultithreadedDeterministicAcrossThreadCounts) {
    std::ostringstream tsv;
    const size_t n_valid = 5000;
    const size_t n_bad = 250;
    for (size_t i = 0; i < n_valid; ++i) {
        tsv << "2026-12-13T01:30:00.125Z\tstack_0" << (i % 8) << "\t"
            << (i % 8) << "\t" << (i % 16) << "\t" << (100 + i) << "\t" << (i % 64)
            << "\tREAD\t" << (40 + (i % 20)) << "\t60.5\tOK\n";
        if (i % 20 == 0) {
            tsv << "2026-12-13T01:30:00.125Z\tstack_00\t0\t0\t1\t2\tBAD_OP\t40\t60.5\tOK\n";
        }
    }

    TempFile in("large_mix.tsv", tsv.str());
    TempFile out1("out1.csv");
    TempFile out4("out4.csv");
    TempFile out8("out8.csv");

    ParseSummary s1 = memtrace::parse_file_multithreaded(in.str(), out1.str(), 1);
    ParseSummary s4 = memtrace::parse_file_multithreaded(in.str(), out4.str(), 4);
    ParseSummary s8 = memtrace::parse_file_multithreaded(in.str(), out8.str(), 8);

    EXPECT_EQ(s1.total_lines, n_valid + n_bad);
    EXPECT_EQ(s1.valid_records, n_valid);
    EXPECT_EQ(s1.malformed_records, n_bad);

    EXPECT_EQ(s4.total_lines, s1.total_lines);
    EXPECT_EQ(s4.valid_records, s1.valid_records);
    EXPECT_EQ(s4.malformed_records, s1.malformed_records);

    EXPECT_EQ(s8.total_lines, s1.total_lines);
    EXPECT_EQ(s8.valid_records, s1.valid_records);
    EXPECT_EQ(s8.malformed_records, s1.malformed_records);

    EXPECT_EQ(out1.read_all(), out4.read_all());
    EXPECT_EQ(out1.read_all(), out8.read_all());
}

TEST(ChunkReaderTest, OversizedLineSpanningMultipleChunksDoesNotCrashOrDuplicate) {
    // 100 KB single malformed line followed by 1 valid line, chunk size 64 KB with 4 threads
    std::string content(100 * 1024, 'X');
    content.push_back('\n');
    content += "2026-12-13T01:30:00.125Z\tstack_01\t0\t0\t10\t20\tREAD\t45\t55.5\tOK\n";

    TempFile in("oversized.tsv", content);
    TempFile out("oversized.csv");

    ParseSummary s = memtrace::parse_file_multithreaded(in.str(), out.str(), 4);
    EXPECT_EQ(s.total_lines, 2u);
    EXPECT_EQ(s.valid_records, 1u);
    EXPECT_EQ(s.malformed_records, 1u);
    EXPECT_EQ(s.malformed_by_reason[static_cast<size_t>(MalformedReason::LineTooLong)], 1u);
}

}  // namespace
