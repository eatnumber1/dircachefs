// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/stress_phase.h"

#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_format.h"
#include "dcfs/status.h"
#include "dcfs/testonly/files.h"

namespace {

absl::Status Compare(std::string_view left, std::string_view right) {
  // stress.sh's fsx -l bounds the data file by FSX_LEN: 128 KiB short
  // (stress.sh:88), 1 MiB long and random (:96, :108). A missing or unreadable
  // file is a failure, so two missing files must never compare equal.
  ASSIGN_OR_RETURN(std::string a, dcfs::testonly::ReadFileToString(left));
  ASSIGN_OR_RETURN(std::string b, dcfs::testonly::ReadFileToString(right));
  if (a != b) {
    return dcfs::FailedPreconditionErrorBuilder()
           << left << " differs from " << right;
  }
  return absl::OkStatus();
}

int Result(const absl::Status &status) {
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "%s\n", status.ToString());
  return 1;
}

}  // namespace

// The C command dispatcher passes counted bytes. Convert at this language
// boundary; the comparison itself accepts string_view, not C strings.
extern "C" int CompareStressFiles(const void *absl_nonnull left,
                                  size_t left_size,
                                  const void *absl_nonnull right,
                                  size_t right_size) {
  return Result(
      Compare(std::string_view(static_cast<const char *>(left), left_size),
              std::string_view(static_cast<const char *>(right), right_size)));
}
