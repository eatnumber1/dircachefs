// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GTEST_FILTER_WORD_H_
#define TEST_QEMU_GTEST_FILTER_WORD_H_

#include <optional>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The kernel command-line word that gives a guest's gtest the filter of
// `bazel test --test_filter` (Bazel's TESTBRIDGE_TEST_ONLY, `filter`):
// GTEST_FILTER=<filter>, which the kernel hands to init and so to the test
// binary's environment, as it does the shard's variables. "" when there is no
// filter (unset or empty). An error, with the reason, for a filter that the
// guest cannot be given: a script guest has no cases to filter
// (`script_guest`), and the kernel command line is split at white space and
// reads quotes, so only the characters of a gtest pattern are carried:
// letters, digits and _ . / : - * ?
absl::StatusOr<std::string> GuestFilterWord(
    std::optional<std::string_view> filter, bool script_guest);

}  // namespace dcfs

#endif  // TEST_QEMU_GTEST_FILTER_WORD_H_
