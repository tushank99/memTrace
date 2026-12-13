#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#include "memtrace/chunk_reader.hpp"
#include "memtrace/line_parser.hpp"

namespace {

void print_usage(const char* prog) {
    std::cerr << "Usage: " << prog
              << " --input <path.tsv> [--output <clean.csv>] [--summary <summary.json>]"
              << " [--index <path.idx>] [--threads N]\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    std::string input_path;
    std::string output_csv_path;
    std::string summary_json_path;
    std::string output_index_path;
    size_t threads = std::max<size_t>(1, std::thread::hardware_concurrency());

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--input" && i + 1 < argc) {
            input_path = argv[++i];
        } else if (arg == "--output" && i + 1 < argc) {
            output_csv_path = argv[++i];
        } else if (arg == "--summary" && i + 1 < argc) {
            summary_json_path = argv[++i];
        } else if (arg == "--index" && i + 1 < argc) {
            output_index_path = argv[++i];
        } else if (arg == "--threads" && i + 1 < argc) {
            long parsed = std::strtol(argv[++i], nullptr, 10);
            if (parsed <= 0) {
                std::cerr << "Error: --threads must be >= 1\n";
                return 2;
            }
            threads = static_cast<size_t>(parsed);
        } else if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << "\n";
            print_usage(argv[0]);
            return 2;
        }
    }

    if (input_path.empty()) {
        print_usage(argv[0]);
        return 2;
    }

    try {
        memtrace::ParseSummary summary = memtrace::parse_file_multithreaded(
            input_path, output_csv_path, threads, output_index_path);
        std::string json = memtrace::summary_to_json(summary);

        if (!summary_json_path.empty()) {
            std::error_code ec;
            std::filesystem::path sp(summary_json_path);
            if (sp.has_parent_path()) {
                std::filesystem::create_directories(sp.parent_path(), ec);
            }
            std::ofstream sum_out(summary_json_path, std::ios::binary | std::ios::trunc);
            if (!sum_out) {
                std::cerr << "Error: cannot write summary JSON to " << summary_json_path << "\n";
                return 1;
            }
            sum_out.write(json.data(), static_cast<std::streamsize>(json.size()));
        } else {
            std::cout << json;
        }
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 1;
    }

    return 0;
}
