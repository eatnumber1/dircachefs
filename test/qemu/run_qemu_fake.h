// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_RUN_QEMU_FAKE_H_
#define TEST_QEMU_RUN_QEMU_FAKE_H_

// A fixture for host tests of scripts/run-qemu.sh's own decisions: it runs
// the script with a fake qemu (fake_qemu.cc) that prints a canned serial
// log. Nothing here needs root or a kernel. Environment, from BUILD.bazel:
// RUN_QEMU, FAKE_QEMU.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"

namespace dcfs::testonly {

class RunQemuFake : public testing::Test {
 protected:
  void SetUp() override {
    work_ = std::filesystem::path(getenv("TEST_TMPDIR")) / "nul";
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
        std::filesystem::absolute(getenv("FAKE_QEMU")).string();
    const std::string command = absl::StrCat(
        env_, "FAKE_QEMU_SERIAL=", w, "/canned TEST_TMPDIR=", w,
        " TEST_UNDECLARED_OUTPUTS_DIR=", w, "/out sh ",
        std::filesystem::absolute(getenv("RUN_QEMU")).string(), " ", flags_,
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

  std::filesystem::path work_;
  // More of the environment ("NAME=value ") and of the script's flags
  // ("--boots 2 ") for the runs of a test.
  std::string env_;
  std::string flags_;
};

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_RUN_QEMU_FAKE_H_
