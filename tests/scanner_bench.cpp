#include "FsTestUtils.h"

#include "folder_scanner/Scanner.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

struct BenchConfig {
    std::wstring root;
    int runs = 5;
    std::vector<uint32_t> thread_counts = {1, 2, 4, 8};
    bool with_progress = false;
    bool file_events = false;
    bool sort_results = false;
    bool synthetic = false;
    int synthetic_dirs = 80;
    int synthetic_files_per_dir = 100;
};

void printUsage() {
    std::cout << "Usage: FolderScannerBench [root] [options]\n"
              << "  --runs N                 measured runs per thread count (default 5)\n"
              << "  --threads 1,2,4,8        thread counts, 0 means auto (default 1,2,4,8)\n"
              << "  --with-progress          enable progress callback at 16 ms interval\n"
              << "  --file-events            enable per-file callback (minimal atomic sink)\n"
              << "  --sort                   enable FS_FLAG_SORT_RESULTS\n"
              << "  --synthetic D F          generate D directories x F files when root omitted\n"
              << "                           (default 80 x 100; always generated in a temp directory)\n"
              << "  --help                   show this help\n";
}

bool parseThreads(const std::string& text, std::vector<uint32_t>& out) {
    out.clear();
    std::stringstream stream(text);
    std::string token;
    while (std::getline(stream, token, ',')) {
        if (token.empty()) {
            continue;
        }
        try {
            const unsigned long value = std::stoul(token);
            if (value > 64) {
                return false;
            }
            out.push_back(static_cast<uint32_t>(value));
        } catch (...) {
            return false;
        }
    }
    return !out.empty();
}

bool parseArguments(int argc, char** argv, BenchConfig& config) {
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            printUsage();
            std::exit(0);
        } else if (argument == "--runs" && i + 1 < argc) {
            config.runs = std::max(1, std::atoi(argv[++i]));
        } else if (argument == "--threads" && i + 1 < argc) {
            if (!parseThreads(argv[++i], config.thread_counts)) {
                return false;
            }
        } else if (argument == "--with-progress") {
            config.with_progress = true;
        } else if (argument == "--file-events") {
            config.file_events = true;
        } else if (argument == "--sort") {
            config.sort_results = true;
        } else if (argument == "--synthetic" && i + 2 < argc) {
            config.synthetic_dirs = std::max(1, std::atoi(argv[++i]));
            config.synthetic_files_per_dir = std::max(1, std::atoi(argv[++i]));
            config.synthetic = true;
        } else if (!argument.empty() && argument[0] != '-') {
            const int length = MultiByteToWideChar(CP_UTF8, 0, argument.c_str(), -1, nullptr, 0);
            if (length > 0) {
                std::wstring wide(static_cast<size_t>(length - 1), L'\0');
                MultiByteToWideChar(CP_UTF8, 0, argument.c_str(), -1, wide.data(), length);
                config.root = wide;
            }
        } else {
            return false;
        }
    }
    return true;
}

struct RunResult {
    bool ok = false;
    double wall_ms = 0.0;
    uint64_t files = 0;
    uint64_t bytes = 0;
    uint64_t reported_ms = 0;
    uint64_t file_events = 0;
    uint64_t peak_working_set = 0;
    uint64_t peak_private_bytes = 0;
};

uint64_t peakWorkingSetBytes() {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                             sizeof(counters)) == 0) {
        return 0;
    }
    return static_cast<uint64_t>(counters.PeakWorkingSetSize);
}

uint64_t peakPrivateBytes() {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                             sizeof(counters)) == 0) {
        return 0;
    }
    return static_cast<uint64_t>(counters.PrivateUsage);
}

RunResult runOnce(const std::wstring& root,
                  uint32_t threads,
                  bool with_progress,
                  bool with_file_events,
                  bool sort_results) {
    RunResult result;
    folder_scanner::Scanner scanner(
        root, folder_scanner::Options{threads, with_progress ? 16u : 0u, sort_results});
    std::atomic<uint64_t> progress_events{0};
    std::atomic<uint64_t> file_events{0};
    if (with_progress) {
        scanner.setProgressHandler([&](const folder_scanner::Progress&) {
            progress_events.fetch_add(1, std::memory_order_relaxed);
        });
    }
    if (with_file_events) {
        scanner.setFileHandler([&](const folder_scanner::FileEvent&) {
            file_events.fetch_add(1, std::memory_order_relaxed);
        });
    }

    const auto begin = std::chrono::steady_clock::now();
    if (scanner.start() != FS_OK) {
        return result;
    }
    if (scanner.wait(FS_WAIT_INFINITE) != FS_OK) {
        return result;
    }
    const auto end = std::chrono::steady_clock::now();

    const folder_scanner::Summary summary = scanner.summary();
    result.ok = summary.status == folder_scanner::Status::Completed;
    result.wall_ms = std::chrono::duration<double, std::milli>(end - begin).count();
    result.files = summary.filesScanned;
    result.bytes = summary.totalBytes;
    result.reported_ms = summary.elapsedMs;
    result.file_events = with_file_events ? file_events.load() : 0;
    if (with_file_events && result.file_events != result.files) {
        result.ok = false;
    }
    result.peak_working_set = peakWorkingSetBytes();
    result.peak_private_bytes = peakPrivateBytes();
    return result;
}

