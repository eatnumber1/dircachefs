// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Boots a QEMU guest kernel (qemu_kernel.bzl) the way test/qemu/scripts/
// run-qemu.sh boots a guest (microvm, virtio-mmio, qboot, TCG) with an
// initramfs of one static init, and checks what the guest reports: the
// kernel's exact release, that it has its BTF (the need kprobes), that each
// need it provides and a guest can check works, and that it reached userspace.
// It prints the time the boot took and the kernel's size as a report; no
// verdict depends on either (the only time limit is Bazel's).
#include <array>
#include <string>
#include <string_view>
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
#include "third_party/linux/qemu_boot_needs.h"
#include "tools/script_test.h"

namespace {

using ::dcfs::ScriptPathFromEnv;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// An executable file of an initramfs.
constexpr unsigned kExecutableFile = 0100755;

// Guest memory. The kernel turns transparent huge pages off by default below
// 512 MiB of RAM (mm/huge_memory.c:hugepage_init), whatever the choice in
// mm/Kconfig says, so the thp check, which reads the default the .config
// chose, needs a guest above that: 640 MiB leaves about 570 MiB.
constexpr int kMemoryMiB = 640;

// The needs of qemu/provides.txt that the guest has no runtime check for, each
// with why (qemu_boot_init.cc checks the others; a need added to provides.txt
// is checked there or exempt here, or this test fails). The options of an
// exempt need are still checked by the .config test of the kernel.
struct Exemption {
  std::string_view need;
  std::string_view reason;
};
constexpr std::array<Exemption, 14> kExemptions = {{
    {.need = "drop_caches_evicts_btrfs_metadata",
     .reason = "the fact is a read of btrfs metadata; this guest has no btrfs "
               "disk"},
    {.need = "ext4_acl",
     .reason = "the fact is a setxattr on an ext4 disk; this guest has none"},
    {.need = "ext4_security",
     .reason = "the fact is a setxattr on an ext4 disk; none here"},
    {.need = "kernel_min_6_18",
     .reason = "a version: QEMU-BOOT-RELEASE is checked against the pin"},
    {.need = "module_lockd",
     .reason = "the fact is an NFS mount, which needs a server"},
    {.need = "module_nfsd",
     .reason = "the fact is an NFS server's export, which needs a daemon"},
    {.need = "module_nfsv3",
     .reason = "the fact is an NFS mount, which needs a server"},
    {.need = "module_nfsv4",
     .reason = "the fact is an NFS mount, which needs a server"},
    {.need = "module_sd_mod",
     .reason = "the fact is a SCSI disk, which needs a controller"},
    {.need = "module_virtio_scsi",
     .reason = "the fact is a virtio-scsi controller; none here"},
    {.need = "nfs_server", .reason = "the fact is a running NFS server"},
    {.need = "no_nfs_client",
     .reason = "the fact is an absence, the NFS client's trace events "
               "missing, which nfs_stock_trace_no_client_test sees"},
    {.need = "quota", .reason = "the fact is quota on a formatted disk"},
    {.need = "systemd_image", .reason = "the fact is booting a systemd image"},
}};

TEST(QemuBootTest, TheKernelBootsToUserspaceWithTheReleaseOfItsPin) {
  absl::StatusOr<std::string> directory = dcfs::ScriptNewDirectory("boot");
  ASSERT_THAT(directory, ::absl_testing::IsOk());
  absl::StatusOr<std::string> init =
      dcfs::ScriptReadFile(ScriptPathFromEnv("QEMU_BOOT_INIT"));
  ASSERT_THAT(init, ::absl_testing::IsOk());
  std::string archive;
  dcfs::CpioAddEntry(&archive, "init", kExecutableFile, *init);
  dcfs::CpioAddTrailer(&archive);
  std::string initramfs = absl::StrCat(*directory, "/initramfs.cpio");
  ASSERT_THAT(dcfs::ScriptWriteFile(initramfs, archive),
              ::absl_testing::IsOk());

  // run-qemu.sh's machine under TCG (the executors have no KVM): the legacy
  // timers are on because TCG has no clock to calibrate against, and one
  // CPU of two possible (row F1578).
  std::vector<std::string> args = {
      "-M",
      "microvm,x-option-roms=off,pit=on,pic=on,rtc=on,isa-serial=on,acpi=off",
      "-bios",
      ScriptPathFromEnv("QEMU_BOOT_QBOOT"),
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
      "1,maxcpus=2",
      "-kernel",
      ScriptPathFromEnv("QEMU_BOOT_KERNEL"),
      "-initrd",
      initramfs,
      "-append",
      "console=ttyS0 reboot=t panic=-1 loglevel=3 rdinit=/init"};
  absl::Time start = absl::Now();
  absl::StatusOr<dcfs::ScriptOutcome> outcome =
      dcfs::RunScript(ScriptPathFromEnv("QEMU_BOOT_QEMU"), args);
  absl::Duration boot = absl::Now() - start;
  ASSERT_THAT(outcome, ::absl_testing::IsOk());
  absl::StatusOr<std::string> kernel =
      dcfs::ScriptReadFile(ScriptPathFromEnv("QEMU_BOOT_KERNEL"));
  ASSERT_THAT(kernel, ::absl_testing::IsOk());
  absl::PrintF(
      "QEMU-BOOT-REPORT release %s: boot %s under TCG, bzImage %d "
      "bytes\n",
      dcfs::ScriptEnv("QEMU_BOOT_RELEASE"), absl::FormatDuration(boot),
      kernel->size());

  EXPECT_THAT(outcome->output, HasSubstr(absl::StrCat(
                                   "QEMU-BOOT-RELEASE [",
                                   dcfs::ScriptEnv("QEMU_BOOT_RELEASE"), "]")))
      << outcome->output;
  EXPECT_THAT(outcome->output, HasSubstr("QEMU-BOOT-BTF [present]"))
      << outcome->output;
  // Each need the kernel provides works in the guest, not only in its .config
  // (qemu_boot_init.cc, kNeedChecks), and none is left unchecked and not
  // exempt.
  absl::StatusOr<std::string> provides =
      dcfs::ScriptReadFile(ScriptPathFromEnv("QEMU_BOOT_PROVIDES"));
  ASSERT_THAT(provides, ::absl_testing::IsOk());
  std::vector<std::string_view> exempt;
  exempt.reserve(kExemptions.size());
  for (const Exemption &exemption : kExemptions) {
    exempt.push_back(exemption.need);
  }
  EXPECT_THAT(dcfs::NeedProblems(outcome->output, *provides, exempt), IsEmpty())
      << outcome->output;
  EXPECT_THAT(outcome->output, HasSubstr("QEMU-BOOT-USERSPACE"))
      << outcome->output;
}

}  // namespace
