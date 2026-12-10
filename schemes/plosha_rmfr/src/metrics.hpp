#ifndef PLOSHA_METRICS_HPP
#define PLOSHA_METRICS_HPP

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace plosha {

// One epoch's measurements, keyed by metric name. Only metrics an experiment
// actually measures are present; a results file that asks for a metric no
// epoch recorded is an error (see MetricsCollector::writeResultsFile), so a
// column can never silently come out as zero.
struct EpochMetrics {
    std::map<std::string, double> values;

    void set(const std::string& name, double v) { values[name] = v; }
    void add(const std::string& name, double v) { values[name] += v; }
    bool has(const std::string& name) const { return values.count(name) != 0; }
    double get(const std::string& name) const;  // throws if absent
};

// Summary of one metric at one sweep point.
struct MetricSummary {
    double mean = 0.0;
    double std = 0.0;  // Bessel-corrected across independent run means
    int runs = 0;
};

struct SweepPointResult {
    // Label columns written before the metrics (e.g. variant, scenario, x).
    std::vector<std::pair<std::string, std::string>> labels;
    std::map<std::string, MetricSummary> metrics;
};

class MetricsCollector {
public:
    void recordEpoch(const EpochMetrics& m);

    // Close one independent run: average its epochs into one run mean.
    void commitRun();

    // Mean and Bessel-corrected std across committed run means, for every
    // metric measured in all runs. Throws if no run was committed.
    SweepPointResult summarize(
        std::vector<std::pair<std::string, std::string>> labels) const;

    void reset();

    // Per-run means of the committed runs, in commit order.
    const std::vector<EpochMetrics>& runMeans() const { return run_means_; }
    const std::vector<std::vector<EpochMetrics>>& runs() const { return all_runs_; }

    // Every recorded epoch of every committed run, one row each.
    void writeEpochRecordsFile(const std::string& filepath) const;

    // results.csv with the given label columns followed by mean,std pairs for
    // each requested metric. Throws if any row lacks a requested metric.
    static void writeResultsFile(const std::string& filepath,
                                 const std::vector<std::string>& metric_names,
                                 const std::vector<SweepPointResult>& rows);

    // run_metadata.txt of key: value lines, in the order given.
    static void writeRunMetadata(
        const std::string& dir,
        const std::vector<std::pair<std::string, std::string>>& entries);

private:
    std::vector<EpochMetrics> epoch_records_;          // current run
    std::vector<std::vector<EpochMetrics>> all_runs_;  // committed runs
    std::vector<EpochMetrics> run_means_;
};

} // namespace plosha

#endif // PLOSHA_METRICS_HPP
