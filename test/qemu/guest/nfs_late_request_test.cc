// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A run of dcfs is killed while the server of its NFS source has a change of
// its yet to do. The next run tells of the names what the server says of them,
// before the change is done and after, although no request of its own brings
// the change. The server's disk is frozen meanwhile. Each run is a process of
// the test's, as the daemon refuses NFS as a source for now.
#include <fcntl.h>
#include <linux/fs.h>
// include-cleaner looks for SIGKILL in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers)
#include <signal.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_* macros)
#include <sys/socket.h>

#include <cerrno>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/in_process_mount.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_cthon04.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kOperations = "nfsd_late";

std::string Through(std::string_view name) {
  return absl::StrCat(Outside(kMnt), "/d/", name);
}

std::string OnServer(std::string_view name) {
  return absl::StrCat(Outside(kSrc), "/d/", name);
}

std::string OnClient(std::string_view name) {
  return absl::StrCat(Outside(kNfs), "/d/", name);
}

int ErrorOfStat(const std::string &path) {
  return StatusToErrno(BackingFstatat(DirFd::kCwd, path).status());
}

// Serves the mount until it is killed; `ready` hears once it is there.
[[noreturn]] void Serve(const FileDescriptor &ready) {
  absl::StatusOr<std::unique_ptr<InProcessMount>> mount =
      InProcessMount::Start(Outside(kNfs), Outside(kMnt), "/cache/dcfs.db");
  constexpr std::string_view kReady = "READY=1";
  absl::Status told =
      mount.ok() ? BackingWrite(ready, kReady.data(), kReady.size()).status()
                 : mount.status();
  if (!told.ok()) {
    LOG(ERROR) << "Serving: " << told;
    syscalls::_exit(1);
  }
  while (true) LogIfFailed(syscalls::pause(), "waiting for the kill");
}

// Ends as a daemon does that is killed, once destroyed.
absl::StatusOr<std::unique_ptr<Background> absl_nonnull> StartRun() {
  ASSIGN_OR_RETURN(auto ends, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSIGN_OR_RETURN(auto run, Background::Fork([&ends] { Serve(ends.second); },
                                              "the serving process", SIGKILL));
  RETURN_IF_ERROR(run->AwaitReady(ends.first));
  return run;
}

class NfsLateRequestTest : public DcfsCthon04Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(EnterDebian(), IsOk());
    ASSERT_THAT(Mkdir(OnServer("")), IsOk());
    ASSERT_THAT(WriteFile(OnServer("old"), "text"), IsOk());
    ASSERT_THAT(WriteFile(OnServer("other"), "text"), IsOk());
    ASSERT_THAT(StartServer(NfsVersion::kV4), IsOk());
    ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                          "rw,fsid=0,no_subtree_check,no_root_squash",
                          absl::StrCat("127.0.0.1:", kSrc)}),
                IsOk());
    // The client keeps no attributes, so what it says is the server's.
    ASSERT_THAT(
        InDebian(Command("/bin/mount",
                         NfsMountArgs(NfsClientVersion::kV42, "127.0.0.1:/",
                                      kNfs, "actimeo=0"))),
        IsOk());
    // An event for each operation of a COMPOUND that nfsd has done.
    ASSERT_THAT(NewInstance(kOperations), IsOk());
    ASSERT_THAT(done_.Open(kOperations), IsOk());
    ASSERT_THAT(Write(TracefsPath(kOperations,
                                  "events/nfsd/nfsd_compound_status/enable"),
                      "1"),
                IsOk());
    ASSERT_OK_AND_ASSIGN(server_disk_, BackingOpenat(DirFd::kCwd, TestTmp(),
                                                     O_RDONLY | O_DIRECTORY));
  }
  void TearDown() override {
    if (frozen_) EXPECT_THAT(Thaw(), IsOk());
    done_.Close();
    RemoveInstance(kOperations);
    DcfsCthon04Test::TearDown();
  }
  absl::Status Freeze() {
    RETURN_IF_ERROR(BackingIoctl<FIFREEZE>(server_disk_, 0).status());
    frozen_ = true;
    return absl::OkStatus();
  }
  absl::Status Thaw() {
    frozen_ = false;
    return BackingIoctl<FITHAW>(server_disk_, 0).status();
  }

  TraceLines done_;
  FileDescriptor server_disk_;
  bool frozen_ = false;
};

TEST_F(NfsLateRequestTest, TheNextRunSeesARenameThatTheServerDoesLater) {
  ASSERT_OK_AND_ASSIGN(auto run, StartRun());
  // The server says NFS4ERR_GRACE to a RENAME for a while after its start, so
  // the one that was done is waited for. All of the directory is known then.
  ASSERT_THAT(BackingRenameat2(DirFd::kCwd, Through("other"), DirFd::kCwd,
                               Through("known"), 0),
              IsOk());
  ASSERT_THAT(ListDirectory(Through("")),
              IsOkAndHolds(UnorderedElementsAre("known", "old")));
  ASSERT_THAT(done_.NextWith({"OP_RENAME", " status=0"}), IsOk());

  ASSERT_THAT(Freeze(), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        auto program,
        Background::Fork(
            [] {
              LogIfFailed(BackingRenameat2(DirFd::kCwd, Through("old"),
                                           DirFd::kCwd, Through("new"), 0),
                          "the case: its daemon is killed");
            },
            "the renaming program", SIGKILL));
    // An operation before the RENAME, in one COMPOUND with it.
    ASSERT_THAT(done_.NextWith({"OP_SAVEFH"}), IsOk());
    run.reset();
  }
  ASSERT_THAT(BackingUmount2(Outside(kMnt), MNT_DETACH), IsOk());
  ASSERT_OK_AND_ASSIGN(run, StartRun());
  EXPECT_THAT(ListDirectory(Through("")),
              IsOkAndHolds(UnorderedElementsAre("known", "old")));
  EXPECT_EQ(ErrorOfStat(Through("old")), 0);
  EXPECT_EQ(ErrorOfStat(Through("new")), ENOENT);

  ASSERT_THAT(Thaw(), IsOk());
  ASSERT_THAT(done_.NextWith({"OP_RENAME", " status=0"}), IsOk());
  ASSERT_THAT(ListDirectory(OnServer("")),
              IsOkAndHolds(UnorderedElementsAre("known", "new")));
  // Until the client has the answer to that RENAME, it goes on saying that
  // there is no "new", also to a stat that asks for the server's word. The
  // answer to a second change tells it that the directory is another one.
  ASSERT_THAT(WriteFile(OnClient("later"), "text"), IsOk());
  EXPECT_EQ(ErrorOfStat(Through("new")), 0);
  // What the client itself says: Linux 7.3's may go on finding the old name,
  // which it does not ask for while it has a delegation of the file
  // (fs/nfs/dir.c:nfs_do_lookup_revalidate, nfs_verifier_is_delegated).
  EXPECT_EQ(ErrorOfStat(Through("old")), ErrorOfStat(OnClient("old")));
  EXPECT_THAT(ListDirectory(Through("")),
              IsOkAndHolds(UnorderedElementsAre("known", "new", "later")));
  run.reset();
  EXPECT_THAT(BackingUmount2(Outside(kMnt), MNT_DETACH), IsOk());
}

}  // namespace
}  // namespace dcfs
