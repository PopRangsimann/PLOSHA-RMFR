#ifndef PLOSHA_EXPERIMENTS_HPP
#define PLOSHA_EXPERIMENTS_HPP

// Paper Experiments 1-6 (References/PLOSHA-RMFR.tex, Section "Experimental
// Setup" onward). Each experiment writes <output>/expN_*/results*.csv,
// epoch_records.csv, audit.csv and run_metadata.txt.

#include "config.hpp"
#include "engine.hpp"

#include <string>
#include <utility>
#include <vector>

namespace plosha {

// One sweep point: label columns plus the configuration it runs.
struct SweepPoint {
    std::vector<std::pair<std::string, std::string>> labels;
    RunConfig cfg;
    std::string variant() const;
};

// Configured sweep of an experiment (exposed for the configuration tests).
std::vector<SweepPoint> experimentPoints(int experiment, const CliOptions& opt);
// Result files of an experiment: file name -> (label filter, metric columns).
struct ResultSpec {
    std::string file;
    std::string scenario;               // rows whose "scenario" label matches ("" = all)
    std::vector<std::string> metrics;
};
std::vector<ResultSpec> experimentResults(int experiment);
std::string experimentDir(int experiment);

// Runs experiment 1-6. Throws on any failed hard check.
void runExperiment(int experiment, const CliOptions& opt, const SharedContext& ctx);

// Exp4 empirical optimality gap G_opt of one instance (tex 4229-4260):
// policy = the adaptive / risk-only record (m*, Risk_i(t)); fixed = the same
// instance under every fixed m in [1, m_max]. Throws if G_opt < 0.
double empiricalGap(const InstanceRecord& policy, const std::vector<InstanceRecord>& fixed, int* oracle_m);

// Seed of independent run r; identical across variants (matched traces).
uint64_t runSeed(int r);

} // namespace plosha

#endif // PLOSHA_EXPERIMENTS_HPP
