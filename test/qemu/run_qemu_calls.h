// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_RUN_QEMU_CALLS_H_
#define TEST_QEMU_RUN_QEMU_CALLS_H_

// A fixture for host tests of what scripts/run-qemu.sh does with the programs
// it is given: qemu, qemu-img and the mkfs tools are fake_run_qemu_tool, which
// notes each call. Nothing here needs root or a kernel. Environment, from
// BUILD.bazel: RUN_QEMU, FAKE_RUN_QEMU_TOOL, HOST_SH_LAUNCHER,
// DCFS_HOST_TOOLS, DCFS_PRESSURE_PROBE, FAKE_CLOCK, FAKE_TASKSET.
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"

namespace dcfs {

class RunQemuCalls : public testing::Test {
 protected:
  struct Invocation {
    std::vector<std::string> options = {};
    // The disk-specs, <device>:<fstype>:<size>[:<mkfs options>].
    std::vector<std::string> disks = {};
    // Off, the guest runs a script (an e2e boot); on, a test binary (--unit).
    bool unit = false;
    // What the guest prints; a guest that passed, if it is not given.
    std::optional<std::string> console = std::nullopt;
  };
  struct Outcome {
    bool passed = false;
    std::string output;  // standard output and error
  };

  void SetUp() override;
  void TearDown() override;

  // Runs run-qemu.sh with the fakes over the guest's console. The calls, the
  // images and the serial log of a run before it are removed first.
  Outcome Run(const Invocation &invocation);

  // Expects `invocation` to be refused with `why`, before any program ran.
  void ExpectRefused(const Invocation &invocation, std::string_view why);
  // The same for what is seen only after the disks are made: no guest booted.
  void ExpectRefusedToBoot(const Invocation &invocation, std::string_view why);

  // The calls of the program `name` (qemu, qemu-img, mke2fs, mkfs-xfs,
  // mkfs-btrfs) in the last run: its arguments, joined by a space. An mke2fs
  // call starts with its MKE2FS_CONFIG=.
  std::vector<std::string> CallsOf(std::string_view name) const;
  // The arguments of each guest the last run booted, and of the one guest it
  // booted.
  std::vector<std::vector<std::string>> Boots() const;
  std::vector<std::string> GuestArguments() const;

  // From now on a run lasts 10 s by a clock of its own (fake_clock), and tasks
  // of the host wait for a CPU for `waited` of them.
  void LoadHost(absl::Duration waited);

  // A file of the test's directory, by the name it has there.
  std::string Path(std::string_view name) const;
  std::string Contents(std::string_view name) const;
  std::vector<std::string> FilesOf(std::string_view name) const;
  void Write(std::string_view name, std::string_view contents) const;
  // The initramfs the last guest was given, and the run's serial log.
  std::string Initramfs() const { return Contents("initrd.seen"); }
  std::string SerialLog() const { return Contents("out/serial.log"); }

  // What run-qemu.sh runs with: this test's environment less the knobs a
  // noisy job sets for every test, plus what a test adds.
  Environment environment_;
  // The mkfs tools' flags, and the kernel: a test may take one away.
  std::vector<std::string> tools_;
  std::string kernel_;

  // The line guest/init ends every guest's console with, before its verdict.
  static constexpr std::string_view kMemLine =
      "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
      "peak_shmem=1000000\n";

 private:
  std::vector<std::vector<std::string>> ArgumentsOf(
      std::string_view name) const;

  std::string directory_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_RUN_QEMU_CALLS_H_
