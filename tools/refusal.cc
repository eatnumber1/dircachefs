// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/refusal.h"

#include <string>
#include <vector>

#include "absl/strings/str_cat.h"

namespace dcfs {

std::string Report(const std::vector<Refusal> &refusals) {
  std::string report;
  for (const Refusal &refusal : refusals) {
    absl::StrAppend(&report, refusal.text(), "\n");
  }
  return report;
}

}  // namespace dcfs
