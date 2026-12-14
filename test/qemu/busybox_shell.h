// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_BUSYBOX_SHELL_H_
#define TEST_QEMU_BUSYBOX_SHELL_H_

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs::testonly {

// What of a child's output Sh collects.
enum class ShellCapture {
  kStdout,  // its standard output; its standard error is the test's own
  kOutput,  // its standard output and error, interleaved
};

// How a shell ended, and what of its output was collected.
struct ShellRun {
  int wait_status = 0;  // as wait(2) gives it; decode with WIF* and W*
  std::string output;
};

// A host test's way to run a guest shell library: the declared busybox
// (BUSYBOX, from BUILD.bazel: the rootpath of
// @alpine_busybox//:root/bin/busybox.static) with a directory of applet links
// as the whole PATH, the tools the guest has and no others. The directory
// lives under TEST_TMPDIR and is removed with the object.
class BusyboxShell {
 public:
  // Links each of `applets` (names such as "awk" or "sort") to the busybox in
  // a fresh work directory.
  static absl::StatusOr<BusyboxShell> Create(
      const std::vector<std::string> &applets);

  BusyboxShell(BusyboxShell &&other) noexcept
      : work_(std::exchange(other.work_, "")),
        functions_(std::move(other.functions_)) {}
  BusyboxShell(const BusyboxShell &) = delete;
  BusyboxShell &operator=(const BusyboxShell &) = delete;
  BusyboxShell &operator=(BusyboxShell &&) = delete;
  ~BusyboxShell();

  // The work directory; files a test writes live below it.
  const std::string &work() const { return work_; }
  // `name` below the work directory.
  std::string Path(std::string_view name) const;

  // Writes `contents` to the file `name` below the work directory.
  absl::Status WriteFile(std::string_view name,
                         std::string_view contents) const;

  // Adds the command `name` to the PATH: an executable file with `body` (no
  // interpreter line, so busybox sh runs it) that the shell finds as it finds
  // an applet.
  absl::Status AddCommand(std::string_view name, std::string_view body) const;

  // Defines the shell function `name` with `body` at the start of every
  // script Sh runs: for a command that must be a function of the shell, as
  // the declared busybox runs a file without an interpreter line only if its
  // applet does (and a command that is a program of another tree).
  void AddFunction(std::string_view name, std::string_view body);

  // Runs `script` as `sh -c script sh ARGS...` with PATH the applet
  // directory alone, `environment` (name, value) added, and returns what
  // `capture` asks for. The test links no more of dcfs than this: a host test
  // does not link the kernel layer (//tools:repo_shape_test).
  absl::StatusOr<ShellRun> Sh(
      std::string_view script, const std::vector<std::string> &args,
      ShellCapture capture,
      const std::vector<std::pair<std::string, std::string>> &environment = {});

  // The standard output of `script` run as by Sh, a test of a shell function
  // asking only for what it printed.
  absl::StatusOr<std::string> Output(
      std::string_view script, const std::vector<std::string> &args = {},
      const std::vector<std::pair<std::string, std::string>> &environment = {});

  // The whole of what `function ARGS...` prints and its status, as one
  // string: its standard output followed by a line "rc=<status>", the shape
  // the shell tests of these libraries compared. `quiet_lib` (guest/lib.sh,
  // whose output the tests do not want; empty for none) is sourced first,
  // then each of `libs` in order, and `FAILED` is 0 after each. Standard
  // input is the file `stdin_path` if that is not empty.
  absl::StatusOr<std::string> RunFunction(
      std::string_view quiet_lib, const std::vector<std::string> &libs,
      std::string_view function, const std::vector<std::string> &args = {},
      std::string_view stdin_path = "");

 private:
  explicit BusyboxShell(std::string work) : work_(std::move(work)) {}

  std::string work_;
  std::string functions_;
};

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_BUSYBOX_SHELL_H_
