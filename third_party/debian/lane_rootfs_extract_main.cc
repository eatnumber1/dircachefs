// SPDX-License-Identifier: MIT
// lane_rootfs_extract --tar=FILE --sha256=FILE [--cache_root=DIR] [--sweep]
// Ensures the tar is unpacked, read-only, in DIR/<sha256>-v<N> (lane_rootfs_
// extract.h), under a lease of that key, and prints that directory on
// standard output; with --sweep it then tries one sweep of DIR (Lease::Sweep)
// before it lets the lease go and exits. Exit codes: 0; 1 the tar was refused,
// the extraction or the sweep failed (the reason on standard error); 2
// usage.
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "third_party/debian/lane_rootfs_events.h"
#include "third_party/debian/lane_rootfs_extract.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units.
ABSL_FLAG(std::string, tar, "", "the tar to unpack.");
ABSL_FLAG(std::string, sha256, "",
          "the file holding the tar's sha256 (a sha256sum line is fine).");
ABSL_FLAG(
    std::string, cache_root, "",
    "the directory of the trees; default: $HOME/.cache/dcfs/lane-rootfs.");
ABSL_FLAG(bool, sweep, false,
          "after the ensure, try one sweep of the cache root: old trees and "
          "the leftovers of crashed runs are collected.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr std::string_view kUsage =
    "lane_rootfs_extract --tar=FILE --sha256=FILE [--cache_root=DIR] "
    "[--sweep]: ensures the tar is unpacked and prints the directory.";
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
  absl::StatusOr<std::unique_ptr<dcfs::lane_rootfs::Events>> events =
      dcfs::lane_rootfs::MainEvents(options.cache_root);
  if (!events.ok()) {
    absl::FPrintF(stderr, "lane_rootfs_extract: %s\n",
                  events.status().ToString());
    return kFailedExit;
  }
  options.events = events->get();
  absl::StatusOr<dcfs::lane_rootfs::Lease> lease =
      dcfs::lane_rootfs::Lease::Take(options);
  absl::StatusOr<std::string> root =
      lease.ok() ? lease->Ensure() : lease.status();
  if (!root.ok()) {
    absl::FPrintF(stderr, "lane_rootfs_extract: %s\n",
                  root.status().ToString());
    return kFailedExit;
  }
  absl::FPrintF(stdout, "%s\n", *root);
  // Before the sweep: the caller has its directory even if the sweep fails.
  std::fflush(stdout);
  if (absl::GetFlag(FLAGS_sweep)) {
    if (const absl::Status swept = lease->Sweep(); !swept.ok()) {
      absl::FPrintF(stderr, "lane_rootfs_extract: sweep: %s\n",
                    swept.ToString());
      return kFailedExit;
    }
  }
  return 0;
}
