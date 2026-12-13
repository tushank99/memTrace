#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <numeric>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "memtrace/chunk_reader.hpp"
#include "memtrace/time_index.hpp"

namespace {

double percentile_sorted(const std::vector<double>& sorted, double pct) {
    if (sorted.empty()) {
        return 0.0;
    }
    size_t idx = static_cast<size_t>((pct / 100.0) * static_cast<double>(sorted.size() - 1));
    return sorted[idx];
}

}  // namespace

int main(int argc, char* argv[]) {
    std::string mode;
    std::string input_path;
    std::string index_path;
    size_t threads = 4;
    size_t num_queries = 1000;
    size_t scan_runs = 10;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--mode" && i + 1 < argc) {
            mode = argv[++i];
        } else if (arg == "--input" && i + 1 < argc) {
            input_path = argv[++i];
        } else if (arg == "--index" && i + 1 < argc) {
            index_path = argv[++i];
        } else if (arg == "--threads" && i + 1 < argc) {
            threads = static_cast<size_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--queries" && i + 1 < argc) {
            num_queries = static_cast<size_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--scan-runs" && i + 1 < argc) {
            scan_runs = static_cast<size_t>(std::strtoul(argv[++i], nullptr, 10));
        }
    }

    if (mode.empty() || input_path.empty()) {
        std::cerr << "Usage: " << argv[0]
                  << " --mode <build-aos|build-soa|query-bench> --input <file.tsv>"
                  << " [--index <file.idx>] [--threads N] [--queries 1000] [--scan-runs 10]\n";
        return 2;
    }

    try {
        if (mode == "build-aos") {
            auto t0 = std::chrono::steady_clock::now();
            size_t entries = memtrace::build_naive_map_index_for_profile(input_path, 1);
            auto t1 = std::chrono::steady_clock::now();
            double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            std::cout << "build-aos entries=" << entries << " elapsed_ms=" << ms << "\n";
        } else if (mode == "build-soa") {
            std::string idx_out = index_path.empty() ? (input_path + ".soa.idx") : index_path;
            auto t0 = std::chrono::steady_clock::now();
            memtrace::ParseSummary s = memtrace::parse_file_multithreaded(
                input_path, "", std::max<size_t>(1, threads), idx_out);
            auto t1 = std::chrono::steady_clock::now();
            double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            uint64_t idx_bytes = std::filesystem::file_size(idx_out);
            std::cout << "build-soa valid=" << s.valid_records
                      << " threads=" << s.threads
                      << " index_bytes=" << idx_bytes
                      << " elapsed_ms=" << ms << "\n";
        } else if (mode == "query-bench") {
            if (index_path.empty()) {
                std::cerr << "--index is required for query-bench\n";
                return 2;
            }
            memtrace::TimeIndex idx = memtrace::TimeIndex::load_from_file(index_path);
            int64_t min_ms = idx.min_ts_ms();
            int64_t max_ms = idx.max_ts_ms();
            std::mt19937_64 rng(42);
            std::uniform_int_distribution<int64_t> ts_dist(min_ms, max_ms);
            std::uniform_int_distribution<int> bank_pick(-1, 15);

            struct QuerySpec {
                int64_t from_ms;
                int64_t to_ms;
                std::optional<uint16_t> bank;
            };
            std::vector<QuerySpec> specs;
            specs.reserve(num_queries);
            for (size_t i = 0; i < num_queries; ++i) {
                int64_t a = ts_dist(rng);
                int64_t b = ts_dist(rng);
                if (a > b) {
                    std::swap(a, b);
                }
                int bp = bank_pick(rng);
                std::optional<uint16_t> bank = (bp < 0) ? std::nullopt : std::optional<uint16_t>(static_cast<uint16_t>(bp));
                specs.push_back({a, b, bank});
            }

            // Warm-up 1 indexed query
            idx.query(input_path, specs[0].from_ms, specs[0].to_ms, specs[0].bank);

            std::vector<double> idx_times;
            idx_times.reserve(num_queries);
            for (const auto& q : specs) {
                auto r = idx.query(input_path, q.from_ms, q.to_ms, q.bank);
                idx_times.push_back(r.elapsed_ms);
            }
            std::sort(idx_times.begin(), idx_times.end());

            // Full brute-force scans on the exact same dataset and subset of queries
            size_t runs = std::min(scan_runs, num_queries);
            std::vector<double> scan_times;
            scan_times.reserve(runs);
            for (size_t i = 0; i < runs; ++i) {
                auto bf = memtrace::query_brute_force(
                    input_path, specs[i].from_ms, specs[i].to_ms, specs[i].bank);
                auto ix = idx.query(
                    input_path, specs[i].from_ms, specs[i].to_ms, specs[i].bank);
                if (bf.count != ix.count || bf.correctable_ecc != ix.correctable_ecc ||
                    bf.uncorrectable_ecc != ix.uncorrectable_ecc) {
                    throw std::runtime_error("Mismatch between brute-force and indexed query!");
                }
                scan_times.push_back(bf.elapsed_ms);
            }
            std::sort(scan_times.begin(), scan_times.end());

            std::cout << "buckets=" << idx.bucket_count()
                      << " bank_entries=" << idx.bank_entry_count()
                      << " index_bytes=" << std::filesystem::file_size(index_path) << "\n";
            std::cout << "indexed_queries=" << num_queries
                      << " median_ms=" << percentile_sorted(idx_times, 50.0)
                      << " p95_ms=" << percentile_sorted(idx_times, 95.0) << "\n";
            std::cout << "brute_force_scans=" << runs
                      << " median_ms=" << percentile_sorted(scan_times, 50.0)
                      << " p95_ms=" << percentile_sorted(scan_times, 95.0) << "\n";
        } else {
            std::cerr << "Unknown mode: " << mode << "\n";
            return 2;
        }
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 1;
    }
    return 0;
}
