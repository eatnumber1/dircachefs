// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// mkfstools TREE MKE2FS_CONF OUT: writes the archive of fstools_archive.h.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/fstools_archive.h"

namespace {

absl::Status Write(std::string_view tree, std::string_view mke2fs_conf,
                   std::string_view out) {
  ASSIGN_OR_RETURN(std::string archive,
                   dcfs::FstoolsArchive(tree, mke2fs_conf));
  return dcfs::WriteStringToFile(out, archive);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  constexpr size_t kArguments = 4;
  std::span<char *absl_nonnull> args =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  if (args.size() != kArguments) {
    absl::FPrintF(stderr, "usage: mkfstools TREE MKE2FS_CONF OUT\n");
    return 2;
  }
  if (absl::Status status = Write(args[1], args[2], args[3]); !status.ok()) {
    absl::FPrintF(stderr, "mkfstools: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
