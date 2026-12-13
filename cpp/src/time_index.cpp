#include "memtrace/time_index.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string_view>

#include "memtrace/line_parser.hpp"

namespace memtrace {

namespace {

constexpr char kIndexMagic[8] = {'M', 'T', 'I', 'D', 'X', '0', '0', '1'};
constexpr size_t kScanReadBufBytes = 256 * 1024;

int64_t floor_div(int64_t a, int64_t b) noexcept {
    int64_t q = a / b;
    int64_t r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) {
        --q;
    }
    return q;
}

void sort_bank_slice(BankColumns& banks, uint32_t begin, uint32_t end) {
    if (end <= begin + 1) {
        return;
    }
    const size_t n = static_cast<size_t>(end - begin);
    // Insertion sort on small bank slices (typically <= 16 elements) avoids heap allocs
    for (size_t i = 1; i < n; ++i) {
        size_t cur = begin + i;
        uint16_t id = banks.bank_id[cur];
        uint64_t cnt = banks.count[cur];
        uint32_t min_l = banks.min_lat[cur];
        uint32_t max_l = banks.max_lat[cur];
        uint64_t corr = banks.corr_ecc[cur];
        uint64_t uncorr = banks.uncorr_ecc[cur];

        size_t j = cur;
        while (j > begin && banks.bank_id[j - 1] > id) {
            banks.bank_id[j] = banks.bank_id[j - 1];
            banks.count[j] = banks.count[j - 1];
            banks.min_lat[j] = banks.min_lat[j - 1];
            banks.max_lat[j] = banks.max_lat[j - 1];
            banks.corr_ecc[j] = banks.corr_ecc[j - 1];
            banks.uncorr_ecc[j] = banks.uncorr_ecc[j - 1];
            --j;
        }
        banks.bank_id[j] = id;
        banks.count[j] = cnt;
        banks.min_lat[j] = min_l;
        banks.max_lat[j] = max_l;
        banks.corr_ecc[j] = corr;
        banks.uncorr_ecc[j] = uncorr;
    }
}

void accumulate_agg(QueryResult& dst,
                    uint64_t count,
                    uint32_t min_lat,
                    uint32_t max_lat,
                    uint64_t corr,
                    uint64_t uncorr) noexcept {
    if (count == 0) {
        return;
    }
    if (dst.count == 0) {
        dst.min_latency_ns = min_lat;
        dst.max_latency_ns = max_lat;
    } else {
        dst.min_latency_ns = std::min(dst.min_latency_ns, min_lat);
        dst.max_latency_ns = std::max(dst.max_latency_ns, max_lat);
    }
    dst.count += count;
    dst.correctable_ecc += corr;
    dst.uncorrectable_ecc += uncorr;
}

void scan_file_byte_range(const std::string& input_tsv_path,
                          uint64_t start_off,
                          uint64_t end_off,
                          int64_t from_ms,
                          int64_t to_ms,
                          std::optional<uint16_t> bank_filter,
                          QueryResult& res) {
    if (start_off >= end_off) {
        return;
    }
    std::ifstream in(input_tsv_path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Cannot open TSV file for query scan: " + input_tsv_path);
    }
    in.seekg(static_cast<std::streamoff>(start_off), std::ios::beg);
    if (!in) {
        throw std::runtime_error("Failed to seek TSV file for query scan");
    }

    std::vector<char> buf(kScanReadBufBytes);
    std::string carry;
    carry.reserve(kMaxLineLength + 2);
    bool line_too_long = false;

    auto process_line = [&](std::string_view raw) {
        if (!raw.empty() && raw.back() == '\r') {
            raw.remove_suffix(1);
        }
        if (line_too_long) {
            return;
        }
        ++res.records_scanned;
        ParsedRecord rec{};
        MalformedReason reason = MalformedReason::EmptyLine;
        if (!parse_line(raw, rec, reason)) {
            return;
        }
        if (rec.timestamp_ms < from_ms || rec.timestamp_ms > to_ms) {
            return;
        }
        if (bank_filter.has_value() && rec.bank != *bank_filter) {
            return;
        }
        uint64_t corr = (rec.ecc_status == EccStatus::Correctable) ? 1 : 0;
        uint64_t uncorr = (rec.ecc_status == EccStatus::Uncorrectable) ? 1 : 0;
        accumulate_agg(res, 1, rec.latency_ns, rec.latency_ns, corr, uncorr);
    };

    uint64_t remaining = end_off - start_off;
    while (remaining > 0) {
        size_t to_read = static_cast<size_t>(
            std::min<uint64_t>(buf.size(), remaining));
        in.read(buf.data(), static_cast<std::streamsize>(to_read));
        std::streamsize got_signed = in.gcount();
        if (got_signed <= 0) {
            break;
        }
        size_t got = static_cast<size_t>(got_signed);
        remaining -= static_cast<uint64_t>(got);

        size_t seg_start = 0;
        while (seg_start < got) {
            const void* nl = std::memchr(buf.data() + seg_start, '\n', got - seg_start);
            if (nl == nullptr) {
                size_t tail = got - seg_start;
                if (!line_too_long) {
                    if (carry.size() + tail > kMaxLineLength + 1) {
                        line_too_long = true;
                        carry.clear();
                    } else {
                        carry.append(buf.data() + seg_start, tail);
                    }
                }
                break;
            }
            size_t nl_idx = static_cast<const char*>(nl) - buf.data();
            size_t seg_len = nl_idx - seg_start;
            if (line_too_long) {
                process_line(std::string_view{});
                line_too_long = false;
                carry.clear();
            } else if (!carry.empty()) {
                if (carry.size() + seg_len > kMaxLineLength + 1) {
                    line_too_long = true;
                    carry.clear();
                    process_line(std::string_view{});
                    line_too_long = false;
                } else {
                    carry.append(buf.data() + seg_start, seg_len);
                    process_line(carry);
                    carry.clear();
                }
            } else {
                process_line(std::string_view(buf.data() + seg_start, seg_len));
            }
            seg_start = nl_idx + 1;
        }
    }

    if (line_too_long || !carry.empty()) {
        process_line(carry);
    }
}

template <typename T>
void write_pod(std::ofstream& out, const T& val) {
    out.write(reinterpret_cast<const char*>(&val), sizeof(T));
}

template <typename T>
void read_pod(std::ifstream& in, T& val) {
    in.read(reinterpret_cast<char*>(&val), sizeof(T));
    if (!in) {
        throw std::runtime_error("Unexpected EOF while reading TimeIndex file");
    }
}

template <typename T>
void write_vec(std::ofstream& out, const std::vector<T>& vec) {
    if (!vec.empty()) {
        out.write(reinterpret_cast<const char*>(vec.data()),
                  static_cast<std::streamsize>(vec.size() * sizeof(T)));
    }
}

template <typename T>
void read_vec(std::ifstream& in, std::vector<T>& vec, size_t count) {
    vec.resize(count);
    if (count > 0) {
        in.read(reinterpret_cast<char*>(vec.data()),
                static_cast<std::streamsize>(count * sizeof(T)));
        if (!in) {
            throw std::runtime_error("Unexpected EOF while reading TimeIndex vector");
        }
    }
}

}  // namespace

