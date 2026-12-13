#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "memtrace/record.hpp"

namespace memtrace {

struct BucketColumns {
    std::vector<int64_t> bucket_sec;
    std::vector<uint64_t> start_offset;
    std::vector<uint64_t> end_offset;
    std::vector<uint64_t> total_count;
    std::vector<uint32_t> total_min_lat;
    std::vector<uint32_t> total_max_lat;
    std::vector<uint64_t> total_corr_ecc;
    std::vector<uint64_t> total_uncorr_ecc;
    std::vector<uint32_t> bank_begin;
    std::vector<uint32_t> bank_end;

    size_t size() const noexcept { return bucket_sec.size(); }

    void reserve(size_t n) {
        bucket_sec.reserve(n);
        start_offset.reserve(n);
        end_offset.reserve(n);
        total_count.reserve(n);
        total_min_lat.reserve(n);
        total_max_lat.reserve(n);
        total_corr_ecc.reserve(n);
        total_uncorr_ecc.reserve(n);
        bank_begin.reserve(n);
        bank_end.reserve(n);
    }
};

struct BankColumns {
    std::vector<uint16_t> bank_id;
    std::vector<uint64_t> count;
    std::vector<uint32_t> min_lat;
    std::vector<uint32_t> max_lat;
    std::vector<uint64_t> corr_ecc;
    std::vector<uint64_t> uncorr_ecc;

    size_t size() const noexcept { return bank_id.size(); }

    void reserve(size_t n) {
        bank_id.reserve(n);
        count.reserve(n);
        min_lat.reserve(n);
        max_lat.reserve(n);
        corr_ecc.reserve(n);
        uncorr_ecc.reserve(n);
    }
};

struct QueryResult {
    uint64_t count = 0;
    uint32_t min_latency_ns = 0;
    uint32_t max_latency_ns = 0;
    uint64_t correctable_ecc = 0;
    uint64_t uncorrectable_ecc = 0;
    uint64_t buckets_touched = 0;
    uint64_t middle_buckets_used = 0;
    uint64_t edge_buckets_scanned = 0;
    uint64_t records_scanned = 0;
    double elapsed_ms = 0.0;
};

class TimeIndexBuilder {
public:
    explicit TimeIndexBuilder(int64_t bucket_seconds = 1, size_t reserve_buckets = 1024);

    void add_record(const ParsedRecord& rec, uint64_t line_start_offset, uint64_t line_end_offset);
    void finalize();

    bool empty() const noexcept { return !has_records_; }
    int64_t bucket_seconds() const noexcept { return bucket_seconds_; }
    int64_t min_ts_ms() const noexcept { return min_ts_ms_; }
    int64_t max_ts_ms() const noexcept { return max_ts_ms_; }

    const BucketColumns& buckets() const noexcept { return buckets_; }
    const BankColumns& banks() const noexcept { return banks_; }
    BucketColumns& mutable_buckets() noexcept { return buckets_; }
    BankColumns& mutable_banks() noexcept { return banks_; }
    void release() noexcept;

private:
    static constexpr size_t kFastBankCacheSize = 64;

    void start_new_bucket(int64_t b_sec, uint64_t start_off, uint64_t end_off);
    void close_active_bucket();
    size_t find_or_insert_bank(uint16_t bank);

    int64_t bucket_seconds_ = 1;
    bool has_records_ = false;
    bool finalized_ = false;
    int64_t min_ts_ms_ = 0;
    int64_t max_ts_ms_ = 0;

    BucketColumns buckets_;
    BankColumns banks_;
    std::array<int32_t, kFastBankCacheSize> fast_bank_slot_{};
};

class TimeIndex {
public:
    TimeIndex() = default;
    explicit TimeIndex(int64_t bucket_seconds) : bucket_seconds_(bucket_seconds) {}

    static TimeIndex merge(std::vector<TimeIndexBuilder>& workers);
    static TimeIndex load_from_file(const std::string& index_path);
    void save_to_file(const std::string& index_path) const;

    QueryResult query(const std::string& input_tsv_path,
                      int64_t from_ms,
                      int64_t to_ms,
                      std::optional<uint16_t> bank_filter) const;

    size_t bucket_count() const noexcept { return buckets_.size(); }
    size_t bank_entry_count() const noexcept { return banks_.size(); }
    int64_t bucket_seconds() const noexcept { return bucket_seconds_; }
    int64_t min_ts_ms() const noexcept { return min_ts_ms_; }
    int64_t max_ts_ms() const noexcept { return max_ts_ms_; }
    const BucketColumns& buckets() const noexcept { return buckets_; }
    const BankColumns& banks() const noexcept { return banks_; }
    BucketColumns& mutable_buckets() noexcept { return buckets_; }
    BankColumns& mutable_banks() noexcept { return banks_; }
    void release() noexcept;

private:
    int64_t bucket_seconds_ = 1;
    bool has_records_ = false;
    int64_t min_ts_ms_ = 0;
    int64_t max_ts_ms_ = 0;
    BucketColumns buckets_;
    BankColumns banks_;
};

/**
 * Brute-force full-file scan for correctness verification and query latency benchmarking.
 */
QueryResult query_brute_force(const std::string& input_tsv_path,
                              int64_t from_ms,
                              int64_t to_ms,
                              std::optional<uint16_t> bank_filter);

/**
 * Naive std::map<int64_t, std::map<uint16_t, ...>> index builder used for before/after
 * Massif heap profiling comparison against the SoA TimeIndexBuilder.
 */
size_t build_naive_map_index_for_profile(const std::string& input_tsv_path, int64_t bucket_seconds = 1);

std::string query_result_to_json(const QueryResult& res);

}  // namespace memtrace
