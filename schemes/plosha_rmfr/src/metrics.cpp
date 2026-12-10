#include "metrics.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <stdexcept>

namespace plosha {

double EpochMetrics::get(const std::string& name) const {
    auto it = values.find(name);
    if (it == values.end())
        throw std::runtime_error("metric not recorded: " + name);
    return it->second;
}

void MetricsCollector::recordEpoch(const EpochMetrics& m) {
    epoch_records_.push_back(m);
}

void MetricsCollector::commitRun() {
    if (epoch_records_.empty())
        throw std::runtime_error("commitRun() called with no recorded epochs");
    // A metric must be present in every epoch of a run, or the run mean would
    // silently average over a different number of epochs per metric.
    const auto& keys = epoch_records_.front().values;
    for (const auto& e : epoch_records_) {
        if (e.values.size() != keys.size())
            throw std::runtime_error("epochs of one run record different metric sets");
        for (const auto& kv : keys)
            if (!e.has(kv.first))
                throw std::runtime_error("metric missing in some epochs: " + kv.first);
    }
    EpochMetrics mean;
    const double n = static_cast<double>(epoch_records_.size());
    for (const auto& e : epoch_records_)
        for (const auto& kv : e.values) mean.add(kv.first, kv.second / n);
    run_means_.push_back(mean);
    all_runs_.push_back(std::move(epoch_records_));
    epoch_records_.clear();
}

SweepPointResult MetricsCollector::summarize(
    std::vector<std::pair<std::string, std::string>> labels) const {
    if (run_means_.empty())
        throw std::runtime_error("summarize() called with no committed runs");
    SweepPointResult r;
    r.labels = std::move(labels);
    const double n = static_cast<double>(run_means_.size());
    for (const auto& kv : run_means_.front().values) {
        const std::string& name = kv.first;
        double sum = 0.0;
        for (const auto& m : run_means_) sum += m.get(name);
        const double mean = sum / n;
        double var = 0.0;
        for (const auto& m : run_means_) {
            const double d = m.get(name) - mean;
            var += d * d;
        }
        MetricSummary s;
        s.mean = mean;
        s.std = (n > 1.0) ? std::sqrt(var / (n - 1.0)) : 0.0;
        s.runs = static_cast<int>(n);
        r.metrics[name] = s;
    }
    return r;
}

void MetricsCollector::reset() {
    epoch_records_.clear();
    all_runs_.clear();
    run_means_.clear();
}

namespace {
void ensureParentDir(const std::string& filepath) {
    std::filesystem::path p(filepath);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path());
}

std::ofstream openOrThrow(const std::string& filepath) {
    ensureParentDir(filepath);
    std::ofstream f(filepath);
    if (!f.is_open()) throw std::runtime_error("cannot open " + filepath);
    return f;
}
} // namespace

void MetricsCollector::writeEpochRecordsFile(const std::string& filepath) const {
    if (all_runs_.empty())
        throw std::runtime_error("writeEpochRecordsFile() with no committed runs");
    std::set<std::string> names;
    for (const auto& kv : all_runs_.front().front().values) names.insert(kv.first);
    auto f = openOrThrow(filepath);
    f << "run,epoch";
    for (const auto& n : names) f << "," << n;
    f << "\n" << std::setprecision(10);
    for (size_t r = 0; r < all_runs_.size(); ++r)
        for (size_t e = 0; e < all_runs_[r].size(); ++e) {
            f << r << "," << e;
            for (const auto& n : names) f << "," << all_runs_[r][e].get(n);
            f << "\n";
        }
}

void MetricsCollector::writeResultsFile(const std::string& filepath,
                                        const std::vector<std::string>& metric_names,
                                        const std::vector<SweepPointResult>& rows) {
    if (rows.empty()) throw std::runtime_error("writeResultsFile() with no rows: " + filepath);
    for (const auto& row : rows)
        for (const auto& m : metric_names)
            if (!row.metrics.count(m))
                throw std::runtime_error("results column '" + m +
                                         "' was never measured (" + filepath + ")");
    auto f = openOrThrow(filepath);
    bool first = true;
    for (const auto& l : rows.front().labels) {
        f << (first ? "" : ",") << l.first;
        first = false;
    }
    for (const auto& m : metric_names) f << "," << m << ",std_" << m;
    f << ",runs\n" << std::setprecision(10);
    for (const auto& row : rows) {
        first = true;
        for (const auto& l : row.labels) {
            f << (first ? "" : ",") << l.second;
            first = false;
        }
        int runs = 0;
        for (const auto& m : metric_names) {
            const auto& s = row.metrics.at(m);
            f << "," << s.mean << "," << s.std;
            runs = s.runs;
        }
        f << "," << runs << "\n";
    }
    std::cout << "[Metrics] Wrote " << rows.size() << " rows to " << filepath << "\n";
}

void MetricsCollector::writeRunMetadata(
    const std::string& dir,
    const std::vector<std::pair<std::string, std::string>>& entries) {
    auto f = openOrThrow(dir + "/run_metadata.txt");
    for (const auto& e : entries) f << e.first << ": " << e.second << "\n";
}

} // namespace plosha
