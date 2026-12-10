#include "provenance.hpp"

#include <ctime>
#include <sstream>
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/utsname.h>
#include <unistd.h>
#endif

// Injected by the Makefile from `git rev-parse`; "unknown" outside a checkout.
#ifndef GIT_COMMIT
#define GIT_COMMIT "unknown"
#endif

namespace plosha {

std::string detectExecutionMode() {
  // Gramine mounts /dev/attestation inside an SGX enclave.
  struct stat st;
  if (stat("/dev/attestation", &st) == 0) return "gramine-sgx";
  return "native";
}

std::vector<std::pair<std::string, std::string>>
baseProvenance(const std::string& experiment, const ExperimentConfig& config) {
  std::vector<std::pair<std::string, std::string>> kv;
  kv.emplace_back("experiment", experiment);

  char ts[32] = "unknown";
  std::time_t now = std::time(nullptr);
  if (std::tm* utc = std::gmtime(&now))
    std::strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", utc);
  kv.emplace_back("timestamp_utc", ts);
  kv.emplace_back("git_commit", GIT_COMMIT);

  char host[256] = "unknown";
#ifndef _WIN32
  gethostname(host, sizeof(host));
  struct utsname un;
  if (uname(&un) == 0)
    kv.emplace_back("platform", std::string(un.sysname) + " " + un.release +
                                    " " + un.machine);
#else
  kv.emplace_back("platform", "Windows");
#endif
  kv.emplace_back("hostname", host);
  kv.emplace_back("execution_mode", detectExecutionMode());

  std::ostringstream fr;
  fr << config.failure_rate;
  kv.emplace_back("epochs", std::to_string(config.num_epochs));
  kv.emplace_back("failure_rate", fr.str() + (config.failure_rate_set
                                                  ? " (--failure-rate)"
                                                  : " (default)"));
  kv.emplace_back("dataset", config.dataset_path);
  kv.emplace_back("paillier_key_bits", std::to_string(PAILLIER_KEY_BITS));
  return kv;
}

} // namespace plosha
