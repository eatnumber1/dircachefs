// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/sibylfs_report_files.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/testonly/files.h"
#include "test/qemu/guest/sibylfs_report.h"

namespace dcfs::testonly {

absl::StatusOr<std::string> ReadOrEmpty(std::string_view path) {
  absl::StatusOr<std::string> contents = ReadFileToString(path);
  if (!contents.ok() && absl::IsNotFound(contents.status())) {
    return std::string();
  }
  return contents;
}

absl::StatusOr<SibylfsReport> ReportFromFiles(std::string_view mode,
                                              std::string_view fstype,
                                              std::string_view verdicts_path,
                                              std::string_view listed_path,
                                              std::string_view expected_path) {
  absl::StatusOr<std::string> verdicts = ReadOrEmpty(verdicts_path);
  absl::StatusOr<std::string> listed = ReadOrEmpty(listed_path);
  absl::StatusOr<std::string> expected = ReadOrEmpty(expected_path);
  for (const absl::StatusOr<std::string> *file :
       {&verdicts, &listed, &expected}) {
    if (!file->ok()) return file->status();
  }
  return ReportFromTexts(mode, fstype, *verdicts, *listed, *expected);
}

}  // namespace dcfs::testonly
