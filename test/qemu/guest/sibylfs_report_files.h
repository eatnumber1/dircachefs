// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The files of guest/sibylfs.sh's run, read for sibylfs_report
// (guest/sibylfs_report.h), apart from it because they go through the
// syscalls:: wrappers and so need a guest to test.
#ifndef TEST_QEMU_GUEST_SIBYLFS_REPORT_FILES_H_
#define TEST_QEMU_GUEST_SIBYLFS_REPORT_FILES_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "test/qemu/guest/sibylfs_report.h"

namespace dcfs::testonly {

// The text of the file `path`: empty if there is no such file (a run with no
// expected divergences), an error if it is not a readable regular file.
absl::StatusOr<std::string> ReadOrEmpty(std::string_view path);

// The same from the files themselves (a missing one is empty); an error too
// if one cannot be read.
absl::StatusOr<SibylfsReport> ReportFromFiles(std::string_view mode,
                                              std::string_view fstype,
                                              std::string_view verdicts_path,
                                              std::string_view listed_path,
                                              std::string_view expected_path);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_GUEST_SIBYLFS_REPORT_FILES_H_
