// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The host's half of the coverage pipeline of a guest test, shared
// by both runners: scripts/run-qemu.sh (QEMU) and uml_runner (UML). The guest
// tars the profiles of its instrumented processes onto an extra disk
// (guest/init, dump_profraw); after the run this reads the tar off the disk
// image and has scripts/cov-lcov.sh turn the profiles into the test's lcov
// file in COVERAGE_DIR, which Bazel's lcov merger picks up.
#ifndef TEST_QEMU_COV_COLLECT_H_
#define TEST_QEMU_COV_COLLECT_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The size of the guest's coverage disk: room for the profiles of every
// instrumented binary of the test.
inline constexpr std::size_t kCoverageDiskBytes = std::size_t{256} << 20;

// What one run's collection needs.
struct CoverageCollection {
  // The raw image of the coverage disk the guest wrote its tar to, removed
  // once read; the profiles are extracted into a directory beside it.
  std::string disk;
  // The file that marks the declared host tools' directory (DCFS_HOST_TOOLS,
  // //test/qemu:host_tools, row F1523). The script runs as that directory's
  // `sh` with that directory as its whole PATH, so that the commands it runs
  // are the declared busybox's on every runner.
  std::string host_tools;
  // scripts/cov-lcov.sh and the LLVM tools it is given.
  std::string script;
  std::string llvm_profdata;
  std::string llvm_cov;
  // COVERAGE_DIR, and the name (CoverageFileName) of this run's file in it.
  std::string coverage_dir;
  std::string name;
  // Where a copy of the lcov file goes (empty for nowhere), and whether the
  // raw profiles and the merged one are copied below it too, as `profraw`
  // (DCFS_KEEP_PROFRAW=1).
  std::string lcov_copy_dir;
  bool keep_profraw = false;
  // The instrumented binaries that wrote the profiles.
  std::vector<std::string> objects;
};

// Writes the regular files of the tar at `tar_path` into `directory`, each
// under its last path component, and returns how many. The tar ends at its
// first all-zero header, which an empty (never written) disk has at once; an
// error leaves the files before it in place.
absl::StatusOr<int> ExtractProfiles(const std::string &tar_path,
                                    const std::string &directory);

// `name` as the file of a run's lcov in COVERAGE_DIR: every character but a
// letter, digit, '_', '.' or '-' becomes '_', and ".dat" follows.
std::string CoverageFileName(std::string_view name);

// Extracts the profiles of `collection.disk`, runs the script over them and
// the objects, and copies the results as asked. An error says why the run
// must fail rather than report less coverage than it ran; a disk with no
// profile (no instrumented process exited normally) is no error.
absl::Status CollectCoverage(const CoverageCollection &collection);

}  // namespace dcfs

#endif  // TEST_QEMU_COV_COLLECT_H_