TimeIndexBuilder::TimeIndexBuilder(int64_t bucket_seconds, size_t reserve_buckets)
    : bucket_seconds_(bucket_seconds > 0 ? bucket_seconds : 1) {
    buckets_.reserve(reserve_buckets);
    banks_.reserve(reserve_buckets * 16);
    fast_bank_slot_.fill(-1);
}

void TimeIndexBuilder::start_new_bucket(int64_t b_sec, uint64_t start_off, uint64_t end_off) {
    if (!buckets_.bucket_sec.empty()) {
        close_active_bucket();
    }
    buckets_.bucket_sec.push_back(b_sec);
    buckets_.start_offset.push_back(start_off);
    buckets_.end_offset.push_back(end_off);
    buckets_.total_count.push_back(0);
    buckets_.total_min_lat.push_back(std::numeric_limits<uint32_t>::max());
    buckets_.total_max_lat.push_back(0);
    buckets_.total_corr_ecc.push_back(0);
    buckets_.total_uncorr_ecc.push_back(0);
    uint32_t b_start = static_cast<uint32_t>(banks_.size());
    buckets_.bank_begin.push_back(b_start);
    buckets_.bank_end.push_back(b_start);
    fast_bank_slot_.fill(-1);
}

void TimeIndexBuilder::close_active_bucket() {
    if (buckets_.bucket_sec.empty()) {
        return;
    }
    size_t idx = buckets_.size() - 1;
    uint32_t b_end = static_cast<uint32_t>(banks_.size());
    buckets_.bank_end[idx] = b_end;
    sort_bank_slice(banks_, buckets_.bank_begin[idx], b_end);
}

