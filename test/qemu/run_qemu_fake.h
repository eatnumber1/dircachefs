// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_RUN_QEMU_FAKE_H_
#define TEST_QEMU_RUN_QEMU_FAKE_H_

// A fixture for host tests of scripts/run-qemu.sh's own decisions: it runs
// the script with a fake qemu (fake_qemu.cc) that prints a canned serial
// log. Nothing here needs root or a kernel. Environment, from BUILD.bazel:
// RUN_QEMU, FAKE_QEMU, DCFS_HOST_TOOLS.
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "test/qemu/spawn.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs::testonly {

class RunQemuFake : public testing::Test {
 protected:
  void SetUp() override {
    work_ = std::filesystem::path(Variable("TEST_TMPDIR")) / "nul";
    std::filesystem::remove_all(work_);
    std::filesystem::create_directories(work_ / "out");
    for (std::string_view file :
         {"kernel", "initrd", "qboot.rom", "mke2fs.conf"}) {
      std::ofstream(work_ / file) << "";
    }
  }

  // Runs run-qemu.sh (with --unit, or a guest script's name) over `log` as
  // the guest's serial output; returns what it printed and sets `status`.
  std::string Run(std::string_view mode, std::string_view log, int *status) {
    std::ofstream(work_ / "canned", std::ios::binary) << log;
    // run-qemu.sh appends to the serial log: each run starts without one.
    std::filesystem::remove(work_ / "out" / "serial.log");
    std::string w = work_.string();
    // The fake stands for the mkfs tools too, since run-qemu.sh refuses a
    // host's path: a guest with disks runs it as them, and it makes nothing.
    std::string fake =
        std::filesystem::absolute(Variable("FAKE_QEMU")).string();
    std::string command =
        absl::StrCat(env_, "FAKE_QEMU_SERIAL=", w, "/canned TEST_TMPDIR=", w,
                     " TEST_UNDECLARED_OUTPUTS_DIR=", w, "/out sh ",
                     std::filesystem::absolute(Variable("RUN_QEMU")).string(),
                     " ", flags_, mode == "--unit" ? "--unit " : "", "--qemu ",
                     fake, " --qboot ", w, "/qboot.rom --mke2fs ", fake,
                     " --mke2fs-conf ", w, "/mke2fs.conf --mkfs-xfs ", fake,
                     xfs_word_ ? " --cmdline dcfs_xfs_mkfs=-i,exchange=1" : "",
                     " --mkfs-btrfs ", fake, " ", w, "/kernel ", w, "/initrd ",
                     mode == "--unit" ? "" : mode, " 2>&1");
    std::vector<std::string> argv = {"sh", "-c", command};
    absl::StatusOr<SpawnResult> result = Spawn("/bin/sh", argv);
    if (!result.ok()) {
      ADD_FAILURE() << "spawn failed: " << result.status();
      return "";
    }
    *status = result->wait_status;
    return result->output;
  }

  // What the test's own environment holds for `name` (BUILD.bazel's env).
  static std::string Variable(std::string_view name) {
    std::string value = TestEnvironmentValue(name);
    EXPECT_FALSE(value.empty()) << name << " is unset";
    return value;
  }

  // The names of the commands run-qemu.sh takes from DCFS_HOST_TOOLS, the
  // directory of the declared busybox's applets.
  static std::vector<std::string> HostToolNames() {
    std::ifstream in(Variable("DCFS_HOST_TOOLS"));
    std::vector<std::string> names;
    for (std::string line; std::getline(in, line);) names.push_back(line);
    return names;
  }

  // A directory like DCFS_HOST_TOOLS, but with each name of `replaced` linked
  // to the program it maps to; returns what DCFS_HOST_TOOLS is to name for it.
  std::string HostToolsWith(
      const std::vector<std::pair<std::string, std::string>> &replaced) {
    std::filesystem::path real =
        std::filesystem::absolute(Variable("DCFS_HOST_TOOLS")).parent_path();
    std::filesystem::path dir = work_ / "host-tools";
    std::filesystem::create_directories(dir);
    for (const std::string &name : HostToolNames()) {
      std::filesystem::create_symlink(std::filesystem::canonical(real / name),
                                      dir / name);
    }
    for (const auto &[name, program] : replaced) {
      std::filesystem::remove(dir / name);
      std::filesystem::create_symlink(std::filesystem::absolute(program),
                                      dir / name);
    }
    std::filesystem::copy_file(real / "APPLETS", dir / "APPLETS");
    return (dir / "APPLETS").string();
  }

  std::filesystem::path work_;
  // More of the environment ("NAME=value ") and of the script's flags
  // ("--boots 2 ") for the runs of a test.
  std::string env_;
  std::string flags_;
  // Whether the run is given the dcfs_xfs_mkfs= word of its command line
  // (xfs_mkfs_options.bzl), which an xfs disk needs.
  bool xfs_word_ = true;
};

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_RUN_QEMU_FAKE_H_
