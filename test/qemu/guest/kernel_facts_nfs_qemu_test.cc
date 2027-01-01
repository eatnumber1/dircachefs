// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The facts of the NFS client (kernel_facts_nfs_test.cc says how they are
// measured) that stay on a QEMU guest (russ, 2026-12-30: all but these three
// go to UML).
#include <fcntl.h>
#include <linux/fs.h>
// POSIX's SIGKILL, which <csignal> does not provide to misc-include-cleaner.
#include <signal.h>  // NOLINT(modernize-deprecated-headers)

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_booted_client.h"
#include "test/qemu/guest/nfs_facts_fixture.h"
#include "test/qemu/guest/nfs_server.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

const ::testing::Environment *const kNfsStackEnvironment =
    ::testing::AddGlobalTestEnvironment(new NfsStackEnvironment());

// M6 where the version changes the answer: NFSv4.1 (the same sessions and open
// by handle as 4.2) and NFSv3 (no open state on the server: its file has
// nothing that keeps it).
TEST_F(NfsFactsTest, AnUnlinkBesideANamelessDentryOnOtherVersions) {
  for (const auto &[version, protocol, options, open_keeps_file] :
       {std::tuple<std::string_view, NfsClientVersion, std::string_view, bool>{
            "v4_1", NfsClientVersion::kV41, "", true},
        {"v3", NfsClientVersion::kV3, "nolock", false}}) {
    std::vector<Held> held;
    held.push_back(
        {.name = absl::StrCat(version, "path"), .flags = O_PATH, .fd = {}});
    held.push_back(
        {.name = absl::StrCat(version, "open"), .flags = O_RDONLY, .fd = {}});
    ASSERT_OK_AND_ASSIGN(
        std::string nfs,
        OpenByHandleWithNothingCached(protocol, options, version, held));
    for (Held &h : held) {
      SCOPED_TRACE(NeedFor(h.flags));
      ASSERT_THAT(UnlinkBesideNamelessDentry(nfs, version, h), IsOk());
    }
    for (const Held &h : held) {
      SCOPED_TRACE(NeedFor(h.flags));
      PinHeldAfterUnlink(h, version, "before_restart",
                         h.flags != O_PATH && open_keeps_file);
    }
  }
}

// A program killed in its unlink of a file it has open leaves no .nfs name.
// The client queues the REMOVE of that name before it renames the file to it
// (fs/nfs/unlink.c:nfs_sillyrename), and only the program's wait for the RENAME
// ends with the signal: the RENAME is done, and the REMOVE follows it. The
// server's disk is frozen meanwhile, so the RENAME cannot have ended.
TEST_F(NfsFactsTest, AProgramKilledInItsUnlinkLeavesNoDotNfsName) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  // The server's own files, held by an O_PATH: no delegation to give back.
  std::string at_server = absl::StrCat(ServerDir(), "/killed");
  ASSERT_THAT(MakeFiles(at_server, {"f", "keep"}), IsOk());
  std::string dir = absl::StrCat(nfs, "/killed");
  std::string path = absl::StrCat(dir, "/f");
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::Cwd(), path, O_PATH));

  static constexpr std::string_view kOperations = "nfsd_operations";
  ASSERT_THAT(NewInstance(kOperations), IsOk());
  TraceLines done;
  absl::Cleanup untrace = [&done] {
    done.Close();
    RemoveInstance(kOperations);
  };
  ASSERT_THAT(done.Open(kOperations), IsOk());
  // An event for each operation of a COMPOUND that nfsd has done.
  ASSERT_THAT(
      Write(TracefsPath(kOperations, "events/nfsd/nfsd_compound_status/enable"),
            "1"),
      IsOk());

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor server_disk,
      BackingOpenat(DirFd::Cwd(), TestTmp(), O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingIoctl<FIFREEZE>(server_disk, 0), IsOk());
  bool frozen = true;
  absl::Cleanup thaw = [&] {
    if (frozen) EXPECT_THAT(BackingIoctl<FITHAW>(server_disk, 0), IsOk());
  };
  {
    // Killed and waited for at the end of the block.
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Background> program,
                         Background::Fork(
                             [&path] {
                               LogIfFailed(
                                   BackingUnlinkat(DirFd::Cwd(), path, 0),
                                   "the case: no RENAME will be sent");
                             },
                             "the unlinking program", SIGKILL));
    ASSERT_THAT(held.Close(), IsOk());
    // An operation before the RENAME, in one COMPOUND with it.
    ASSERT_THAT(done.NextWith({"OP_SAVEFH"}), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::string before, Listing(at_server));
  Pin("killed_in_unlink.at_the_kill", before, "f,keep");
  ASSERT_THAT(BackingIoctl<FITHAW>(server_disk, 0), IsOk());
  frozen = false;
  ASSERT_THAT(done.NextWith({"OP_REMOVE"}), IsOk());
  ASSERT_THAT(Settle(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string after, Listing(at_server));
  Pin("killed_in_unlink.in_the_end", after, "keep");
}