size_t TimeIndexBuilder::find_or_insert_bank(uint16_t bank) {
    if (bank < kFastBankCacheSize) {
        int32_t slot = fast_bank_slot_[bank];
        if (slot >= 0) {
            return static_cast<size_t>(slot);
        }
    } else {
        uint32_t start = buckets_.bank_begin.back();
        size_t total = banks_.size();
        for (size_t i = start; i < total; ++i) {
            if (banks_.bank_id[i] == bank) {
                return i;
            }
        }
    }

    size_t new_slot = banks_.size();
    banks_.bank_id.push_back(bank);
    banks_.count.push_back(0);
    banks_.min_lat.push_back(std::numeric_limits<uint32_t>::max());
    banks_.max_lat.push_back(0);
    banks_.corr_ecc.push_back(0);
    banks_.uncorr_ecc.push_back(0);
    if (bank < kFastBankCacheSize) {
        fast_bank_slot_[bank] = static_cast<int32_t>(new_slot);
    }
    return new_slot;
}

void TimeIndexBuilder::add_record(const ParsedRecord& rec,
                                  uint64_t line_start_offset,
                                  uint64_t line_end_offset) {
    if (finalized_) {
        throw std::runtime_error("Cannot add_record after TimeIndexBuilder::finalize()");
    }
    if (!has_records_) {
        has_records_ = true;
        min_ts_ms_ = rec.timestamp_ms;
        max_ts_ms_ = rec.timestamp_ms;
    } else {
        if (rec.timestamp_ms < max_ts_ms_) {
            throw std::runtime_error(
                "Input timestamps are not monotonically non-decreasing; TimeIndex requires ordered timestamps");
        }
        max_ts_ms_ = rec.timestamp_ms;
    }

    const int64_t bucket_ms = bucket_seconds_ * 1000LL;
    const int64_t b_sec = floor_div(rec.timestamp_ms, bucket_ms) * bucket_seconds_;

    if (buckets_.bucket_sec.empty() || b_sec > buckets_.bucket_sec.back()) {
        start_new_bucket(b_sec, line_start_offset, line_end_offset);
    } else {
        buckets_.start_offset.back() = std::min(buckets_.start_offset.back(), line_start_offset);
        buckets_.end_offset.back() = std::max(buckets_.end_offset.back(), line_end_offset);
    }

    size_t bi = buckets_.size() - 1;
    ++buckets_.total_count[bi];
    buckets_.total_min_lat[bi] = std::min(buckets_.total_min_lat[bi], rec.latency_ns);
    buckets_.total_max_lat[bi] = std::max(buckets_.total_max_lat[bi], rec.latency_ns);
    const uint64_t corr = (rec.ecc_status == EccStatus::Correctable) ? 1 : 0;
    const uint64_t uncorr = (rec.ecc_status == EccStatus::Uncorrectable) ? 1 : 0;
    buckets_.total_corr_ecc[bi] += corr;
    buckets_.total_uncorr_ecc[bi] += uncorr;

    size_t bslot = find_or_insert_bank(rec.bank);
    ++banks_.count[bslot];
    banks_.min_lat[bslot] = std::min(banks_.min_lat[bslot], rec.latency_ns);
    banks_.max_lat[bslot] = std::max(banks_.max_lat[bslot], rec.latency_ns);
    banks_.corr_ecc[bslot] += corr;
    banks_.uncorr_ecc[bslot] += uncorr;
}

