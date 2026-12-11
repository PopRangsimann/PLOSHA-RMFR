#ifndef PLOSHA_SEV_SNP_ATTEST_HPP
#define PLOSHA_SEV_SNP_ATTEST_HPP

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace plosha {

// AMD SEV-SNP guest attestation through the Linux sev-guest driver
// (/dev/sev-guest, SNP_GET_REPORT ioctl). The report binds a public key: its
// report_data field carries SHA-512 of the key bytes, so a verifier holding
// the report, the key and the AMD certificate chain can check that the key
// was generated inside this SNP guest.

constexpr const char* kSevGuestDevice = "/dev/sev-guest";
constexpr size_t kSnpReportSize = 1184;     // ATTESTATION_REPORT, AMD SEV-SNP ABI
constexpr uint64_t kSnpPolicyDebugBit = 1ULL << 19;

struct SnpAttestation {
  std::vector<uint8_t> raw_report;        // the full 1184-byte signed report
  std::array<uint8_t, 48> measurement{};  // launch digest (offset 0x90)
  uint64_t policy = 0;                    // guest policy (offset 0x08)
  uint32_t vmpl = 0;                      // VMPL recorded in the report (0x30)
  std::array<uint8_t, 64> report_data{};  // SHA-512(public key) (offset 0x50)
  double latency_us = 0.0;                // wall time of the ioctl alone
};

// True if the sev-guest device node exists. Says nothing about whether a
// report can actually be obtained: only requestSnpReport() proves that.
bool snpDevicePresent();

// Request a signed report whose report_data is SHA-512(public_key). `vmpl` is
// the VMPL the firmware records in the report; it must be >= the VMPL the
// guest runs at. Throws std::runtime_error on any failure (device missing,
// open/ioctl error, firmware error, malformed response, report_data echo
// mismatch); never returns a partial result.
SnpAttestation requestSnpReport(const std::vector<uint8_t>& public_key,
                                uint32_t vmpl = 0);

std::string toHex(const uint8_t* data, size_t len);

} // namespace plosha

#endif // PLOSHA_SEV_SNP_ATTEST_HPP
