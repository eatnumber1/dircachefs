// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_RUN_QEMU_FAKE_H_
#define TEST_QEMU_RUN_QEMU_FAKE_H_

// A fixture for host tests of scripts/run-qemu.sh's own decisions: it runs
// the script with a fake qemu (fake_qemu.cc) that prints a canned serial
// log. Nothing here needs root or a kernel. Environment, from BUILD.bazel:
// RUN_QEMU, FAKE_QEMU, DCFS_HOST_TOOLS, HOST_SH_LAUNCHER.
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/spawn.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {

class RunQemuFake : public testing::Test {
 public:
  RunQemuFake() = default;
  ~RunQemuFake() override;
  RunQemuFake(const RunQemuFake &) = delete;
  RunQemuFake &operator=(const RunQemuFake &) = delete;
  RunQemuFake(RunQemuFake &&) = delete;
  RunQemuFake &operator=(RunQemuFake &&) = delete;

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
                     " TEST_UNDECLARED_OUTPUTS_DIR=", w, "/out ",
                     Absolute(Variable("HOST_SH_LAUNCHER")), " ",
                     std::filesystem::absolute(Variable("RUN_QEMU")).string(),
                     " ", flags_, mode == "--unit" ? "--unit " : "", "--qemu ",
                     fake, " --qboot ", w, "/qboot.rom --mke2fs ", fake,
                     " --mke2fs-conf ", w, "/mke2fs.conf --mkfs-xfs ", fake,
                     xfs_word_ ? " --cmdline dcfs_xfs_mkfs=-i,exchange=1" : "",
                     " --mkfs-btrfs ", fake, " ", w, "/kernel ", w, "/initrd ",
                     mode == "--unit" ? "" : mode, " 2>&1");
    // The script runs as a host_sh_test's does (host_sh.bzl, row F1544): by
    // host_sh_launcher, under the declared sh, with PATH the declared tools
    // alone. The shell here only carries the assignments and the redirect, and
    // is the declared one too, found by the path of DCFS_HOST_TOOLS, not
    // through the test's PATH.
    std::string tools = Absolute(Variable("DCFS_HOST_TOOLS"));
    std::string sh = absl::StrCat(tools.substr(0, tools.rfind('/')), "/sh");
    std::vector<std::string> argv = {sh, "-c", command};
    // The script runs without the knobs of the noisy job (DCFS_NOISY,
    // DCFS_SEED), which every test of a noisy run has in its environment:
    // what a test pins of the script's decisions is for the test to give in
    // env_, not for the job to change.
    absl::StatusOr<Environment> ambient = EnvironmentOfThisProcess();
    if (!ambient.ok()) {
      ADD_FAILURE() << "environment: " << ambient.status();
      return "";
    }
    std::vector<std::pair<std::string, std::string>> variables =
        ambient->Without("DCFS_NOISY").Without("DCFS_SEED").Entries();
    SpawnOptions options;
    options.environment = variables;
    options.replace_environment = true;
    absl::StatusOr<SpawnResult> result = Spawn(sh, argv, options);
    if (!result.ok()) {
      ADD_FAILURE() << "spawn failed: " << result.status();
      return "";
    }
    *status = result->wait_status;
    return result->output;
  }

  // `path` from the test's working directory, as the launcher makes it.
  static std::string Absolute(const std::string &path) {
    if (path.starts_with('/')) return path;
    absl::StatusOr<std::string> here = syscalls::getcwd();
    EXPECT_TRUE(here.ok()) << here.status();
    return absl::StrCat(here.ok() ? *here : ".", "/", path);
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

  // A tool that is a program of a Debian tree (debian_exec, which finds its
  // tree by NAME.cfg beside it): linked as it is, with a NAME.cfg of its own
  // that names the tree by an absolute path, since the tree is relative to the
  // directory the cfg was written for, not to this one.
  static void LinkTreeTool(const std::string &real, const std::string &dir,
                           const std::string &name) {
    absl::StatusOr<std::string> cfg =
        ReadFileToString(absl::StrCat(real, "/", name, ".cfg"));
    ASSERT_TRUE(cfg.ok()) << cfg.status();
    std::string written;
    for (std::string_view line :
         absl::StrSplit(*cfg, '\n', absl::SkipEmpty())) {
      if (absl::ConsumePrefix(&line, "tree=")) {
        absl::StatusOr<std::string> tree =
            syscalls::realpath(absl::StrCat(real, "/", line));
        ASSERT_TRUE(tree.ok()) << tree.status();
        absl::StrAppend(&written, "tree=", *tree, "\n");
      } else {
        absl::StrAppend(&written, line, "\n");
      }
    }
    ASSERT_TRUE(
        WriteStringToFile(absl::StrCat(dir, "/", name, ".cfg"), written).ok());
    ASSERT_TRUE(syscalls::symlink(absl::StrCat(real, "/", name),
                                  absl::StrCat(dir, "/", name))
                    .ok());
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
      if (ReadFileToString((real / (name + ".cfg")).string()).ok()) {
        LinkTreeTool(real.string(), dir.string(), name);
      } else {
        std::filesystem::create_symlink(std::filesystem::canonical(real / name),
                                        dir / name);
      }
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

}  // namespace dcfs

#endif  // TEST_QEMU_RUN_QEMU_FAKE_H_
