#include "provenance.hpp"
#include "crypto.hpp"
#include "sev_snp_attest.hpp"

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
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

namespace {

void writeBinary(const std::string& path, const std::vector<uint8_t>& bytes) {
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f.is_open()) throw std::runtime_error("cannot open " + path);
  f.write(reinterpret_cast<const char*>(bytes.data()),
          static_cast<std::streamsize>(bytes.size()));
  if (!f) throw std::runtime_error("cannot write " + path);
}

std::vector<uint8_t> readBinary(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f.is_open()) throw std::runtime_error("cannot open " + path);
  std::vector<uint8_t> out((std::istreambuf_iterator<char>(f)),
                           std::istreambuf_iterator<char>());
  if (f.bad()) throw std::runtime_error("cannot read " + path);
  return out;
}

} // namespace

std::string detectExecutionMode(const std::string& evidence_dir,
                                Provenance* evidence) {
  // Gramine mounts /dev/attestation inside an SGX enclave.
  struct stat st;
  if (stat("/dev/attestation", &st) == 0) return "gramine-sgx";

  if (!snpDevicePresent()) return "native";

  // The device alone proves nothing: only a report the firmware actually
  // signed for this process makes the run an SEV-SNP run.
  // The same process-level key experiments.cpp records as attestation_key_der,
  // so report_data = SHA-512(attestation_key_der).
  const std::vector<uint8_t> pubkey = attestationKeyDER();
  SnpAttestation a;
  try {
    a = requestSnpReport(pubkey, /*vmpl=*/0);
  } catch (const std::exception& e) {
    std::cerr << "[Provenance] " << e.what()
              << " -> execution_mode=sev-snp-unverified\n";
    if (evidence) evidence->emplace_back("attestation_error", e.what());
    return "sev-snp-unverified";
  }

  if (!evidence_dir.empty()) {
    std::filesystem::create_directories(evidence_dir);
    writeBinary(evidence_dir + "/snp_report.bin", a.raw_report);
    writeBinary(evidence_dir + "/snp_pubkey.der", pubkey);
  }
  if (evidence) {
    std::ostringstream pol;
    pol << "0x" << std::hex << a.policy;
    evidence->emplace_back("snp_measurement", toHex(a.measurement.data(), a.measurement.size()));
    evidence->emplace_back("snp_policy", pol.str());
    evidence->emplace_back("snp_vmpl", std::to_string(a.vmpl));
    evidence->emplace_back("snp_report_data", toHex(a.report_data.data(), a.report_data.size()));
    std::ostringstream lat;
    lat << a.latency_us;
    evidence->emplace_back("attestation_latency_us", lat.str());
  }
  return "sev-snp";
}

Provenance baseProvenance(const std::string& experiment,
                          const CliOptions& options,
                          const std::string& exp_dir) {
  Provenance kv;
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

  Provenance tee;
  kv.emplace_back("execution_mode", detectExecutionMode(exp_dir, &tee));
  kv.insert(kv.end(), tee.begin(), tee.end());

  kv.emplace_back("runs", std::to_string(options.runs));
  kv.emplace_back("epochs", std::to_string(options.epochs));
  kv.emplace_back("smoke", options.smoke ? "true" : "false");
  kv.emplace_back("variant_filter", options.variant.empty() ? "none" : options.variant);
  kv.emplace_back("dataset", options.dataset_path);
  kv.emplace_back("paillier_key_bits", std::to_string(PAILLIER_KEY_BITS));
  return kv;
}

void writeResultsManifest(const std::string& dir) {
  namespace fs = std::filesystem;
  std::vector<std::string> files;
  for (const auto& e : fs::recursive_directory_iterator(dir)) {
    if (!e.is_regular_file()) continue;
    const std::string rel = fs::relative(e.path(), dir).generic_string();
    if (rel == kResultsManifest || rel == kResultsManifestSig) continue;
    files.push_back(rel);
  }
  std::sort(files.begin(), files.end());
  if (files.empty()) throw std::runtime_error("results manifest: no files in " + dir);

  std::string manifest;
  for (const auto& rel : files) {
    const auto h = sha256(readBinary(dir + "/" + rel));
    manifest += toHex(h.data(), h.size()) + "  " + rel + "\n";
  }
  const std::vector<uint8_t> bytes(manifest.begin(), manifest.end());
  writeBinary(dir + "/" + kResultsManifest, bytes);
  writeBinary(dir + "/" + kResultsManifestSig, attestationKey().sign(bytes));
}

} // namespace plosha
