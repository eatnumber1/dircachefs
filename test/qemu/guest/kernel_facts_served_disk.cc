// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/kernel_facts_served_disk.h"

#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)

#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr int kFsid = 100;
constexpr std::string_view kExport = "/disk";
constexpr std::string_view kMount = "/nfs/disk";

// Suite-wide state, never destroyed: the process ends with the guest.
absl::Status &SuiteStatus() {
  static absl::NoDestructor<absl::Status> status(absl::OkStatus());
  return *status;
}
std::unique_ptr<NfsStack> &StackPointer() {
  static absl::NoDestructor<std::unique_ptr<NfsStack>> stack;
  return *stack;
}

}  // namespace

void ServedDiskTest::SetUpTestSuite() {
  absl::StatusOr<std::unique_ptr<NfsStack>> stack = NfsStack::Start();
  SuiteStatus() = stack.status();
  if (stack.ok()) StackPointer() = *std::move(stack);
}

void ServedDiskTest::TearDownTestSuite() { StackPointer().reset(); }

void ServedDiskTest::SetUp() { ASSERT_THAT(SuiteStatus(), IsOk()); }

void ServedDiskTest::ServeDevice(const std::string &device,
                                 const std::string &fstype) {
  ASSERT_THAT(Mkdir(Server()), IsOk());
  ASSERT_THAT(
      BackingMount(device.c_str(), Server(), fstype.c_str(), 0, nullptr),
      IsOk());
  ASSERT_NO_FATAL_FAILURE(Serve());
}

void ServedDiskTest::ServeTestDisk() {
  ASSERT_THAT(Mkdir(Server()), IsOk());
  ASSERT_THAT(
      BackingMount(Outside(kSrc).c_str(), Server(), nullptr, MS_BIND, nullptr),
      IsOk());
  ASSERT_NO_FATAL_FAILURE(Serve());
}

void ServedDiskTest::Serve() {
  disk_mounted_ = true;
  ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                        absl::StrCat("rw,sync,no_subtree_check,",
                                     "no_root_squash,fsid=", kFsid),
                        absl::StrCat("127.0.0.1:", kExport)}),
              IsOk());
  ASSERT_THAT(Mkdir(Client()), IsOk());
  ASSERT_THAT(InDebian(Command("/bin/mount",
                               NfsMountArgs(NfsClientVersion::kV42,
                                            absl::StrCat("127.0.0.1:", kExport),
                                            kMount, ""))),
              IsOk());
  client_mounted_ = true;
}

void ServedDiskTest::TearDown() {
  if (client_mounted_) {
    EXPECT_THAT(InDebian({"/bin/umount", "-f", std::string(kMount)}), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, Client(), AT_REMOVEDIR), IsOk());
  }
  if (disk_mounted_) {
    EXPECT_THAT(InDebian({"/usr/sbin/exportfs", "-u",
                          absl::StrCat("127.0.0.1:", kExport)}),
                IsOk());
    EXPECT_THAT(InDebian({"/usr/sbin/exportfs", "-f"}), IsOk());
    // Detached: nfsd keeps references to what it served, as cthon04_test.h's
    // StopNfsd says.
    EXPECT_THAT(BackingUmount2(Server(), MNT_DETACH), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, Server(), AT_REMOVEDIR), IsOk());
  }
}

std::string ServedDiskTest::Server() { return Outside(kExport); }

std::string ServedDiskTest::Client() { return Outside(kMount); }

}  // namespace dcfs
