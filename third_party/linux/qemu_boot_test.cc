// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Boots a QEMU guest kernel (qemu_kernel.bzl) the way test/qemu/scripts/
// run-qemu.sh boots a guest (microvm, virtio-mmio, qboot, TCG) with an
// initramfs of one static init, and checks what the guest reports: the
// kernel's exact release, that it has its BTF (the need kprobes), and that it
// reached userspace. It prints the time
// the boot took and the kernel's size as a report; no verdict depends on
// either (the only time limit is Bazel's).
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/cpio_newc.h"
#include "tools/script_test.h"

namespace {

using ::dcfs::script_test::PathFromEnv;
using ::testing::HasSubstr;

// An executable file of an initramfs.
constexpr unsigned kExecutableFile = 0100755;

// Guest memory, as run-qemu.sh gives a one-CPU unit test.
constexpr int kMemoryMiB = 192;

TEST(QemuBootTest, TheKernelBootsToUserspaceWithTheReleaseOfItsPin) {
  absl::StatusOr<std::string> directory =
      dcfs::script_test::NewDirectory("boot");
  ASSERT_THAT(directory, ::absl_testing::IsOk());
  absl::StatusOr<std::string> init =
      dcfs::script_test::ReadFile(PathFromEnv("QEMU_BOOT_INIT"));
  ASSERT_THAT(init, ::absl_testing::IsOk());
  std::string archive;
  dcfs::cpio::AddEntry(&archive, "init", kExecutableFile, *init);
  dcfs::cpio::AddTrailer(&archive);
  std::string initramfs = absl::StrCat(*directory, "/initramfs.cpio");
  ASSERT_THAT(dcfs::script_test::WriteFile(initramfs, archive),
              ::absl_testing::IsOk());

  // run-qemu.sh's machine under TCG (the executors have no KVM): the legacy
  // timers are on because TCG has no clock to calibrate against.
  std::vector<std::string> args = {
      "-M",
      "microvm,x-option-roms=off,pit=on,pic=on,rtc=on,isa-serial=on,acpi=off",
      "-bios",
      PathFromEnv("QEMU_BOOT_QBOOT"),
      "-nodefaults",
      "-no-user-config",
      "-nographic",
      "-no-reboot",
      "-serial",
      "stdio",
      "-accel",
      "tcg",
      "-cpu",
      "max",
      "-m",
      absl::StrCat(kMemoryMiB),
      "-smp",
      "1",
      "-kernel",
      PathFromEnv("QEMU_BOOT_KERNEL"),
      "-initrd",
      initramfs,
      "-append",
      "console=ttyS0 reboot=t panic=-1 loglevel=3 rdinit=/init"};
  absl::Time start = absl::Now();
  absl::StatusOr<dcfs::script_test::Outcome> outcome =
      dcfs::script_test::RunScript(PathFromEnv("QEMU_BOOT_QEMU"), args);
  absl::Duration boot = absl::Now() - start;
  ASSERT_THAT(outcome, ::absl_testing::IsOk());
  absl::StatusOr<std::string> kernel =
      dcfs::script_test::ReadFile(PathFromEnv("QEMU_BOOT_KERNEL"));
  ASSERT_THAT(kernel, ::absl_testing::IsOk());
  absl::PrintF(
      "QEMU-BOOT-REPORT release %s: boot %s under TCG, bzImage %d "
      "bytes\n",
      dcfs::script_test::Env("QEMU_BOOT_RELEASE"), absl::FormatDuration(boot),
      kernel->size());

  EXPECT_THAT(
      outcome->output,
      HasSubstr(absl::StrCat("QEMU-BOOT-RELEASE [",
                             dcfs::script_test::Env("QEMU_BOOT_RELEASE"), "]")))
      << outcome->output;
  EXPECT_THAT(outcome->output, HasSubstr("QEMU-BOOT-BTF [present]"))
      << outcome->output;
  EXPECT_THAT(outcome->output, HasSubstr("QEMU-BOOT-USERSPACE"))
      << outcome->output;
}

}  // namespace
