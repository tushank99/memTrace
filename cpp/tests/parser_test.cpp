#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "memtrace/chunk_reader.hpp"
#include "memtrace/line_parser.hpp"
#include "memtrace/time_index.hpp"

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

std::string format_utc_ms(int64_t offset_ms) {
    int64_t sec_total = offset_ms / 1000;
    int ms = static_cast<int>(offset_ms % 1000);
    int sec = static_cast<int>(sec_total % 60);
    int min = static_cast<int>((sec_total / 60) % 60);
    int hour = 12 + static_cast<int>(sec_total / 3600);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "2026-12-13T%02d:%02d:%02d.%03dZ", hour, min, sec, ms);
    return std::string(buf);
}

TEST(TimeIndexTest, ThousandRandomQueriesMatchBruteForceAcrossParallelBuilds) {
    // 12,000 sorted records spanning ~25 seconds (with sparse gap between seconds 10 and 15)
    // plus interspersed malformed lines and CRLF endings to test edge offsets & chunk splits.
    std::ostringstream tsv;
    std::mt19937 rng(12345);
    std::uniform_int_distribution<int> lat_dist(20, 400);
    std::uniform_int_distribution<int> bank_dist(0, 15);
    std::uniform_int_distribution<int> ecc_dist(0, 99);

    int64_t base_epoch_ms = 0;
    ASSERT_TRUE(memtrace::parse_timestamp_utc_ms("2026-12-13T12:00:00.000Z", base_epoch_ms));

    std::vector<int64_t> all_ts;
    all_ts.reserve(12000);
    int64_t cur_offset_ms = 0;
    for (int i = 0; i < 12000; ++i) {
        if (i == 5000) {
            cur_offset_ms = 15000;  // 5-second sparse gap
        } else if (i % 5 == 0) {
            cur_offset_ms += 2;
        }
        all_ts.push_back(base_epoch_ms + cur_offset_ms);
        int bank = bank_dist(rng);
        int lat = lat_dist(rng);
        int e = ecc_dist(rng);
        const char* ecc = (e < 2) ? "uncorrectable" : ((e < 10) ? "correctable" : "OK");
        tsv << format_utc_ms(cur_offset_ms) << "\tstack_0" << (i % 8) << "\t"
            << (i % 8) << "\t" << bank << "\t" << (100 + i) << "\t" << (i % 64)
            << "\tREAD\t" << lat << "\t61.25\t" << ecc << ((i % 3 == 0) ? "\r\n" : "\n");
        if (i % 250 == 0) {
            tsv << "MALFORMED_LINE_IN_MIDDLE\n";
        }
    }

    TempFile in("time_index_12k.tsv", tsv.str());
    TempFile idx1_file("idx1.mtidx");
    TempFile idx4_file("idx4.mtidx");
    TempFile idx8_file("idx8.mtidx");

    memtrace::parse_file_multithreaded(in.str(), "", 1, idx1_file.str());
    memtrace::parse_file_multithreaded(in.str(), "", 4, idx4_file.str());
    memtrace::parse_file_multithreaded(in.str(), "", 8, idx8_file.str());

    // Parallel builds across 1, 4, 8 threads must produce byte-identical .idx files
    EXPECT_EQ(idx1_file.read_all(), idx4_file.read_all());
    EXPECT_EQ(idx1_file.read_all(), idx8_file.read_all());

    memtrace::TimeIndex loaded = memtrace::TimeIndex::load_from_file(idx4_file.str());
    ASSERT_GT(loaded.bucket_count(), 0u);

    std::uniform_int_distribution<int64_t> q_dist(base_epoch_ms - 1000, all_ts.back() + 1000);
    std::uniform_int_distribution<int> q_bank_dist(-1, 16);  // -1 = no bank filter, 16 = unseen bank

    // Build an in-memory ground-truth table of all valid records for fast 1,000-query brute-force oracle
    struct SimpleRec {
        int64_t ts_ms;
        uint16_t bank;
        uint32_t lat;
        EccStatus ecc;
    };
    std::vector<SimpleRec> oracle_recs;
    oracle_recs.reserve(12000);
    {
        std::ifstream fin(in.str(), std::ios::binary);
        std::string line;
        while (std::getline(fin, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            ParsedRecord rec{};
            MalformedReason mr = MalformedReason::EmptyLine;
            if (memtrace::parse_line(line, rec, mr)) {
                oracle_recs.push_back({rec.timestamp_ms, rec.bank, rec.latency_ns, rec.ecc_status});
            }
        }
    }
    ASSERT_EQ(oracle_recs.size(), 12000u);

    for (int q = 0; q < 1000; ++q) {
        int64_t a = q_dist(rng);
        int64_t b = q_dist(rng);
        if (a > b) {
            std::swap(a, b);
        }
        // Force occasional single-bucket sub-second queries (q % 10 == 0)
        if (q % 10 == 0) {
            a = all_ts[static_cast<size_t>(q * 11 % all_ts.size())];
            b = a + 200;
        }
        int bf = q_bank_dist(rng);
        std::optional<uint16_t> bank = (bf < 0) ? std::nullopt : std::optional<uint16_t>(static_cast<uint16_t>(bf));

        uint64_t exp_count = 0;
        uint32_t exp_min = std::numeric_limits<uint32_t>::max();
        uint32_t exp_max = 0;
        uint64_t exp_corr = 0;
        uint64_t exp_uncorr = 0;
        for (const auto& r : oracle_recs) {
            if (r.ts_ms < a || r.ts_ms > b) {
                continue;
            }
            if (bank.has_value() && r.bank != *bank) {
                continue;
            }
            ++exp_count;
            exp_min = std::min(exp_min, r.lat);
            exp_max = std::max(exp_max, r.lat);
            if (r.ecc == EccStatus::Correctable) {
                ++exp_corr;
            } else if (r.ecc == EccStatus::Uncorrectable) {
                ++exp_uncorr;
            }
        }

        auto actual = loaded.query(in.str(), a, b, bank);
        ASSERT_EQ(actual.count, exp_count) << "q=" << q << " from=" << a << " to=" << b;
        ASSERT_EQ(actual.correctable_ecc, exp_corr) << "q=" << q;
        ASSERT_EQ(actual.uncorrectable_ecc, exp_uncorr) << "q=" << q;
        if (exp_count > 0) {
            ASSERT_EQ(actual.min_latency_ns, exp_min) << "q=" << q;
            ASSERT_EQ(actual.max_latency_ns, exp_max) << "q=" << q;
        }

        // Also cross-check the disk-based query_brute_force() helper on a 25-query sample
        if (q < 25) {
            auto disk_bf = memtrace::query_brute_force(in.str(), a, b, bank);
            ASSERT_EQ(disk_bf.count, exp_count) << "disk q=" << q;
            ASSERT_EQ(disk_bf.correctable_ecc, exp_corr) << "disk q=" << q;
            ASSERT_EQ(disk_bf.uncorrectable_ecc, exp_uncorr) << "disk q=" << q;
        }
    }
}

TEST(TimeIndexTest, RejectsNonMonotonicTimestamps) {
    std::ostringstream tsv;
    // Construct a file large enough (>128 KB) to split across 2+ workers with an out-of-order timestamp
    for (int i = 0; i < 3000; ++i) {
        int64_t ms = (i == 2500) ? 100 : (i * 10);
        tsv << format_utc_ms(ms) << "\tstack_00\t0\t0\t1\t2\tREAD\t40\t55.0\tOK\n";
    }
    TempFile in("unsorted.tsv", tsv.str());
    TempFile idx("unsorted.idx");
    EXPECT_THROW(memtrace::parse_file_multithreaded(in.str(), "", 4, idx.str()), std::runtime_error);
}

TEST(TimeIndexTest, EmptyFileIndexBuildsAndQueriesSafely) {
    TempFile in("empty_idx.tsv", "");
    TempFile idx("empty.idx");
    memtrace::parse_file_multithreaded(in.str(), "", 4, idx.str());

    memtrace::TimeIndex loaded = memtrace::TimeIndex::load_from_file(idx.str());
    EXPECT_EQ(loaded.bucket_count(), 0u);

    int64_t t1 = 0;
    int64_t t2 = 0;
    ASSERT_TRUE(memtrace::parse_query_timestamp_utc_ms("2026-12-13T12:00:00Z", t1));
    ASSERT_TRUE(memtrace::parse_query_timestamp_utc_ms("2026-12-13T12:01:00Z", t2));
    auto res = loaded.query(in.str(), t1, t2, std::nullopt);
    EXPECT_EQ(res.count, 0u);
    EXPECT_EQ(res.min_latency_ns, 0u);
    EXPECT_EQ(res.max_latency_ns, 0u);
}

}  // namespace
