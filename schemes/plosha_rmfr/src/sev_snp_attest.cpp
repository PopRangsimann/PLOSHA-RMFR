#include "sev_snp_attest.hpp"

#include <chrono>
#include <cstring>
#include <stdexcept>
#include <sys/stat.h>

#include <openssl/sha.h>

#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace plosha {

std::string toHex(const uint8_t* data, size_t len) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; ++i) {
    out.push_back(digits[data[i] >> 4]);
    out.push_back(digits[data[i] & 0xF]);
  }
  return out;
}

bool snpDevicePresent() {
  struct stat st;
  return stat(kSevGuestDevice, &st) == 0;
}

#ifdef __linux__
namespace {

// Local copies of the uapi structures in <linux/sev-guest.h>, so the build
// does not depend on the kernel headers installed on the build host. Layout
// and ioctl number are fixed by the kernel ABI.
struct SnpReportReq {
  uint8_t user_data[64];
  uint32_t vmpl;
  uint8_t rsvd[28];
};
static_assert(sizeof(SnpReportReq) == 96, "snp_report_req layout");

struct SnpReportResp {
  uint8_t data[4000];
};

struct SnpGuestRequestIoctl {
  uint8_t msg_version;
  uint64_t req_data;
  uint64_t resp_data;
  union {
    uint64_t exitinfo2;
    struct {
      uint32_t fw_error;
      uint32_t vmm_error;
    } err;
  };
};
static_assert(sizeof(SnpGuestRequestIoctl) == 32, "snp_guest_request_ioctl layout");

// _IOWR('S', 0x0, struct snp_guest_request_ioctl)
constexpr unsigned long kSnpGetReport =
    (3UL << 30) | (static_cast<unsigned long>(sizeof(SnpGuestRequestIoctl)) << 16) |
    (static_cast<unsigned long>('S') << 8) | 0x0UL;

// MSG_REPORT_RSP payload: status, report_size, 24 reserved bytes, report.
constexpr size_t kRespHeader = 32;

// ATTESTATION_REPORT field offsets (AMD SEV-SNP ABI spec, Table "ATTESTATION_REPORT").
constexpr size_t kOffPolicy = 0x08;
constexpr size_t kOffVmpl = 0x30;
constexpr size_t kOffReportData = 0x50;
constexpr size_t kOffMeasurement = 0x90;

template <typename T> T readLE(const uint8_t* p) {
  T v = 0;
  for (size_t i = 0; i < sizeof(T); ++i) v |= static_cast<T>(p[i]) << (8 * i);
  return v;
}

struct Fd {
  int fd;
  ~Fd() { if (fd >= 0) close(fd); }
};

} // namespace

SnpAttestation requestSnpReport(const std::vector<uint8_t>& public_key,
                                uint32_t vmpl) {
  if (public_key.empty())
    throw std::runtime_error("SEV-SNP: refusing to attest an empty public key");

  SnpReportReq req;
  std::memset(&req, 0, sizeof(req));
  SHA512(public_key.data(), public_key.size(), req.user_data);
  req.vmpl = vmpl;

  SnpReportResp resp;
  std::memset(&resp, 0, sizeof(resp));

  SnpGuestRequestIoctl io;
  std::memset(&io, 0, sizeof(io));
  io.msg_version = 1;
  io.req_data = reinterpret_cast<uint64_t>(&req);
  io.resp_data = reinterpret_cast<uint64_t>(&resp);

  Fd dev{open(kSevGuestDevice, O_RDWR)};
  if (dev.fd < 0)
    throw std::runtime_error(std::string("SEV-SNP: cannot open ") +
                             kSevGuestDevice + ": " + std::strerror(errno));

  auto t0 = std::chrono::steady_clock::now();
  int rc = ioctl(dev.fd, kSnpGetReport, &io);
  auto t1 = std::chrono::steady_clock::now();
  if (rc != 0) {
    int err = errno;
    throw std::runtime_error(
        std::string("SEV-SNP: SNP_GET_REPORT ioctl failed: ") +
        std::strerror(err) + " (fw_error=0x" + toHex(reinterpret_cast<uint8_t*>(&io.err.fw_error), 4) +
        " vmm_error=0x" + toHex(reinterpret_cast<uint8_t*>(&io.err.vmm_error), 4) + ", little-endian)");
  }

  const uint32_t status = readLE<uint32_t>(resp.data);
  const uint32_t size = readLE<uint32_t>(resp.data + 4);
  if (status != 0)
    throw std::runtime_error("SEV-SNP: firmware returned status " + std::to_string(status));
  if (size != kSnpReportSize)
    throw std::runtime_error("SEV-SNP: unexpected report size " + std::to_string(size));

  SnpAttestation a;
  a.raw_report.assign(resp.data + kRespHeader, resp.data + kRespHeader + kSnpReportSize);
  const uint8_t* r = a.raw_report.data();
  a.policy = readLE<uint64_t>(r + kOffPolicy);
  a.vmpl = readLE<uint32_t>(r + kOffVmpl);
  std::memcpy(a.report_data.data(), r + kOffReportData, 64);
  std::memcpy(a.measurement.data(), r + kOffMeasurement, 48);
  a.latency_us = std::chrono::duration<double, std::micro>(t1 - t0).count();

  // The firmware must echo exactly what we asked it to sign.
  if (std::memcmp(a.report_data.data(), req.user_data, 64) != 0)
    throw std::runtime_error("SEV-SNP: report_data in report does not match the request");
  if (a.vmpl != vmpl)
    throw std::runtime_error("SEV-SNP: report VMPL " + std::to_string(a.vmpl) +
                             " differs from requested VMPL " + std::to_string(vmpl));
  return a;
}

#else

SnpAttestation requestSnpReport(const std::vector<uint8_t>&, uint32_t) {
  throw std::runtime_error("SEV-SNP: attestation is only supported on Linux");
}

#endif

} // namespace plosha
