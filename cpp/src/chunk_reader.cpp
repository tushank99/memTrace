#include "memtrace/chunk_reader.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "memtrace/line_parser.hpp"
#include "memtrace/time_index.hpp"

namespace memtrace {

namespace {

constexpr uint64_t kMinChunkBytes = 64 * 1024;
constexpr size_t kReadBufferBytes = 1024 * 1024;       // 1 MB per worker
constexpr size_t kBoundaryScanBytes = 64 * 1024;       // 64 KB
constexpr size_t kFlushThresholdBytes = 4 * 1024 * 1024;  // 4 MB spill threshold
constexpr const char* kCsvHeader =
    "timestamp,stack,channel,bank,row,column,operation,latency_ns,temperature_C,ecc_status\n";

bool is_null_sink(const std::string& path) {
    return path.empty() || path == "/dev/null" || path == "NUL" || path == "nul";
}

uint64_t find_next_newline_end(std::ifstream& in, uint64_t offset, uint64_t file_size) {
    if (offset >= file_size) {
        return file_size;
    }
    in.clear();
    in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!in) {
        throw std::runtime_error("Failed to seek input file during chunk splitting");
    }

    std::vector<char> buf(kBoundaryScanBytes);
    uint64_t pos = offset;
    while (pos < file_size) {
        size_t to_read = static_cast<size_t>(
            std::min<uint64_t>(buf.size(), file_size - pos));
        in.read(buf.data(), static_cast<std::streamsize>(to_read));
        std::streamsize got = in.gcount();
        if (got <= 0) {
            break;
        }
        const void* nl = std::memchr(buf.data(), '\n', static_cast<size_t>(got));
        if (nl != nullptr) {
            size_t idx = static_cast<const char*>(nl) - buf.data();
            return pos + static_cast<uint64_t>(idx) + 1;
        }
        pos += static_cast<uint64_t>(got);
    }
    return file_size;
}

struct WorkerResult {
    uint64_t total_lines = 0;
    uint64_t valid_records = 0;
    uint64_t malformed_records = 0;
    std::array<uint64_t, static_cast<size_t>(MalformedReason::Count)> malformed_by_reason{};
    std::string out_buf;
    std::filesystem::path spill_path;
    bool used_spill = false;
    TimeIndexBuilder index_builder{1, 128};
    std::exception_ptr error;
};

struct TempFileGuard {
    std::vector<WorkerResult>& results;
    ~TempFileGuard() {
        std::error_code ec;
        for (const auto& r : results) {
            if (r.used_spill && !r.spill_path.empty()) {
                std::filesystem::remove(r.spill_path, ec);
            }
        }
    }
};

struct ThreadJoinGuard {
    std::vector<std::thread>& threads;
    ~ThreadJoinGuard() {
        for (auto& t : threads) {
            if (t.joinable()) {
                t.join();
            }
        }
    }
};

std::filesystem::path make_unique_spill_path(size_t worker_id) {
    static std::atomic<uint64_t> counter{0};
    uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
    auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    std::string filename = "memtrace_part_" + std::to_string(now) + "_" +
                           std::to_string(seq) + "_" + std::to_string(worker_id) + ".csv";
    return std::filesystem::temp_directory_path() / filename;
}

void flush_worker_buffer(WorkerResult& res, std::ofstream& spill_out, size_t worker_id) {
    if (res.out_buf.empty()) {
        return;
    }
    if (!res.used_spill) {
        res.spill_path = make_unique_spill_path(worker_id);
        spill_out.open(res.spill_path, std::ios::binary | std::ios::trunc);
        if (!spill_out) {
            throw std::runtime_error("Failed to open spill file: " + res.spill_path.string());
        }
        res.used_spill = true;
    }
    spill_out.write(res.out_buf.data(), static_cast<std::streamsize>(res.out_buf.size()));
    if (!spill_out) {
        throw std::runtime_error("Failed writing to spill file: " + res.spill_path.string());
    }
    res.out_buf.clear();
}

void process_range(const std::string& input_path,
                   uint64_t start,
                   uint64_t end,
                   size_t worker_id,
                   bool emit_output,
                   bool build_index,
                   WorkerResult& res) {
    if (start >= end) {
        return;
    }

    std::ifstream in(input_path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Failed to open input file in worker: " + input_path);
    }
    in.seekg(static_cast<std::streamoff>(start), std::ios::beg);
    if (!in) {
        throw std::runtime_error("Failed to seek input file in worker");
    }

    std::ofstream spill_out;
    std::vector<char> read_buf(kReadBufferBytes);
    std::string carry;
    carry.reserve(kMaxLineLength + 2);
    bool line_too_long = false;

    auto handle_line = [&](std::string_view raw_line, uint64_t line_start_off, uint64_t line_end_off) {
        if (!raw_line.empty() && raw_line.back() == '\r') {
            raw_line.remove_suffix(1);
        }
        ++res.total_lines;
        if (line_too_long) {
            ++res.malformed_records;
            ++res.malformed_by_reason[static_cast<size_t>(MalformedReason::LineTooLong)];
            return;
        }
        ParsedRecord rec{};
        MalformedReason reason = MalformedReason::EmptyLine;
        if (parse_line(raw_line, rec, reason)) {
            ++res.valid_records;
            if (build_index) {
                res.index_builder.add_record(rec, line_start_off, line_end_off);
            }
            if (emit_output) {
                append_csv_row(res.out_buf, rec);
                if (res.out_buf.size() >= kFlushThresholdBytes) {
                    flush_worker_buffer(res, spill_out, worker_id);
                }
            }
        } else {
            ++res.malformed_records;
            ++res.malformed_by_reason[static_cast<size_t>(reason)];
        }
    };

    uint64_t remaining = end - start;
    uint64_t buf_file_offset = start;
    uint64_t line_start_offset = start;

    while (remaining > 0) {
        size_t to_read = static_cast<size_t>(
            std::min<uint64_t>(read_buf.size(), remaining));
        in.read(read_buf.data(), static_cast<std::streamsize>(to_read));
        std::streamsize got_signed = in.gcount();
        if (got_signed <= 0) {
            throw std::runtime_error("Unexpected EOF while reading assigned chunk");
        }
        size_t got = static_cast<size_t>(got_signed);
        remaining -= static_cast<uint64_t>(got);

        size_t seg_start = 0;
        while (seg_start < got) {
            const void* nl = std::memchr(read_buf.data() + seg_start, '\n', got - seg_start);
            if (nl == nullptr) {
                size_t tail_len = got - seg_start;
                if (!line_too_long) {
                    // +1 allows trailing '\r' before a '\n' at start of next buffer
                    if (carry.size() + tail_len > kMaxLineLength + 1) {
                        line_too_long = true;
                        carry.clear();
                    } else {
                        carry.append(read_buf.data() + seg_start, tail_len);
                    }
                }
                break;
            }

            size_t nl_idx = static_cast<const char*>(nl) - read_buf.data();
            size_t seg_len = nl_idx - seg_start;
            uint64_t line_end_offset = buf_file_offset + static_cast<uint64_t>(nl_idx) + 1;

            if (line_too_long) {
                handle_line(std::string_view{}, line_start_offset, line_end_offset);
                line_too_long = false;
                carry.clear();
            } else if (!carry.empty()) {
                if (carry.size() + seg_len > kMaxLineLength + 1) {
                    line_too_long = true;
                    carry.clear();
                    handle_line(std::string_view{}, line_start_offset, line_end_offset);
                    line_too_long = false;
                } else {
                    carry.append(read_buf.data() + seg_start, seg_len);
                    handle_line(carry, line_start_offset, line_end_offset);
                    carry.clear();
                }
            } else {
                handle_line(std::string_view(read_buf.data() + seg_start, seg_len),
                            line_start_offset,
                            line_end_offset);
            }
            line_start_offset = line_end_offset;
            seg_start = nl_idx + 1;
        }
        buf_file_offset += static_cast<uint64_t>(got);
    }

    // Final line at EOF without trailing '\n'
    if (line_too_long || !carry.empty()) {
        handle_line(carry, line_start_offset, end);
        carry.clear();
        line_too_long = false;
    }

    if (res.used_spill && !res.out_buf.empty()) {
        flush_worker_buffer(res, spill_out, worker_id);
    }
    if (spill_out.is_open()) {
        spill_out.close();
    }
}

void append_file_contents(const std::filesystem::path& src_path, std::ofstream& dst) {
    std::ifstream src(src_path, std::ios::binary);
    if (!src) {
        throw std::runtime_error("Failed to reopen spill file: " + src_path.string());
    }
    std::vector<char> copy_buf(kReadBufferBytes);
    while (src) {
        src.read(copy_buf.data(), static_cast<std::streamsize>(copy_buf.size()));
        std::streamsize got = src.gcount();
        if (got > 0) {
            dst.write(copy_buf.data(), got);
            if (!dst) {
                throw std::runtime_error("Failed writing merged output CSV");
            }
        }
    }
}

}  // namespace

