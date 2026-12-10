#ifndef PLOSHA_PROVENANCE_HPP
#define PLOSHA_PROVENANCE_HPP

#include "config.hpp"
#include <string>
#include <utility>
#include <vector>

namespace plosha {

// Execution environment the binary is running in, e.g. "native" or
// "gramine-sgx". Kept in its own function so TEE-specific detection can be
// extended without touching the experiment code.
std::string detectExecutionMode();

// Provenance shared by every experiment: enough to tie a results.csv back to
// the code, host, and execution mode that produced it.
std::vector<std::pair<std::string, std::string>>
baseProvenance(const std::string& experiment, const ExperimentConfig& config);

} // namespace plosha

#endif // PLOSHA_PROVENANCE_HPP