// The change of a program that was killed is done before its machine, booted
// again, has a session, so nothing the machine reads then is from before it.
// The server says NFS4ERR_DELAY to the new client's CREATE_SESSION while a call
// of the old one's is being done (fs/nfsd/nfs4state.c:nfsd4_create_session,
// mark_client_expired_locked, cl_rpc_users), and refuses the old one's calls
// afterwards, whose session has gone. The disk is frozen, as above.
TEST_F(NfsFactsTest, ABootedClientWaitsForTheOldOnesCalls) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string at_server = absl::StrCat(ServerDir(), "/d");
  ASSERT_THAT(MakeFiles(at_server, {"old"}), IsOk());
  std::string dir = absl::StrCat(nfs, "/d");
  ASSERT_THAT(Fresh(absl::StrCat(dir, "/old")), IsOk());

  static constexpr std::string_view kOperations = "nfsd_booted";
  ASSERT_THAT(NewInstance(kOperations), IsOk());
  TraceLines done;
  absl::Cleanup untrace = [&done] {
    done.Close();
    RemoveInstance(kOperations);
  };
  ASSERT_THAT(done.Open(kOperations), IsOk());
  ASSERT_THAT(
      Write(TracefsPath(kOperations, "events/nfsd/nfsd_compound_status/enable"),
            "1"),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor server_disk,
      BackingOpenat(DirFd::Cwd(), TestTmp(), O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingIoctl<FIFREEZE>(server_disk, 0), IsOk());
  bool frozen = true;
  absl::Cleanup thaw = [&] {
    if (frozen) EXPECT_THAT(BackingIoctl<FITHAW>(server_disk, 0), IsOk());
  };
  {
    // Killed and waited for at the end of the block.
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<Background> program,
        Background::Fork(
            [&dir] {
              LogIfFailed(
                  BackingRenameat2(DirFd::Cwd(), absl::StrCat(dir, "/old"),
                                   DirFd::Cwd(), absl::StrCat(dir, "/new"), 0),
                  "the case: no RENAME will be sent");
            },
            "the renaming program", SIGKILL));
    ASSERT_THAT(done.NextWith({"OP_SAVEFH"}), IsOk());
  }
  EXPECT_THAT(CreateSessionAfterABoot(), IsOkAndHolds(kNfs4ErrDelay));
  ASSERT_OK_AND_ASSIGN(std::string before, Listing(at_server));
  Pin("booted_client.while_it_waits", before, "old");

  ASSERT_THAT(BackingIoctl<FITHAW>(server_disk, 0), IsOk());
  frozen = false;
  uint32_t answer = kNfs4ErrDelay;
  while (answer == kNfs4ErrDelay) {
    ASSERT_OK_AND_ASSIGN(answer, CreateSessionAfterABoot());
  }
  EXPECT_EQ(answer, 0u);
  ASSERT_OK_AND_ASSIGN(std::string after, Listing(at_server));
  Pin("booted_client.once_it_has_a_session", after, "new");
}

}  // namespace
}  // namespace dcfs
