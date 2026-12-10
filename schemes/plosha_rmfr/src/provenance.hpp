#ifndef PLOSHA_PROVENANCE_HPP
#define PLOSHA_PROVENANCE_HPP

#include "config.hpp"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace plosha {

using Provenance = std::vector<std::pair<std::string, std::string>>;

// Execution environment the binary is running in:
//   "gramine-sgx"         Gramine's /dev/attestation is present (SGX enclave)
//   "sev-snp"             a real SEV-SNP report was obtained for this process
//   "sev-snp-unverified"  /dev/sev-guest exists but no report could be
//                         obtained; never counts as a TEE run
//   "native"              none of the above
// Fail closed: "sev-snp" is returned only after SNP_GET_REPORT succeeds. In
// that case the report and the attested public key are written to
// <evidence_dir>/snp_report.bin and <evidence_dir>/snp_pubkey.der, and the
// parsed report fields are appended to *evidence (if given). The attested
// key is crypto.hpp attestationKeyDER(), so report_data = SHA-512 of the key
// recorded as attestation_key_der. An empty
// evidence_dir skips writing files but still requires a successful report.
std::string detectExecutionMode(const std::string& evidence_dir = "",
                                Provenance* evidence = nullptr);

// Provenance shared by every experiment: enough to tie a results.csv back to
// the code, host, and execution mode that produced it. `exp_dir` is the
// experiment's output directory; TEE evidence files are written there.
Provenance baseProvenance(const std::string& experiment,
                          const CliOptions& options,
                          const std::string& exp_dir);

// Names of the files writeResultsManifest() creates.
constexpr const char* kResultsManifest = "results_manifest.txt";
constexpr const char* kResultsManifestSig = "results_manifest.sig";

// Ties an experiment's outputs to the attested key. Writes
// <dir>/results_manifest.txt with one "<sha256-hex>  <relative path>" line
// (sha256sum format) per regular file under dir, recursively and sorted,
// except the manifest and its signature; then signs the manifest bytes with
// the private key behind crypto.hpp attestationKeyDER() (ECDSA P-256 over
// SHA-256, DER) into <dir>/results_manifest.sig. On an SEV-SNP run that key
// is the one report_data binds, so the signature shows the results were
// produced by the attested process. Call it after every output is closed.
void writeResultsManifest(const std::string& dir);

} // namespace plosha

#endif // PLOSHA_PROVENANCE_HPP
