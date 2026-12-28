// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs/hidden_files.cc calls of other files, for harness_hidden_files.cc.
#include <cstdint>
#include <string>

#include "dcfs/hidden_names.h"

namespace dcfs {

// The harness has one name that is made, and no use for the checksum in it
// (dcfs/hidden_names_test.cc).
// NOLINTNEXTLINE(modernize-use-string-view): the header says what it is.
std::string MakeHiddenName(const HiddenNameKey & /*key*/,
                           const HiddenNameFile & /*file*/,
                           uint64_t /*random*/) {
  return "a";
}

}  // namespace dcfs
