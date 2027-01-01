// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The fixture of nfs_backing_test.cc (UML) and nfs_backing_qemu_test.cc: the
// test's second disk over an export of the guest's own knfsd, and a client's
// NFSv4.2 mount of it. Each of the two declares its NfsBackingTest on it.
#ifndef TEST_QEMU_GUEST_NFS_BACKING_FIXTURE_H_
#define TEST_QEMU_GUEST_NFS_BACKING_FIXTURE_H_

#include <sys/mount.h>  // IWYU pragma: keep (the mount's flags)

#include <cerrno>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {

inline constexpr std::string_view kExport = "/exp";
inline constexpr std::string_view kMovedExport = "/exp2";
inline constexpr std::string_view kOptions = "no_subtree_check,no_root_squash";
inline constexpr std::string_view kText = "of the file a.txt";

inline absl::Status MakeDirectoryIfAbsent(const std::string &path) {
  return OkIfErrno(Mkdir(path), EEXIST);
}

class NfsBackingFixture : public testing::Test {
 public:
  ~NfsBackingFixture() override;
  NfsBackingFixture(const NfsBackingFixture &) = delete;
  NfsBackingFixture &operator=(const NfsBackingFixture &) = delete;
  NfsBackingFixture(NfsBackingFixture &&) = delete;
  NfsBackingFixture &operator=(NfsBackingFixture &&) = delete;

 protected:
  static void SetUpTestSuite() {
    absl::StatusOr<std::unique_ptr<NfsStack>> stack = NfsStack::Start();
    ASSERT_THAT(stack, ::absl_testing::IsOk());
    Stack() = *std::move(stack);
  }
  static void TearDownTestSuite() { Stack().reset(); }

  // `device`: the test's second disk, which the case mounts and exports.
  explicit NfsBackingFixture(std::string_view device) : device_(device) {}

  static std::unique_ptr<NfsStack> absl_nullable &Stack() {
    static absl::NoDestructor<std::unique_ptr<NfsStack>> stack;
    return *stack;
  }

  // The disk mounted at the first export's path in the image, with a file and a
  // directory, exported with fsid=1, and a client's mount of it.
  void SetUp() override {
    ASSERT_NE(Stack(), nullptr);
    ASSERT_THAT(MountDisk(kExport), ::absl_testing::IsOk());
    ASSERT_THAT(WriteFile(OnServer("/a.txt"), kText), ::absl_testing::IsOk());
    ASSERT_THAT(MakeDirectoryIfAbsent(OnServer("/d")), ::absl_testing::IsOk());
    ASSERT_THAT(Export(kExport, ",fsid=1"), ::absl_testing::IsOk());
    ASSERT_OK_AND_ASSIGN(nfs_, MountNfs(kExport));
  }

  void TearDown() override {
    for (const std::string &mount : mounts_) {
      EXPECT_THAT(InDebian({"/bin/umount", "-f", mount}),
                  ::absl_testing::IsOk());
    }
    EXPECT_THAT(TakeDiskOut(), ::absl_testing::IsOk());
    EXPECT_THAT(Stack()->StartNfsdThreads(), ::absl_testing::IsOk());
  }

  static absl::Status Export(std::string_view path, std::string_view extra) {
    return InDebian({"/usr/sbin/exportfs", "-o",
                     absl::StrCat("rw,sync,", kOptions, extra),
                     absl::StrCat("127.0.0.1:", path)});
  }

  static absl::Status UnexportAll() {
    return InDebian({"/usr/sbin/exportfs", "-ua"});
  }

  std::string OnServer(std::string_view name) const {
    return absl::StrCat(Outside(at_), name);
  }

  absl::StatusOr<std::string> MountNfs(std::string_view path) {
    std::string inside = absl::StrCat("/nfs/", mounts_.size());
    RETURN_IF_ERROR(MakeDirectoryIfAbsent(Outside(inside)));
    RETURN_IF_ERROR(InDebian(Command(
        "/bin/mount",
        NfsMountArgs(NfsClientVersion::kV42, absl::StrCat("127.0.0.1:", path),
                     inside, "hard"))));
    mounts_.push_back(inside);
    return Outside(inside);
  }

  absl::Status MountDisk(std::string_view at) {
    RETURN_IF_ERROR(MakeDirectoryIfAbsent(Outside(at)));
    RETURN_IF_ERROR(BackingMount(std::string(device_).c_str(), Outside(at),
                                 "ext4", 0, nullptr));
    at_ = std::string(at);
    return absl::OkStatus();
  }

  // Unexports everything, stops nfsd, which holds what it served, and unmounts
  // the disk: the server then has nothing of it in memory.
  absl::Status TakeDiskOut() {
    RETURN_IF_ERROR(Stack()->StopNfsdThreads());
    RETURN_IF_ERROR(UnexportAll());
    return BackingUmount2(Outside(at_), 0);
  }

  std::string_view device_;
  std::string at_;   // the disk's mount point, in the image
  std::string nfs_;  // the client's first mount
  std::vector<std::string> mounts_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_NFS_BACKING_FIXTURE_H_
