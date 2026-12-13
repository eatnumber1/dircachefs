// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest_closure.h"

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs::guest_closure {

std::vector<std::string> Names(std::string_view, const Texts &) { return {}; }

std::map<std::string, std::vector<std::string>> Closures(const Texts &) {
  return {};
}

absl::StatusOr<Scripts> ScriptsFor(const Texts &, std::string_view, bool, bool,
                                   const std::vector<std::string> &) {
  return absl::UnimplementedError("not yet");
}

}  // namespace dcfs::guest_closure
