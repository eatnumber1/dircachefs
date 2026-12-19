// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The key of CI's kernel cache (ci.yml, "Compute the kernel cache key"): a hash
// that changes exactly when a build of the kernels could. It has four parts,
// since none shows the others: the action keys of `bazel aquery` (commands,
// tools, flags, input paths; no contents), the contents of the repository's
// source files `bazel query` lists, MODULE.bazel with its lock and
// .bazelversion (inputs of the repository rules), and the files git lists under
// third_party/llvm and the Debian locks. The unit test changes each part.
#ifndef DCFS_TOOLS_CI_KERNEL_KEY_H_
#define DCFS_TOOLS_CI_KERNEL_KEY_H_

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

// Runs a program to its end and returns what it wrote to standard output; a
// program that cannot be run, or exits non-zero, is an error. The fake of the
// unit test answers from a table; the command's own is in
// ci_kernel_key_main.cc.
class KernelKeyHost {
 public:
  KernelKeyHost() = default;
  KernelKeyHost(const KernelKeyHost &) = default;
  KernelKeyHost &operator=(const KernelKeyHost &) = default;
  KernelKeyHost(KernelKeyHost &&) = default;
  KernelKeyHost &operator=(KernelKeyHost &&) = default;
  virtual ~KernelKeyHost() = default;
  virtual absl::StatusOr<std::string> Stdout(
      std::span<const std::string> argv) = 0;
  // The 64 lowercase hex digits of the SHA-256 digest of `bytes`, as
  // sha256sum(1) prints them. The command's own runs coreutils' sha256sum,
  // which the CI host has, so that no library is built for it.
  virtual absl::StatusOr<std::string> Sha256(std::string_view bytes) = 0;
};

// The digest of `bytes` by `program`, a sha256sum(1) (coreutils', or a
// busybox that runs as one): what the command's host and the unit test's fake
// both answer KernelKeyHost::Sha256 with.
absl::StatusOr<std::string> RunSha256sum(std::string_view program,
                                         std::string_view bytes);

// The host of the command: runs programs as children of the checkout,
// searching `path` (a PATH list), and digests with the `sha256sum` it finds
// there.
class ProcessKernelKeyHost : public KernelKeyHost {
 public:
  ProcessKernelKeyHost(std::string path, std::string workspace)
      : path_(std::move(path)), workspace_(std::move(workspace)) {}

  absl::StatusOr<std::string> Stdout(
      std::span<const std::string> argv) override;
  absl::StatusOr<std::string> Sha256(std::string_view bytes) override;

 private:
  std::string path_;
  std::string workspace_;
};

struct KernelKeyRequest {
  // Bazel's own flags of the build the key is for, as `--config=asan`.
  std::vector<std::string> flags;
  // The labels of the kernels.
  std::vector<std::string> targets;
  // The checkout: where the files are read, and where Bazel and git run.
  std::string workspace;
};

// The request of the command: `flags` are its arguments (Bazel's, of the
// build the key is for), the checkout is BUILD_WORKSPACE_DIRECTORY (which
// `bazel run` sets) and the kernels' labels DCFS_KERNEL_TARGETS, separated by
// spaces. An error when either variable is missing or empty.
absl::StatusOr<KernelKeyRequest> KernelKeyRequestFrom(
    std::span<const std::string> flags,
    const absl::flat_hash_map<std::string, std::string> &environment);

// The hex SHA-256 of the kernels' build inputs (see the top of this file). An
// error when a query fails, answers nothing parseable, lists no action or no
// source file, or a file cannot be read.
absl::StatusOr<std::string> KernelKey(const KernelKeyRequest &request,
                                      KernelKeyHost &host);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_KERNEL_KEY_H_
