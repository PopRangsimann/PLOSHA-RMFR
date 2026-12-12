// PLOSHA-RMFR prototype: runs the paper's Experiments 1-6.

#include "config.hpp"
#include "crypto.hpp"
#include "engine.hpp"
#include "experiments.hpp"

#include <exception>
#include <iostream>
#include <thread>
#include <algorithm>
#include <string>

using namespace plosha;

namespace {
void usage(const char* prog) {
    std::cout << "Usage: " << prog << " --experiment <1-6|all> [options]\n"
              << "  --experiment <N|all>  paper experiment (1-6) or all\n"
              << "  --variant <NAME>      run only sweep points of this variant\n"
              << "  --runs <N>            independent runs per point (default " << NUM_RUNS << ")\n"
              << "  --epochs <N>          epochs per run (default " << NUM_EPOCHS << ")\n"
              << "  --threads <N>         worker threads (default: all cores)\n"
              << "  --smoke               reduced sweeps for tests\n"
              << "  --dataset <PATH>      plosha_dataset.csv\n"
              << "  --output <DIR>        output directory (default ..)\n"
              << "  --calibration <FILE>  fixed calibration (cost model and Phase III betas)\n"
              << "  --calibrate <FILE>    measure the calibration on this machine, write it, exit\n";
}
int positive(const std::string& flag, const std::string& v) {
    const int x = std::stoi(v);
    if (x < 1) throw std::invalid_argument(flag + " must be >= 1");
    return x;
}
}  // namespace

int main(int argc, char* argv[]) {
    CliOptions o;
    bool all = false;
    std::string calibrate_out;
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            auto val = [&]() -> std::string {
                if (i + 1 >= argc) throw std::invalid_argument(a + " needs a value");
                return argv[++i];
            };
            if (a == "--help" || a == "-h") {
                usage(argv[0]);
                return 0;
            } else if (a == "--experiment") {
                const std::string v = val();
                if (v == "all") all = true;
                else o.experiment = std::stoi(v);
            } else if (a == "--variant") o.variant = val();
            else if (a == "--runs") o.runs = positive(a, val());
            else if (a == "--epochs") o.epochs = positive(a, val());
            else if (a == "--threads") o.threads = positive(a, val());
            else if (a == "--smoke") o.smoke = true;
            else if (a == "--dataset") o.dataset_path = val();
            else if (a == "--output") o.output_dir = val();
            else if (a == "--calibration") o.calibration_path = val();
            else if (a == "--calibrate") calibrate_out = val();
            else throw std::invalid_argument("unknown argument " + a);
        }
        if (calibrate_out.empty() && !all && (o.experiment < 1 || o.experiment > 6))
            throw std::invalid_argument("--experiment must be 1-6 or all");

        std::cout << "[PLOSHA] generating " << PAILLIER_KEY_BITS << "-bit Paillier key and BPV pool ("
                  << BPV_POOL_SIZE << ", k=" << BPV_SUBSET_K << ")\n";
        PaillierKeyPair kp(PAILLIER_KEY_BITS, BPV_POOL_SIZE, BPV_SUBSET_K);
        // Calibrate at the concurrency the experiments use (--threads).
        const int load_threads = o.threads > 0 ? o.threads : std::max(1u, std::thread::hardware_concurrency());
        if (!calibrate_out.empty()) {
            std::cout << "[PLOSHA] calibrating with " << load_threads << " concurrent thread(s)\n";
            const Calibration cal = calibrate(kp, load_threads);
            writeCalibration(cal, calibrate_out);
            std::cout << "[PLOSHA] calibration written to " << calibrate_out << "\n";
            return 0;
        }
        Dataset ds(o.dataset_path);
        Calibration cal = o.calibration_path.empty() ? calibrate(kp, load_threads) : readCalibration(o.calibration_path);
        if (o.calibration_path.empty())
            std::cout << "[PLOSHA] no --calibration given: measured one at startup\n";
        if (cal.load_threads != load_threads)
            std::cerr << "[PLOSHA] warning: calibration was taken with " << cal.load_threads
                      << " concurrent thread(s), this run uses --threads " << load_threads
                      << "; fine if other processes make up the difference, otherwise the cost-model check may fail\n";
        const PartitionCosts& costs = cal.costs;
        std::cout << "[PLOSHA] calibration beta_p=" << costs.beta_p << " beta_c=" << costs.beta_c
                  << " beta_s=" << costs.beta_s << " beta_rec=" << costs.beta_rec << " ms\n";
        SharedContext ctx{kp, ds, cal};
        if (all) {
            for (int e = 1; e <= 6; ++e) runExperiment(e, o, ctx);
        } else {
            runExperiment(o.experiment, o, ctx);
        }
    } catch (const std::exception& ex) {
        std::cerr << "[PLOSHA] ERROR: " << ex.what() << "\n";
        return 1;
    }
    return 0;
}
