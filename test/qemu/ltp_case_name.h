// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_LTP_CASE_NAME_H_
#define TEST_QEMU_LTP_CASE_NAME_H_

// What names an LTP lock case binary, for the guest runner
// (guest/ltp_locks_test.cc) and the host check of the initramfs
// (ltp_locks_initramfs_test.cc).

#include <string_view>

#include "absl/strings/ascii.h"
#include "absl/strings/strip.h"

namespace dcfs {

// A case binary's name, as LTP names the tests: "fcntl" or "flock" and two
// digits (third_party/ltp/BUILD.ltp's _FCNTL_TESTS and _FLOCK_TESTS). The
// dcfs binary beside them does not match.
inline bool IsLtpCaseName(std::string_view name) {
  std::string_view rest = name;
  if (!(absl::ConsumePrefix(&rest, "fcntl") ||
        absl::ConsumePrefix(&rest, "flock"))) {
    return false;
  }
  return rest.size() == 2 &&
         absl::ascii_isdigit(static_cast<unsigned char>(rest[0])) &&
         absl::ascii_isdigit(static_cast<unsigned char>(rest[1]));
}

}  // namespace dcfs

#endif  // TEST_QEMU_LTP_CASE_NAME_H_