ParseSummary parse_file_multithreaded(const std::string& input_path,
                                      const std::string& output_csv_path,
                                      size_t threads,
                                      const std::string& output_index_path) {
    auto t0 = std::chrono::steady_clock::now();

    std::error_code ec;
    uint64_t file_size = std::filesystem::file_size(input_path, ec);
    if (ec) {
        throw std::runtime_error("Cannot stat input file '" + input_path + "': " + ec.message());
    }

    size_t requested_threads = std::max<size_t>(1, threads);
    size_t max_useful = static_cast<size_t>(
        std::max<uint64_t>(1, file_size / kMinChunkBytes));
    size_t num_workers = (file_size == 0) ? 1 : std::min(requested_threads, max_useful);

    std::vector<uint64_t> boundaries(num_workers + 1, 0);
    boundaries[0] = 0;
    boundaries[num_workers] = file_size;

    if (num_workers > 1) {
        std::ifstream scan_in(input_path, std::ios::binary);
        if (!scan_in) {
            throw std::runtime_error("Cannot open input file '" + input_path + "'");
        }
        for (size_t i = 1; i < num_workers; ++i) {
            uint64_t nominal = (file_size * i) / num_workers;
            if (nominal < boundaries[i - 1]) {
                nominal = boundaries[i - 1];
            }
            boundaries[i] = find_next_newline_end(scan_in, nominal, file_size);
        }
    }

    const bool emit_output = !is_null_sink(output_csv_path);
    const bool build_index = !output_index_path.empty();
    std::vector<WorkerResult> results(num_workers);
    TempFileGuard temp_guard{results};

    if (file_size > 0) {
        if (num_workers == 1) {
            process_range(input_path, boundaries[0], boundaries[1], 0, emit_output, build_index, results[0]);
        } else {
            std::vector<std::thread> workers;
            workers.reserve(num_workers);
            {
                ThreadJoinGuard join_guard{workers};
                for (size_t i = 0; i < num_workers; ++i) {
                    workers.emplace_back([&, i]() {
                        try {
                            process_range(input_path,
                                          boundaries[i],
                                          boundaries[i + 1],
                                          i,
                                          emit_output,
                                          build_index,
                                          results[i]);
                        } catch (...) {
                            results[i].error = std::current_exception();
                        }
                    });
                }
            }
            for (const auto& r : results) {
                if (r.error) {
                    std::rethrow_exception(r.error);
                }
            }
        }
    }

    if (build_index) {
        std::vector<TimeIndexBuilder> builders;
        builders.reserve(results.size());
        for (auto& r : results) {
            builders.push_back(std::move(r.index_builder));
        }
        TimeIndex merged = TimeIndex::merge(builders);
        merged.save_to_file(output_index_path);
    }

    if (emit_output) {
        std::filesystem::path out_p(output_csv_path);
        if (out_p.has_parent_path()) {
            std::filesystem::create_directories(out_p.parent_path(), ec);
        }
        std::ofstream out(output_csv_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("Failed to open output CSV: " + output_csv_path);
        }
        out.write(kCsvHeader, static_cast<std::streamsize>(std::strlen(kCsvHeader)));
        for (const auto& r : results) {
            if (r.used_spill) {
                append_file_contents(r.spill_path, out);
            } else if (!r.out_buf.empty()) {
                out.write(r.out_buf.data(), static_cast<std::streamsize>(r.out_buf.size()));
            }
            if (!out) {
                throw std::runtime_error("Failed writing output CSV: " + output_csv_path);
            }
        }
    }

    auto t1 = std::chrono::steady_clock::now();
    double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    ParseSummary summary;
    summary.input_file = input_path;
    summary.threads = num_workers;
    summary.elapsed_ms = elapsed_ms;
    for (const auto& r : results) {
        summary.total_lines += r.total_lines;
        summary.valid_records += r.valid_records;
        summary.malformed_records += r.malformed_records;
        for (size_t k = 0; k < summary.malformed_by_reason.size(); ++k) {
            summary.malformed_by_reason[k] += r.malformed_by_reason[k];
        }
    }
    return summary;
}

}  // namespace memtrace