void TimeIndexBuilder::finalize() {
    if (!finalized_) {
        close_active_bucket();
        finalized_ = true;
    }
}

void TimeIndexBuilder::release() noexcept {
    buckets_ = BucketColumns{};
    banks_ = BankColumns{};
    has_records_ = false;
}

TimeIndex TimeIndex::merge(std::vector<TimeIndexBuilder>& workers) {
    int64_t bucket_secs = 1;
    size_t est_buckets = 0;
    size_t est_banks = 0;
    size_t non_empty_count = 0;
    size_t first_non_empty = 0;
    for (size_t idx = 0; idx < workers.size(); ++idx) {
        workers[idx].finalize();
        bucket_secs = workers[idx].bucket_seconds();
        if (!workers[idx].empty()) {
            if (non_empty_count == 0) {
                first_non_empty = idx;
            }
            ++non_empty_count;
            est_buckets += workers[idx].buckets().size();
            est_banks += workers[idx].banks().size();
        }
    }

    if (non_empty_count == 1) {
        TimeIndex out(bucket_secs);
        auto& w = workers[first_non_empty];
        out.has_records_ = true;
        out.min_ts_ms_ = w.min_ts_ms();
        out.max_ts_ms_ = w.max_ts_ms();
        out.buckets_ = std::move(w.mutable_buckets());
        out.banks_ = std::move(w.mutable_banks());
        return out;
    }

    TimeIndex out(bucket_secs);
    out.buckets_.reserve(est_buckets);
    out.banks_.reserve(est_banks);

    int64_t prev_max_ts = std::numeric_limits<int64_t>::min();

    for (auto& w : workers) {
        if (w.empty()) {
            continue;
        }
        if (!out.has_records_) {
            out.has_records_ = true;
            out.min_ts_ms_ = w.min_ts_ms();
            out.max_ts_ms_ = w.max_ts_ms();
        } else {
            if (w.min_ts_ms() < prev_max_ts) {
                throw std::runtime_error(
                    "Cross-chunk timestamps are not monotonically non-decreasing; TimeIndex requires ordered timestamps");
            }
            out.max_ts_ms_ = w.max_ts_ms();
        }
        prev_max_ts = w.max_ts_ms();

        const auto& wb = w.buckets();
        const auto& wk = w.banks();

        for (size_t i = 0; i < wb.size(); ++i) {
            int64_t sec = wb.bucket_sec[i];
            if (!out.buckets_.bucket_sec.empty() && out.buckets_.bucket_sec.back() == sec) {
                size_t dst_b = out.buckets_.size() - 1;
                out.buckets_.start_offset[dst_b] =
                    std::min(out.buckets_.start_offset[dst_b], wb.start_offset[i]);
                out.buckets_.end_offset[dst_b] =
                    std::max(out.buckets_.end_offset[dst_b], wb.end_offset[i]);
                out.buckets_.total_count[dst_b] += wb.total_count[i];
                out.buckets_.total_min_lat[dst_b] =
                    std::min(out.buckets_.total_min_lat[dst_b], wb.total_min_lat[i]);
                out.buckets_.total_max_lat[dst_b] =
                    std::max(out.buckets_.total_max_lat[dst_b], wb.total_max_lat[i]);
                out.buckets_.total_corr_ecc[dst_b] += wb.total_corr_ecc[i];
                out.buckets_.total_uncorr_ecc[dst_b] += wb.total_uncorr_ecc[i];

                // Merge sorted bank entries for boundary bucket
                uint32_t a_begin = out.buckets_.bank_begin[dst_b];
                uint32_t a_end = out.buckets_.bank_end[dst_b];
                uint32_t b_begin = wb.bank_begin[i];
                uint32_t b_end = wb.bank_end[i];

                for (uint32_t bj = b_begin; bj < b_end; ++bj) {
                    uint16_t bid = wk.bank_id[bj];
                    bool found = false;
                    for (uint32_t aj = a_begin; aj < a_end; ++aj) {
                        if (out.banks_.bank_id[aj] == bid) {
                            out.banks_.count[aj] += wk.count[bj];
                            out.banks_.min_lat[aj] =
                                std::min(out.banks_.min_lat[aj], wk.min_lat[bj]);
                            out.banks_.max_lat[aj] =
                                std::max(out.banks_.max_lat[aj], wk.max_lat[bj]);
                            out.banks_.corr_ecc[aj] += wk.corr_ecc[bj];
                            out.banks_.uncorr_ecc[aj] += wk.uncorr_ecc[bj];
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        out.banks_.bank_id.push_back(bid);
                        out.banks_.count.push_back(wk.count[bj]);
                        out.banks_.min_lat.push_back(wk.min_lat[bj]);
                        out.banks_.max_lat.push_back(wk.max_lat[bj]);
                        out.banks_.corr_ecc.push_back(wk.corr_ecc[bj]);
                        out.banks_.uncorr_ecc.push_back(wk.uncorr_ecc[bj]);
                    }
                }
                out.buckets_.bank_end[dst_b] = static_cast<uint32_t>(out.banks_.size());
                sort_bank_slice(out.banks_, a_begin, out.buckets_.bank_end[dst_b]);
            } else {
                out.buckets_.bucket_sec.push_back(sec);
                out.buckets_.start_offset.push_back(wb.start_offset[i]);
                out.buckets_.end_offset.push_back(wb.end_offset[i]);
                out.buckets_.total_count.push_back(wb.total_count[i]);
                out.buckets_.total_min_lat.push_back(wb.total_min_lat[i]);
                out.buckets_.total_max_lat.push_back(wb.total_max_lat[i]);
                out.buckets_.total_corr_ecc.push_back(wb.total_corr_ecc[i]);
                out.buckets_.total_uncorr_ecc.push_back(wb.total_uncorr_ecc[i]);

                uint32_t dst_begin = static_cast<uint32_t>(out.banks_.size());
                uint32_t src_begin = wb.bank_begin[i];
                uint32_t src_end = wb.bank_end[i];
                for (uint32_t j = src_begin; j < src_end; ++j) {
                    out.banks_.bank_id.push_back(wk.bank_id[j]);
                    out.banks_.count.push_back(wk.count[j]);
                    out.banks_.min_lat.push_back(wk.min_lat[j]);
                    out.banks_.max_lat.push_back(wk.max_lat[j]);
                    out.banks_.corr_ecc.push_back(wk.corr_ecc[j]);
                    out.banks_.uncorr_ecc.push_back(wk.uncorr_ecc[j]);
                }
                uint32_t dst_end = static_cast<uint32_t>(out.banks_.size());
                out.buckets_.bank_begin.push_back(dst_begin);
                out.buckets_.bank_end.push_back(dst_end);
            }
        }
        w.release();
    }

    return out;
}

void TimeIndex::save_to_file(const std::string& index_path) const {
    std::error_code ec;
    std::filesystem::path p(index_path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    std::ofstream out(index_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error("Cannot open index file for writing: " + index_path);
    }

    out.write(kIndexMagic, sizeof(kIndexMagic));
    uint64_t num_buckets = buckets_.size();
    uint64_t num_banks = banks_.size();
    uint8_t has_rec = has_records_ ? 1 : 0;
    write_pod(out, bucket_seconds_);
    write_pod(out, has_rec);
    write_pod(out, min_ts_ms_);
    write_pod(out, max_ts_ms_);
    write_pod(out, num_buckets);
    write_pod(out, num_banks);

    write_vec(out, buckets_.bucket_sec);
    write_vec(out, buckets_.start_offset);
    write_vec(out, buckets_.end_offset);
    write_vec(out, buckets_.total_count);
    write_vec(out, buckets_.total_min_lat);
    write_vec(out, buckets_.total_max_lat);
    write_vec(out, buckets_.total_corr_ecc);
    write_vec(out, buckets_.total_uncorr_ecc);
    write_vec(out, buckets_.bank_begin);
    write_vec(out, buckets_.bank_end);

    write_vec(out, banks_.bank_id);
    write_vec(out, banks_.count);
    write_vec(out, banks_.min_lat);
    write_vec(out, banks_.max_lat);
    write_vec(out, banks_.corr_ecc);
    write_vec(out, banks_.uncorr_ecc);

    if (!out) {
        throw std::runtime_error("Failed writing TimeIndex file: " + index_path);
    }
}

TimeIndex TimeIndex::load_from_file(const std::string& index_path) {
    std::ifstream in(index_path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Cannot open TimeIndex file: " + index_path);
    }

    char magic[8]{};
    in.read(magic, sizeof(magic));
    if (!in || std::memcmp(magic, kIndexMagic, sizeof(kIndexMagic)) != 0) {
        throw std::runtime_error("Invalid TimeIndex file magic header: " + index_path);
    }

    int64_t bucket_secs = 1;
    uint8_t has_rec = 0;
    int64_t min_ms = 0;
    int64_t max_ms = 0;
    uint64_t num_buckets = 0;
    uint64_t num_banks = 0;

    read_pod(in, bucket_secs);
    read_pod(in, has_rec);
    read_pod(in, min_ms);
    read_pod(in, max_ms);
    read_pod(in, num_buckets);
    read_pod(in, num_banks);

    TimeIndex idx(bucket_secs);
    idx.has_records_ = (has_rec != 0);
    idx.min_ts_ms_ = min_ms;
    idx.max_ts_ms_ = max_ms;

    const size_t nb = static_cast<size_t>(num_buckets);
    const size_t nk = static_cast<size_t>(num_banks);

    read_vec(in, idx.buckets_.bucket_sec, nb);
    read_vec(in, idx.buckets_.start_offset, nb);
    read_vec(in, idx.buckets_.end_offset, nb);
    read_vec(in, idx.buckets_.total_count, nb);
    read_vec(in, idx.buckets_.total_min_lat, nb);
    read_vec(in, idx.buckets_.total_max_lat, nb);
    read_vec(in, idx.buckets_.total_corr_ecc, nb);
    read_vec(in, idx.buckets_.total_uncorr_ecc, nb);
    read_vec(in, idx.buckets_.bank_begin, nb);
    read_vec(in, idx.buckets_.bank_end, nb);

    read_vec(in, idx.banks_.bank_id, nk);
    read_vec(in, idx.banks_.count, nk);
    read_vec(in, idx.banks_.min_lat, nk);
    read_vec(in, idx.banks_.max_lat, nk);
    read_vec(in, idx.banks_.corr_ecc, nk);
    read_vec(in, idx.banks_.uncorr_ecc, nk);

    return idx;
}

QueryResult TimeIndex::query(const std::string& input_tsv_path,
                             int64_t from_ms,
                             int64_t to_ms,
                             std::optional<uint16_t> bank_filter) const {
    if (from_ms > to_ms) {
        throw std::invalid_argument("Query start timestamp (--from) must be <= end timestamp (--to)");
    }
    auto t0 = std::chrono::steady_clock::now();

    QueryResult res;
    if (!has_records_ || buckets_.bucket_sec.empty() || to_ms < min_ts_ms_ || from_ms > max_ts_ms_) {
        auto t1 = std::chrono::steady_clock::now();
        res.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        return res;
    }

    const int64_t bucket_ms = bucket_seconds_ * 1000LL;
    const int64_t b1 = floor_div(from_ms, bucket_ms) * bucket_seconds_;
    const int64_t b2 = floor_div(to_ms, bucket_ms) * bucket_seconds_;

    const auto& secs = buckets_.bucket_sec;
    auto it_start = std::lower_bound(secs.begin(), secs.end(), b1);
    auto it_end = std::upper_bound(secs.begin(), secs.end(), b2);
    if (it_start == it_end) {
        auto t1 = std::chrono::steady_clock::now();
        res.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        return res;
    }

    const size_t first_idx = static_cast<size_t>(it_start - secs.begin());
    const size_t last_idx = static_cast<size_t>(it_end - secs.begin()) - 1;

    auto add_middle_bucket = [&](size_t bi) {
        ++res.buckets_touched;
        ++res.middle_buckets_used;
        if (!bank_filter.has_value()) {
            accumulate_agg(res,
                           buckets_.total_count[bi],
                           buckets_.total_min_lat[bi],
                           buckets_.total_max_lat[bi],
                           buckets_.total_corr_ecc[bi],
                           buckets_.total_uncorr_ecc[bi]);
            return;
        }
        uint16_t target = *bank_filter;
        uint32_t begin = buckets_.bank_begin[bi];
        uint32_t end = buckets_.bank_end[bi];
        auto b_it = std::lower_bound(banks_.bank_id.begin() + begin,
                                     banks_.bank_id.begin() + end,
                                     target);
        if (b_it != banks_.bank_id.begin() + end && *b_it == target) {
            size_t slot = static_cast<size_t>(b_it - banks_.bank_id.begin());
            accumulate_agg(res,
                           banks_.count[slot],
                           banks_.min_lat[slot],
                           banks_.max_lat[slot],
                           banks_.corr_ecc[slot],
                           banks_.uncorr_ecc[slot]);
        }
    };

    auto scan_edge_bucket = [&](size_t bi) {
        ++res.buckets_touched;
        ++res.edge_buckets_scanned;
        scan_file_byte_range(input_tsv_path,
                             buckets_.start_offset[bi],
                             buckets_.end_offset[bi],
                             from_ms,
                             to_ms,
                             bank_filter,
                             res);
    };

    if (first_idx == last_idx) {
        if (secs[first_idx] > b1 && secs[first_idx] < b2) {
            add_middle_bucket(first_idx);
        } else {
            scan_edge_bucket(first_idx);
        }
    } else {
        if (secs[first_idx] == b1) {
            scan_edge_bucket(first_idx);
        } else {
            add_middle_bucket(first_idx);
        }
        for (size_t bi = first_idx + 1; bi < last_idx; ++bi) {
            add_middle_bucket(bi);
        }
        if (secs[last_idx] == b2) {
            scan_edge_bucket(last_idx);
        } else {
            add_middle_bucket(last_idx);
        }
    }

    auto t1 = std::chrono::steady_clock::now();
    res.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return res;
}

QueryResult query_brute_force(const std::string& input_tsv_path,
                              int64_t from_ms,
                              int64_t to_ms,
                              std::optional<uint16_t> bank_filter) {
    if (from_ms > to_ms) {
        throw std::invalid_argument("Query start timestamp (--from) must be <= end timestamp (--to)");
    }
    auto t0 = std::chrono::steady_clock::now();
    std::error_code ec;
    uint64_t file_size = std::filesystem::file_size(input_tsv_path, ec);
    if (ec) {
        throw std::runtime_error("Cannot stat TSV file '" + input_tsv_path + "': " + ec.message());
    }
    QueryResult res;
    scan_file_byte_range(input_tsv_path, 0, file_size, from_ms, to_ms, bank_filter, res);
    auto t1 = std::chrono::steady_clock::now();
    res.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return res;
}

size_t build_naive_map_index_for_profile(const std::string& input_tsv_path, int64_t bucket_seconds) {
    struct NaiveBankAgg {
        uint64_t count = 0;
        uint32_t min_lat = std::numeric_limits<uint32_t>::max();
        uint32_t max_lat = 0;
        uint64_t corr = 0;
        uint64_t uncorr = 0;
    };
    struct NaiveBucket {
        uint64_t start_offset = std::numeric_limits<uint64_t>::max();
        uint64_t end_offset = 0;
        NaiveBankAgg total;
        std::map<uint16_t, NaiveBankAgg> per_bank;
    };

    std::ifstream in(input_tsv_path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Cannot open TSV file for profile: " + input_tsv_path);
    }

    std::map<int64_t, NaiveBucket> index_map;
    std::string line;
    uint64_t offset = 0;
    const int64_t bucket_ms = (bucket_seconds > 0 ? bucket_seconds : 1) * 1000LL;

    while (std::getline(in, line)) {
        uint64_t line_start = offset;
        uint64_t line_end = offset + line.size() + (in.eof() ? 0 : 1);
        offset = line_end;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        ParsedRecord rec{};
        MalformedReason reason = MalformedReason::EmptyLine;
        if (!parse_line(line, rec, reason)) {
            continue;
        }
        int64_t b_sec = floor_div(rec.timestamp_ms, bucket_ms) * bucket_seconds;
        auto& bucket = index_map[b_sec];
        bucket.start_offset = std::min(bucket.start_offset, line_start);
        bucket.end_offset = std::max(bucket.end_offset, line_end);
        ++bucket.total.count;
        bucket.total.min_lat = std::min(bucket.total.min_lat, rec.latency_ns);
        bucket.total.max_lat = std::max(bucket.total.max_lat, rec.latency_ns);
        uint64_t c = (rec.ecc_status == EccStatus::Correctable) ? 1 : 0;
        uint64_t u = (rec.ecc_status == EccStatus::Uncorrectable) ? 1 : 0;
        bucket.total.corr += c;
        bucket.total.uncorr += u;

        auto& b_agg = bucket.per_bank[rec.bank];
        ++b_agg.count;
        b_agg.min_lat = std::min(b_agg.min_lat, rec.latency_ns);
        b_agg.max_lat = std::max(b_agg.max_lat, rec.latency_ns);
        b_agg.corr += c;
        b_agg.uncorr += u;
    }

    size_t entries = 0;
    for (const auto& kv : index_map) {
        entries += kv.second.per_bank.size();
    }
    return entries;
}

std::string query_result_to_json(const QueryResult& res) {
    std::ostringstream oss;
    oss << "{\n";
    oss << "  \"count\": " << res.count << ",\n";
    if (res.count > 0) {
        oss << "  \"min_latency_ns\": " << res.min_latency_ns << ",\n";
        oss << "  \"max_latency_ns\": " << res.max_latency_ns << ",\n";
    } else {
        oss << "  \"min_latency_ns\": null,\n";
        oss << "  \"max_latency_ns\": null,\n";
    }
    oss << "  \"correctable_ecc\": " << res.correctable_ecc << ",\n";
    oss << "  \"uncorrectable_ecc\": " << res.uncorrectable_ecc << ",\n";
    oss << "  \"buckets_touched\": " << res.buckets_touched << ",\n";
    oss << "  \"middle_buckets_used\": " << res.middle_buckets_used << ",\n";
    oss << "  \"edge_buckets_scanned\": " << res.edge_buckets_scanned << ",\n";
    oss << "  \"records_scanned\": " << res.records_scanned << ",\n";
    oss << "  \"elapsed_ms\": " << res.elapsed_ms << "\n";
    oss << "}\n";
    return oss.str();
}

}  // namespace memtrace