double median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    const size_t middle = values.size() / 2;
    if (values.size() % 2 == 0) {
        return (values[middle - 1] + values[middle]) / 2.0;
    }
    return values[middle];
}

}  // namespace

int main(int argc, char** argv) {
    BenchConfig config;
    if (!parseArguments(argc, argv, config)) {
        printUsage();
        return 2;
    }

    std::unique_ptr<testfs::TempDirectory> generated;
    if (config.root.empty() || config.synthetic) {
        generated = std::make_unique<testfs::TempDirectory>(L"bench");
        config.root = generated->path();
        const auto begin = std::chrono::steady_clock::now();
        for (int d = 0; d < config.synthetic_dirs; ++d) {
            const std::wstring directory =
                config.root + L"\\group_" + std::to_wstring(d);
            for (int f = 0; f < config.synthetic_files_per_dir; ++f) {
                testfs::writeFile(directory + L"\\entry_" + std::to_wstring(f) + L".dat", 8, 0x41);
            }
        }
        const double seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - begin).count();
        std::cout << "generated_root=" << testfs::toUtf8(config.root)
                  << " files=" << (config.synthetic_dirs * config.synthetic_files_per_dir)
                  << " generation_seconds=" << std::fixed << std::setprecision(2) << seconds << "\n";
    } else if (!testfs::directoryExists(config.root)) {
        std::cerr << "Root directory does not exist.\n";
        return 2;
    }

    std::cout << "hardware_threads=" << std::thread::hardware_concurrency()
              << " progress=" << (config.with_progress ? "on(16ms)" : "off")
              << " file_events=" << (config.file_events ? "on" : "off")
              << " sort=" << (config.sort_results ? "on" : "off")
              << " runs=" << config.runs << "\n";
    std::cout << "threads,median_ms,min_ms,files,bytes,files_per_sec,reported_ms,"
                 "peak_ws_mb,private_mb\n";

    double baseline_ms = 0.0;
    for (const uint32_t threads : config.thread_counts) {
        const RunResult warmup =
            runOnce(config.root, threads, config.with_progress, config.file_events, config.sort_results);
        if (!warmup.ok) {
            std::cerr << "Warm-up scan failed for threads=" << threads << "\n";
            return 1;
        }

        std::vector<double> durations;
        durations.reserve(static_cast<size_t>(config.runs));
        uint64_t files = warmup.files;
        uint64_t bytes = warmup.bytes;
        uint64_t reported_ms = warmup.reported_ms;
        uint64_t peak_working_set = warmup.peak_working_set;
        uint64_t peak_private = warmup.peak_private_bytes;
        for (int run = 0; run < config.runs; ++run) {
            const RunResult result =
                runOnce(config.root, threads, config.with_progress, config.file_events, config.sort_results);
            if (!result.ok || result.files != files || result.bytes != bytes) {
                std::cerr << "Inconsistent scan result for threads=" << threads << "\n";
                return 1;
            }
            durations.push_back(result.wall_ms);
            reported_ms = result.reported_ms;
            peak_working_set = std::max(peak_working_set, result.peak_working_set);
            peak_private = std::max(peak_private, result.peak_private_bytes);
        }

        const double median_ms = median(durations);
        const double min_ms = *std::min_element(durations.begin(), durations.end());
        if (threads == 1) {
            baseline_ms = median_ms;
        }
        const double files_per_sec =
            median_ms > 0.0 ? static_cast<double>(files) * 1000.0 / median_ms : 0.0;

        std::cout << threads << ","
                  << std::fixed << std::setprecision(3) << median_ms << ","
                  << min_ms << ","
                  << files << ","
                  << bytes << ","
                  << std::setprecision(1) << files_per_sec << ","
                  << reported_ms << ","
                  << std::fixed << std::setprecision(2)
                  << static_cast<double>(peak_working_set) / (1024.0 * 1024.0) << ","
                  << static_cast<double>(peak_private) / (1024.0 * 1024.0);
        if (threads != 1 && baseline_ms > 0.0) {
            std::cout << ",speedup=" << std::setprecision(2) << (baseline_ms / median_ms);
        }
        std::cout << "\n";
    }
    return 0;
}