// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The runner's file readers: the test list, the baseline and the request
// that falls back to the list. They open files, so they need the kernel
// (pynfs_file_test.cc runs them in the guest); the parsers they call are
// pure and live in pynfs_tests.h.
#ifndef DCFS_THIRD_PARTY_PYNFS_PYNFS_FILES_H_
#define DCFS_THIRD_PARTY_PYNFS_PYNFS_FILES_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "third_party/pynfs/pynfs_tests.h"

namespace dcfs {

// Reads the list at `path` completely and parses it. A missing file, a read
// error (an incomplete list) and an empty list are errors with the file name
// and, for the first two, the underlying diagnostic.
absl::StatusOr<std::vector<std::string>> ReadPynfsTestList(
    std::string_view path);

// Reads the baseline at `path` whole and parses it; a file that cannot be
// read is an error with the file name and the underlying diagnostic.
absl::StatusOr<std::vector<PynfsBaselineEntry>> ReadPynfsBaseline(
    std::string_view path);

// The request precedence: an explicit request wins, then the kernel command
// line's codes (PynfsRequestOverride), then the checked-in list at
// `list_path`.
absl::StatusOr<std::vector<std::string>> SelectPynfsRequest(
    const std::vector<std::string> &explicit_request,
    const std::vector<std::string> &cmdline_codes, std::string_view list_path);

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_PYNFS_PYNFS_FILES_H_
