// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_RUN_QEMU_FAKE_H_
#define TEST_QEMU_RUN_QEMU_FAKE_H_

// A fixture for host tests of scripts/run-qemu.sh's own decisions: it runs
// the script with a fake qemu (fake_qemu.cc) that prints a canned serial
// log. Nothing here needs root or a kernel. Environment, from BUILD.bazel:
// RUN_QEMU, FAKE_QEMU, DCFS_HOST_TOOLS.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"

namespace dcfs::testonly {

class RunQemuFake : public testing::Test {
 protected:
  void SetUp() override {
    // Read here and not through EnvironmentOfThisProcess: a host test may not
    // link the syscalls wrappers that one reads with.
    std::ifstream in("/proc/self/environ", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    ASSERT_FALSE(text.empty()) << "cannot read /proc/self/environ";
    const std::vector<std::string_view> assignments =
        absl::StrSplit(text, '\0', absl::SkipEmpty());
    environment_ = Environment::FromAssignments(assignments);
    work_ = std::filesystem::path(Variable("TEST_TMPDIR")) / "nul";
    std::filesystem::remove_all(work_);
    std::filesystem::create_directories(work_ / "out");
    for (const char *file : {"kernel", "initrd", "qboot.rom", "mke2fs.conf"}) {
      std::ofstream(work_ / file) << "";
    }
  }

  // Runs run-qemu.sh (with --unit, or a guest script's name) over `log` as
  // the guest's serial output; returns what it printed and sets `status`.
  std::string Run(std::string_view mode, std::string_view log, int *status) {
    std::ofstream(work_ / "canned", std::ios::binary) << log;
    // run-qemu.sh appends to the serial log: each run starts without one.
    std::filesystem::remove(work_ / "out" / "serial.log");
    const std::string w = work_.string();
    // The fake stands for the mkfs tools too, since run-qemu.sh refuses a
    // host's path: a guest with disks runs it as them, and it makes nothing.
    const std::string fake =
        std::filesystem::absolute(Variable("FAKE_QEMU")).string();
    const std::string command = absl::StrCat(
        env_, "FAKE_QEMU_SERIAL=", w, "/canned TEST_TMPDIR=", w,
        " TEST_UNDECLARED_OUTPUTS_DIR=", w, "/out sh ",
        std::filesystem::absolute(Variable("RUN_QEMU")).string(), " ", flags_,
        mode == "--unit" ? "--unit " : "", "--qemu ", fake, " --qboot ", w,
        "/qboot.rom --mke2fs ", fake, " --mke2fs-conf ", w,
        "/mke2fs.conf --mkfs-xfs ", fake, " --mkfs-btrfs ", fake, " ", w,
        "/kernel ", w, "/initrd ", mode == "--unit" ? "" : mode, " 2>&1");
    FILE *pipe = popen(command.c_str(), "r");
    if (pipe == nullptr) {
      ADD_FAILURE() << "popen failed";
      return "";
    }
    std::string output;
    char buffer[4096];
    while (size_t got = fread(buffer, 1, sizeof buffer, pipe)) {
      output.append(buffer, got);
    }
    *status = pclose(pipe);
    return output;
  }

  // What the test's own environment holds for `name` (BUILD.bazel's env).
  std::string Variable(std::string_view name) const {
    return environment_.Get(name).value();
  }

  // The names of the commands run-qemu.sh takes from DCFS_HOST_TOOLS, the
  // directory of the declared busybox's applets.
  std::vector<std::string> HostToolNames() const {
    std::ifstream in(Variable("DCFS_HOST_TOOLS"));
    std::vector<std::string> names;
    for (std::string line; std::getline(in, line);) names.push_back(line);
    return names;
  }

  // A directory like DCFS_HOST_TOOLS, but with each name of `replaced` linked
  // to the program it maps to; returns what DCFS_HOST_TOOLS is to name for it.
  std::string HostToolsWith(
      const std::vector<std::pair<std::string, std::string>> &replaced) {
    const std::filesystem::path real =
        std::filesystem::absolute(Variable("DCFS_HOST_TOOLS")).parent_path();
    const std::filesystem::path dir = work_ / "host-tools";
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

  Environment environment_;
  std::filesystem::path work_;
  // More of the environment ("NAME=value ") and of the script's flags
  // ("--boots 2 ") for the runs of a test.
  std::string env_;
  std::string flags_;
};

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_RUN_QEMU_FAKE_H_
