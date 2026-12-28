// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs does when nfsd asks its client to return delegations, as its own
// shrinker does: a read of nfsd-client's count queues the reaper, which
// sends CB_RECALL_ANY (fs/nfsd/nfs4state.c:nfsd4_state_shrinker_count,
// deleg_reaper), and the client's state manager returns every delegation no
// open holds (fs/nfs/delegation.c:nfs_expire_unused_delegation_types, Linux
// v6.12.122). The test waits on nfsd's list, no time: the guest's limit is the
// only bound. Why each step holds, what was seen on each kernel and the
// planted break: test/qemu/README.md, "The server's recall, asked for on
// purpose".
#include <fcntl.h>
#include <sys/resource.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/in_process_mount.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_cthon04.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"
#include "test/qemu/guest/nfsd_delegations.h"
#include "test/qemu/guest/spinup_actions.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// nfsd's longest lease (fs/nfsd/nfsctl.c:write_leasetime): its laundromat,
// which also runs the reaper, comes an hour into the guest's life.
constexpr int kLongestLease = 3600;
constexpr std::string_view kNfsdClientShrinker = "nfsd-client-";
constexpr std::string_view kNfsdShrinkers = "nfsd";
constexpr rlim_t kManyFiles = 65536;
constexpr int kSynced = 3;

std::string ClientsDir() { return Outside("/proc/fs/nfsd/clients"); }

class NfsRecallTest : public DcfsCthon04Test {
 protected:
  void SetUp() override {
    // dcfs holds a descriptor on each written file only if the soft limit is
    // past 16384 (DirCacheFS::DefaultMaxHeldFds).
    ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, {.rlim_cur = kManyFiles,
                                                    .rlim_max = kManyFiles}),
                IsOk());
    ASSERT_THAT(EnterDebian(), IsOk());
    ASSERT_THAT(StartServer(NfsVersion::kV4, kLongestLease), IsOk());
    ASSERT_THAT(NoteRecalls(), IsOk());
    // A file only read, made on the server before the client mounts, whose
    // delegation of the root it would recall.
    ASSERT_THAT(WriteFile(OnServer("r"), "read only"), IsOk());
    ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                          "rw,fsid=0,no_subtree_check,no_root_squash",
                          absl::StrCat("127.0.0.1:", kSrc)}),
                IsOk());
    ASSERT_THAT(
        InDebian(Command("/bin/mount", NfsMountArgs(NfsClientVersion::kV42,
                                                    "127.0.0.1:/", kNfs))),
        IsOk());
    ASSERT_OK_AND_ASSIGN(
        mount_,
        InProcessMount::Start(Outside(kNfs), Outside(kMnt), "/cache/dcfs.db"));
  }
  void TearDown() override {
    opened_.clear();
    if (mount_ != nullptr) EXPECT_THAT(mount_->Stop(), IsOk());
    DcfsCthon04Test::TearDown();
  }
  static std::string Through(std::string_view name) {
    return absl::StrCat(Outside(kMnt), "/", name);
  }
  static std::string OnServer(std::string_view name) {
    return absl::StrCat(Outside(kSrc), "/", name);
  }
  static std::string OnClient(std::string_view name) {
    return absl::StrCat(Outside(kNfs), "/", name);
  }

  // The export's inode number of `name`, as nfsd lists it.
  static absl::StatusOr<uint64_t> InodeOf(std::string_view name) {
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, OnServer(name), 0));
    return st.st_ino;
  }

  // The inode numbers nfsd lists a delegation of.
  static absl::StatusOr<absl::btree_set<uint64_t>> Listed() {
    ASSIGN_OR_RETURN(std::vector<Delegation> delegations,
                     ListDelegationsButRoot(ClientsDir(), Outside(kSrc)));
    absl::btree_set<uint64_t> listed;
    for (const Delegation &d : delegations) listed.insert(d.inode);
    return listed;
  }

  static absl::StatusOr<bool> AnyListed(const absl::btree_set<uint64_t> &of) {
    ASSIGN_OR_RETURN(absl::btree_set<uint64_t> listed, Listed());
    bool any = false;
    for (uint64_t inode : of) any = any || listed.contains(inode);
    return any;
  }

  // Ends when nfsd lists none of `gone`: reads its list again and again. No
  // time decides it; the guest's limit ends a wait that never ends.
  static absl::Status AwaitNoneListed(const absl::btree_set<uint64_t> &gone) {
    while (true) {
      ASSIGN_OR_RETURN(bool any, AnyListed(gone));
      if (!any) return absl::OkStatus();
      std::this_thread::yield();
    }
  }

  // Asks for the recall until nfsd lists none of `gone`. Each pass reads the
  // count of nfsd's client shrinker, which queues the reaper, and the reaper
  // may pass the client over: within 5 s of the guest's boot or of the last
  // recall (cl_ra_time), and while the callback channel is not up
  // (fs/nfsd/nfs4state.c:deleg_reaper, Linux v6.12.122, v6.18.68 and v7.3.9).
  // Asked once, the wait could never end; asked again, one is taken.
  static absl::Status RecallUntilNoneListed(
      const absl::btree_set<uint64_t> &gone) {
    while (true) {
      RETURN_IF_ERROR(ReadShrinkerCount(kNfsdClientShrinker).status());
      ASSIGN_OR_RETURN(bool any, AnyListed(gone));
      if (!any) return absl::OkStatus();
      std::this_thread::yield();
    }
  }

  // A file written through dcfs and closed; `synced` ends it with an fsync.
  static absl::Status Write(std::string_view name, bool synced, int flags = 0) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(DirFd::kCwd, Through(name),
                                   O_CREAT | O_RDWR | flags, 0644));
    ASSIGN_OR_RETURN(
        size_t wrote,
        BackingWrite(fd, "written", std::string_view("written").size()));
    if (wrote != std::string_view("written").size()) {
      return InternalErrorBuilder() << "short write";
    }
    return synced ? BackingFsync(fd) : absl::OkStatus();
  }

  static std::string ModifiedAt(const std::string &path) {
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::kCwd, path);
    if (!st.ok()) return st.status().ToString();
    return absl::StrFormat("%d.%09d", st->st_mtim.tv_sec, st->st_mtim.tv_nsec);
  }

  // What the client's own mount and dcfs say of `name`.
  static std::string Stat(const std::string &path) {
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
    if (!st.ok()) return st.status().ToString();
    return absl::StrFormat("size=%d nlink=%d mode=%o", st->st_size,
                           st->st_nlink, st->st_mode);
  }

  // Has nfsd recall the delegation of the file "r", and uses the file.
  static void ExpectUseWithoutADelegation();

  absl_nullable std::unique_ptr<InProcessMount> mount_;
  std::vector<FileDescriptor> opened_;
};

