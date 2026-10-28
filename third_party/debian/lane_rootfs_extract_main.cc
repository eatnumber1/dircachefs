// SPDX-License-Identifier: MIT
// lane_rootfs_extract --tar=FILE --sha256=FILE [--cache_root=DIR]
// Ensures the tar is unpacked, read-only, in DIR/<sha256>-v<N> (lane_rootfs_
// extract.h) and prints that directory on standard output. Exit codes: 0; 1
// the tar was refused or the extraction failed (the reason on standard
// error); 2 usage.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "third_party/debian/lane_rootfs_extract.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units.
ABSL_FLAG(std::string, tar, "", "the tar to unpack.");
ABSL_FLAG(std::string, sha256, "",
          "the file holding the tar's sha256 (a sha256sum line is fine).");
ABSL_FLAG(
    std::string, cache_root, "",
    "the directory of the trees; default: $HOME/.cache/dcfs/lane-rootfs.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr std::string_view kUsage =
    "lane_rootfs_extract --tar=FILE --sha256=FILE [--cache_root=DIR]: ensures "
    "the tar is unpacked and prints the directory.";
constexpr int kFailedExit = 1;
constexpr int kUsageExit = 2;

}  // namespace

int main(int argc, char **argv) {
  absl::SetProgramUsageMessage(kUsage);
  absl::ParseCommandLine(argc, argv);
  dcfs::lane_rootfs::Options options;
  options.tar_path = absl::GetFlag(FLAGS_tar);
  options.sha256_path = absl::GetFlag(FLAGS_sha256);
  options.cache_root = absl::GetFlag(FLAGS_cache_root);
  if (options.cache_root.empty()) {
    const char *home = std::getenv("HOME");
    if (home != nullptr && *home != '\0') {
      options.cache_root = absl::StrCat(home, "/.cache/dcfs/lane-rootfs");
    }
  }
  if (options.tar_path.empty() || options.sha256_path.empty() ||
      options.cache_root.empty()) {
    absl::FPrintF(stderr, "%s\n", kUsage);
    return kUsageExit;
  }
  const absl::StatusOr<std::string> root = dcfs::lane_rootfs::Ensure(options);
  if (!root.ok()) {
    absl::FPrintF(stderr, "lane_rootfs_extract: %s\n",
                  root.status().ToString());
    return kFailedExit;
  }
  absl::FPrintF(stdout, "%s\n", *root);
  return 0;
}
