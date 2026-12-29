// coop/dev/race_barrier.h -- reusable GO-timestamp barrier, frame-time percentile stats,
// and structured JSON verdict helper for B15.3/B15.4 benchmarks and race drills (RAW-731).

#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace coop::dev::race_barrier {

struct FrameStatsSummary {
    double p50Ms = 0.0;
    double p95Ms = 0.0;
    double p99Ms = 0.0;
    double meanMs = 0.0;
    double fps = 0.0;
    size_t samples = 0;
};

inline double PercentileSorted(const std::vector<double>& sorted, double p) {
    if (sorted.empty()) return 0.0;
    const double idx = p * static_cast<double>(sorted.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(idx));
    const size_t hi = static_cast<size_t>(std::ceil(idx));
    if (lo == hi) return sorted[lo];
    const double frac = idx - static_cast<double>(lo);
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

inline FrameStatsSummary ComputeFramePercentiles(std::vector<double> samplesMs) {
    FrameStatsSummary out;
    if (samplesMs.empty()) return out;
    std::sort(samplesMs.begin(), samplesMs.end());
    double sum = 0.0;
    for (double v : samplesMs) sum += v;
    out.samples = samplesMs.size();
    out.meanMs = sum / static_cast<double>(samplesMs.size());
    out.p50Ms = PercentileSorted(samplesMs, 0.50);
    out.p95Ms = PercentileSorted(samplesMs, 0.95);
    out.p99Ms = PercentileSorted(samplesMs, 0.99);
    out.fps = out.meanMs > 0.0 ? (1000.0 / out.meanMs) : 0.0;
    return out;
}

inline int64_t NowEpochMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

inline bool WriteBarrierGo(const std::string& path, int64_t goEpochMs) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs << goEpochMs << "\n";
    ofs.flush();
    return ofs.good();
}

inline bool ReadBarrierGo(const std::string& path, int64_t& outGoEpochMs) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;
    int64_t val = 0;
    if (!(ifs >> val) || val <= 0) return false;
    outGoEpochMs = val;
    return true;
}

inline std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(c); }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    return out;
}

inline std::string FormatVerdictJson(
    const std::string& caseName, bool pass, const std::string& reason,
    const std::vector<std::pair<std::string, std::string>>& rawMetrics) {
    std::ostringstream oss;
    oss << "{\"case\":\"" << JsonEscape(caseName) << "\""
        << ",\"pass\":" << (pass ? "true" : "false")
        << ",\"reason\":\"" << JsonEscape(reason) << "\"";
    for (const auto& kv : rawMetrics) {
        oss << ",\"" << JsonEscape(kv.first) << "\":" << kv.second;
    }
    oss << "}";
    return oss.str();
}

// Pure race conservation invariant: total outcomes must equal exactly expectedCount (e.g. 1).
inline bool CheckConservation(int hostCount, int clientCount, int expectedCount) {
    return (hostCount + clientCount) == expectedCount;
}

}  // namespace coop::dev::race_barrier