// The server's own open of a file for writing recalls the delegation, and while
// it lasts nfsd gives no other (fs/nfsd/nfs4state.c:nfsd4_check_conflicting_
// opens). dcfs has no use for one: it opens the file as before, and what it
// says and writes is what the client's mount does.
void NfsRecallTest::ExpectUseWithoutADelegation() {
  ASSERT_OK_AND_ASSIGN(uint64_t inode, InodeOf("r"));
  ASSERT_THAT(BackingOpenat(DirFd::kCwd, Through("r"), O_RDWR), IsOk());
  ASSERT_THAT(NoRecallYet(), IsOk());
  ASSERT_THAT(AnyListed({inode}), IsOkAndHolds(true));
  // Waits for the return of the delegation.
  ASSERT_OK_AND_ASSIGN(FileDescriptor at_server,
                       BackingOpenat(DirFd::kCwd, OnServer("r"), O_WRONLY));
  EXPECT_THAT(NoRecallYet(), StatusIs(absl::StatusCode::kFailedPrecondition));
  // That open may go on before nfsd's list is without the delegation: its lease
  // ends first, then the entry (fs/nfsd/nfs4state.c:destroy_unhashed_deleg,
  // Linux v7.3.9).
  ASSERT_THAT(AwaitNoneListed({inode}), IsOk());

  ASSERT_THAT(WriteFile(Through("r"), "written again"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor open_file,
                       BackingOpenat(DirFd::kCwd, Through("r"), O_RDWR));
  EXPECT_THAT(AnyListed({inode}), IsOkAndHolds(false));
  EXPECT_EQ(Stat(Through("r")), Stat(OnClient("r")));
  EXPECT_THAT(ReadFileToString(Through("r")), IsOkAndHolds("written again"));
  EXPECT_THAT(ReadFileToString(OnServer("r")), IsOkAndHolds("written again"));
}

TEST_F(NfsRecallTest, DcfsGivesAndTakesAsTheClientDoesAfterARecall) {
  // Written, synced and closed: dcfs holds an O_PATH descriptor on each until
  // its FORGET, which is no open state on the client.
  std::vector<std::string> synced;
  for (int i = 0; i < kSynced; ++i) {
    synced.push_back(absl::StrCat("s", i));
    ASSERT_THAT(Write(synced.back(), /*synced=*/true), IsOk());
  }
  // Written and closed, never synced by us.
  ASSERT_THAT(Write("u", /*synced=*/false), IsOk());
  // One that the program wanted new (row F3217).
  ASSERT_THAT(Write("e", /*synced=*/false, O_EXCL), IsOk());
  std::string made_at = ModifiedAt(Through("e"));
  // Opened through dcfs, written, and kept open, not synced: the open state
  // on the client that holds its delegation.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor open_file,
      BackingOpenat(DirFd::kCwd, Through("o"), O_CREAT | O_RDWR, 0644));
  ASSERT_THAT(BackingWrite(open_file, "still open", 10).status(), IsOk());
  opened_.push_back(std::move(open_file));
  // Opened for reading only.
  ASSERT_OK_AND_ASSIGN(FileDescriptor read_file,
                       BackingOpenat(DirFd::kCwd, Through("r"), O_RDONLY));
  opened_.push_back(std::move(read_file));

  // The precondition: nfsd lists the written files. A test that finds none
  // proves nothing.
  ASSERT_OK_AND_ASSIGN(absl::btree_set<uint64_t> before, Listed());
  absl::btree_set<uint64_t> recalled;
  for (const std::string &name : synced) {
    ASSERT_OK_AND_ASSIGN(uint64_t inode, InodeOf(name));
    recalled.insert(inode);
  }
  ASSERT_OK_AND_ASSIGN(uint64_t unsynced, InodeOf("u"));
  recalled.insert(unsynced);
  ASSERT_OK_AND_ASSIGN(uint64_t exclusive, InodeOf("e"));
  recalled.insert(exclusive);
  ASSERT_OK_AND_ASSIGN(uint64_t open_inode, InodeOf("o"));
  ASSERT_OK_AND_ASSIGN(uint64_t read_inode, InodeOf("r"));
  for (uint64_t inode : recalled) {
    ASSERT_TRUE(before.contains(inode))
        << "nfsd lists no delegation of " << inode;
  }
  ASSERT_TRUE(before.contains(open_inode))
      << "nfsd lists none of the open file";
  absl::PrintF("RECALL-BEFORE listed %zu: open file %s, read file %s\n",
               before.size(), before.contains(open_inode) ? "yes" : "no",
               before.contains(read_inode) ? "yes" : "no");

  ASSERT_THAT(RecallUntilNoneListed(recalled), IsOk());
  ASSERT_OK_AND_ASSIGN(absl::btree_set<uint64_t> after, Listed());
  absl::PrintF("RECALL-AFTER listed %zu: open file %s, read file %s\n",
               after.size(), after.contains(open_inode) ? "yes" : "no",
               after.contains(read_inode) ? "yes" : "no");
  EXPECT_TRUE(after.contains(open_inode));

  // The return of its delegation leaves the time of the write.
  EXPECT_EQ(ModifiedAt(OnServer("e")), made_at);
  EXPECT_EQ(ModifiedAt(Through("e")), made_at);

  // What dcfs says is what the client's own mount says, and what is written
  // through dcfs is what it reads.
  for (std::string_view name : {"s0", "s1", "s2", "u", "e", "o", "r"}) {
    EXPECT_EQ(Stat(Through(name)), Stat(OnClient(name))) << name;
  }
  ASSERT_OK_AND_ASSIGN(std::string unsynced_text,
                       ReadFileToString(Through("u")));
  EXPECT_EQ(unsynced_text, "written");
  ASSERT_THAT(WriteFile(Through("s0"), "again"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string again, ReadFileToString(Through("s0")));
  EXPECT_EQ(again, "again");

  // The next forget releases every descriptor, and nfsd lists nothing.
  opened_.clear();
  ASSERT_THAT(AwaitNoneListed({open_inode, read_inode}), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor dir,
        BackingOpenat(DirFd::kCwd, Outside(kNfs), O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(BackingSyncfs(dir), IsOk());
  }
  ASSERT_THAT(DropAllBut(kNfsdShrinkers, kNfsdClientShrinker), IsOk());
  mount_->AwaitNoLookups();
  mount_->AwaitIdle();
  ASSERT_THAT(DropAllBut(kNfsdShrinkers, kNfsdClientShrinker), IsOk());
  ASSERT_OK_AND_ASSIGN(absl::btree_set<uint64_t> held,
                       RegularFilesHeld(Outside(kNfs)));
  EXPECT_THAT(held, ::testing::IsEmpty());
  ASSERT_OK_AND_ASSIGN(absl::btree_set<uint64_t> left, Listed());
  EXPECT_THAT(left, ::testing::IsEmpty());
  // The data of every file is on the export.
  for (std::string_view name : {"s1", "s2", "u"}) {
    ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(OnServer(name)));
    EXPECT_EQ(text, "written") << name;
  }
  ASSERT_OK_AND_ASSIGN(std::string s0, ReadFileToString(OnServer("s0")));
  EXPECT_EQ(s0, "again");
  ASSERT_OK_AND_ASSIGN(std::string o, ReadFileToString(OnServer("o")));
  EXPECT_EQ(o, "still open");

  // After all else, as nothing may be recalled before.
  ExpectUseWithoutADelegation();
}

}  // namespace
}  // namespace dcfs
