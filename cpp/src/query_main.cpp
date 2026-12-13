#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <string>

#include "memtrace/line_parser.hpp"
#include "memtrace/time_index.hpp"

namespace {

void print_usage(const char* prog) {
    std::cerr << "Usage: " << prog
              << " --input <path.tsv> [--index <path.idx>] --from <ISO-8601-UTC> --to <ISO-8601-UTC>"
              << " [--bank B] [--brute-force]\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    std::string input_path;
    std::string index_path;
    std::string from_str;
    std::string to_str;
    std::optional<uint16_t> bank_filter;
    bool brute_force = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--input" && i + 1 < argc) {
            input_path = argv[++i];
        } else if (arg == "--index" && i + 1 < argc) {
            index_path = argv[++i];
        } else if (arg == "--from" && i + 1 < argc) {
            from_str = argv[++i];
        } else if (arg == "--to" && i + 1 < argc) {
            to_str = argv[++i];
        } else if (arg == "--bank" && i + 1 < argc) {
            char* end_ptr = nullptr;
            long val = std::strtol(argv[++i], &end_ptr, 10);
            if (*argv[i] == '\0' || *end_ptr != '\0' || val < 0 ||
                val > std::numeric_limits<uint16_t>::max()) {
                std::cerr << "Error: --bank must be an integer in [0, 65535]\n";
                return 2;
            }
            bank_filter = static_cast<uint16_t>(val);
        } else if (arg == "--brute-force") {
            brute_force = true;
        } else if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << "\n";
            print_usage(argv[0]);
            return 2;
        }
    }

    if (input_path.empty() || from_str.empty() || to_str.empty() ||
        (!brute_force && index_path.empty())) {
        print_usage(argv[0]);
        return 2;
    }

    int64_t from_ms = 0;
    int64_t to_ms = 0;
    if (!memtrace::parse_query_timestamp_utc_ms(from_str, from_ms) ||
        !memtrace::parse_query_timestamp_utc_ms(to_str, to_ms)) {
        std::cerr << "Error: --from and --to must be ISO-8601 UTC (YYYY-MM-DDTHH:MM:SS[.mmm]Z)\n";
        return 2;
    }
    if (from_ms > to_ms) {
        std::cerr << "Error: --from must be <= --to\n";
        return 2;
    }

    try {
        memtrace::QueryResult res = brute_force
            ? memtrace::query_brute_force(input_path, from_ms, to_ms, bank_filter)
            : memtrace::TimeIndex::load_from_file(index_path)
                  .query(input_path, from_ms, to_ms, bank_filter);
        std::cout << memtrace::query_result_to_json(res);
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 1;
    }
    return 0;
}
