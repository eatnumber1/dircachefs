// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who gets into the files of an NFS server that have ACLs, through dcfs
// and natively, on the client's own mount beside it. The server is the guest's
// knfsd over ext4. dcfs is served by a process that the test forks, as the
// daemon refuses NFS as a source for now.
#include <endian.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/falloc.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <linux/stat.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/in_process_mount.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_cthon04.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"
#include "test/qemu/guest/nfsd_delegations.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr uid_t kOwner = 1000;
constexpr gid_t kOwningGroup = 2000;
constexpr uid_t kListed = 3000;
constexpr gid_t kListedGroup = 5000;
constexpr gid_t kNoGroup = 6000;
constexpr uint32_t kNoId = static_cast<uint32_t>(ACL_UNDEFINED_ID);
constexpr mode_t kModeBits = 07777;

constexpr uid_t kMember = 4000;
constexpr uid_t kListedMember = 4001;
constexpr uid_t kTwiceMember = 4002;
constexpr uid_t kOther = 4003;
constexpr uid_t kLateMember = 4004;
// In kOwningGroup on this machine alone.
constexpr uid_t kMemberHere = 4005;
// AUTH_SYS sends sixteen groups (RFC 5531, 8.1), the first of the sorted ones:
// the last of these seventeen is not among them.
constexpr gid_t kFirstOfMany = 100;
constexpr int kSentGroups = 16;
constexpr gid_t kLateGroup = kFirstOfMany + kSentGroups;
constexpr size_t kXattrRoom = 1024;

using List = std::vector<struct posix_acl_xattr_entry>;

// An entry of a POSIX ACL.
struct posix_acl_xattr_entry Entry(int tag, int permissions,
                                   uint32_t id = kNoId) {
  return {.e_tag = htole16(static_cast<uint16_t>(tag)),
          .e_perm = htole16(static_cast<uint16_t>(permissions)),
          .e_id = htole32(id)};
}

// Sets the ACL of `path`.
absl::Status SetList(std::string_view path, const List &entries) {
  struct posix_acl_xattr_header header = {.a_version =
                                              htole32(POSIX_ACL_XATTR_VERSION)};
  std::string value(
      sizeof header + (entries.size() * sizeof(struct posix_acl_xattr_entry)),
      '\0');
  std::span<char> left(value);
  Store(left, header);
  left = left.subspan(sizeof header);
  for (const struct posix_acl_xattr_entry &entry : entries) {
    Store(left, entry);
    left = left.subspan(sizeof entry);
  }
  return BackingSetxattr(path, "system.posix_acl_access", BlobOf(value), 0);
}

struct Asker {
  std::string_view name;
  Identity who;
};

std::vector<Asker> Askers() {
  auto asker = [](std::string_view name, uid_t uid, gid_t gid,
                  std::vector<gid_t> groups = {}) {
    return Asker{.name = name,
                 .who = {.uid = uid, .gid = gid, .groups = std::move(groups)}};
  };
  std::vector<gid_t> many(kSentGroups + 1);
  absl::c_iota(many, kFirstOfMany);
  return {asker("root", 0, 0),
          asker("late_member", kLateMember, kNoGroup, many),
          asker("owner", kOwner, kNoGroup),
          asker("listed", kListed, kNoGroup),
          asker("member", kMember, kOwningGroup),
          asker("listed_group", kListedMember, kListedGroup),
          asker("both_groups", kTwiceMember, kNoGroup,
                {kOwningGroup, kListedGroup}),
          asker("member_here", kMemberHere, kNoGroup, {kOwningGroup}),
          asker("other", kOther, kNoGroup)};
}

// "ok", or the errno's name.
std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  absl::StatusOr<int> error = GetErrnoFromStatus(status);
  return error.ok() ? ErrnoToErrorName(*error) : status.ToString();
}

// What a child of InChild answered, or why there was none.
std::string Told(absl::StatusOr<std::string> child) {
  if (!child.ok()) return child.status().ToString();
  return *std::move(child);
}

// How `who` fares with `path`: to read it, to open it for writing, to give it
// the length that it has, and to run it.
std::string Fares(const Identity &who, const std::string &path) {
  return Told(InChild(
      [&]() -> absl::StatusOr<std::string> {
        absl::Status read = [&]() -> absl::Status {
          ASSIGN_OR_RETURN(FileDescriptor fd,
                           BackingOpenat(DirFd::kCwd, path, O_RDONLY));
          char byte = 0;
          return BackingPread(fd, &byte, 1, 0).status();
        }();
        absl::Status write =
            BackingOpenat(DirFd::kCwd, path, O_WRONLY).status();
        ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, path));
        absl::Status truncated = BackingTruncate(path, st.st_size);
        std::vector<std::string> argv = {"true"};
        ASSIGN_OR_RETURN(ProgramRun run,
                         RunProgram(path, argv, Capture::kNothing));
        return absl::StrCat("read=", Outcome(read), " write=", Outcome(write),
                            " truncate=", Outcome(truncated),
                            " run=", WEXITSTATUS(run.wait_status));
      },
      who));
}

// Whether one who fares as `through` is let do nothing that `native` refuses. A
// member of a group that this machine alone knows may be let do less: the
// kernel goes by what the group has, the server by what all others have.
bool IsNoMore(std::string_view through, std::string_view native) {
  std::vector<std::string_view> mine = absl::StrSplit(through, ' ');
  std::vector<std::string_view> its = absl::StrSplit(native, ' ');
  if (mine.size() != its.size()) return false;
  for (size_t i = 0; i < mine.size(); ++i) {
    if (mine[i] != its[i] && !mine[i].ends_with("=EACCES")) return false;
  }
  return true;
}

std::string ModeOf(const std::string &path) {
  absl::StatusOr<struct statx> stx =
      BackingStatx(DirFd::kCwd, path, AT_STATX_FORCE_SYNC, STATX_MODE);
  if (!stx.ok()) return Outcome(stx.status());
  return absl::StrFormat("%o", stx->stx_mode & kModeBits);
}

// Lets a program that `path` holds open raw sockets.
absl::Status SetCapability(std::string_view path) {
  vfs_cap_data capability = {};
  capability.magic_etc = VFS_CAP_REVISION_2;
  capability.data[0].permitted = 1U << CAP_NET_RAW;
  return BackingSetxattr(
      path, "security.capability",
      std::bit_cast<std::array<uint8_t, sizeof(capability)>>(capability), 0);
}

// The names of `path`'s xattrs, as listxattr(2) gives them.
std::string Names(const std::string &path) {
  std::string names(kXattrRoom, '\0');
  absl::StatusOr<size_t> size =
      BackingListxattr(path, names.data(), names.size());
  if (!size.ok()) return Outcome(size.status());
  names.resize(*size);
  return names;
}

// How many lines with `text` are logged in its lifetime, by any thread.
class LinesWith : public absl::LogSink {
 public:
  explicit LinesWith(std::string text) : text_(std::move(text)) {
    absl::AddLogSink(this);
  }
  ~LinesWith() override { absl::RemoveLogSink(this); }
  LinesWith(const LinesWith &) = delete;
  LinesWith &operator=(const LinesWith &) = delete;
  LinesWith(LinesWith &&) = delete;
  LinesWith &operator=(LinesWith &&) = delete;
  void Send(const absl::LogEntry &entry) override {
    if (absl::StrContains(entry.text_message(), text_)) ++count_;
  }
  int count() const { return count_; }

 private:
  const std::string text_;
  std::atomic<int> count_ = 0;
};

// A dcfs that a process of its own serves (InProcessMount, there). The test
// forks children that run its code (InChild), so it has one thread: such a
// child waits for ever for a lock that another thread held at the fork.
class ServedApart {
 public:
  static absl::StatusOr<std::unique_ptr<ServedApart>> Start(
      const std::string &source, const std::string &mountpoint,
      const std::string &cache_db) {
    ASSIGN_OR_RETURN(auto ends,
                     syscalls::socketpair(AF_UNIX, SOCK_SEQPACKET, 0));
    auto &[test, server] = ends;
    ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
    if (pid == 0) {
      // So that the read of a question ends with the test's process.
      if (test.Close().ok()) Serve(server, source, mountpoint, cache_db);
      syscalls::_exit(0);
    }
    // So that the read of an answer ends with the server's.
    RETURN_IF_ERROR(server.Close());
    std::unique_ptr<ServedApart> served(new ServedApart(std::move(test), pid));
    RETURN_IF_ERROR(served->AnsweredStatus());
    return served;
  }

  // The server unmounts and ends once nobody can ask it any more.
  ~ServedApart() {
    LogIfFailed(test_.Close(), "the end of the questions");
    LogIfFailed(syscalls::waitpid(pid_, nullptr, 0), "the server's end");
  }
  ServedApart(const ServedApart &) = delete;
  ServedApart &operator=(const ServedApart &) = delete;
  ServedApart(ServedApart &&) = delete;
  ServedApart &operator=(ServedApart &&) = delete;

  // How many lines dcfs logged since its start that name no_root_squash.
  absl::StatusOr<int> LinesAboutSquashing() {
    RETURN_IF_ERROR(Send(test_, kLines));
    ASSIGN_OR_RETURN(std::string answer, Receive(test_));
    int lines = 0;
    RET_CHECK(absl::SimpleAtoi(answer, &lines)) << answer;
    return lines;
  }

  // From the next LOOKUP of it on, the directory `name` of SOURCE's root is a
  // mountpoint (mountpoints=) with nothing mounted over it.
  absl::Status Cover(std::string_view name) {
    RETURN_IF_ERROR(Send(test_, absl::StrCat(kCover, name)));
    return AnsweredStatus();
  }

  // InProcessMount::Stop. The server ends then, so nothing can be asked after.
  absl::Status Stop() {
    RETURN_IF_ERROR(Send(test_, kStop));
    return AnsweredStatus();
  }

 private:
  static constexpr std::string_view kLines = "lines";
  static constexpr std::string_view kCover = "cover ";
  static constexpr std::string_view kStop = "stop";
  static constexpr std::string_view kOk = "ok";

  ServedApart(FileDescriptor test, pid_t pid)
      : test_(std::move(test)), pid_(pid) {}

  static absl::Status Send(const FileDescriptor &to, std::string_view message) {
    // A process that has ended is an error, not a SIGPIPE.
    return syscalls::send(to, message.data(), message.size(), MSG_NOSIGNAL)
        .status();
  }

  // The next message, or an empty one if the other process has ended.
  static absl::StatusOr<std::string> Receive(const FileDescriptor &from) {
    // Chosen: more than any status here has.
    constexpr size_t kRoom = 65536;
    std::string message(kRoom, '\0');
    ASSIGN_OR_RETURN(size_t size,
                     BackingRead(from, message.data(), message.size()));
    message.resize(size);
    return message;
  }

  // kOk, or what the error says.
  static std::string AnswerOf(const absl::Status &status) {
    return status.ok() ? std::string(kOk) : status.ToString();
  }

  absl::Status AnsweredStatus() {
    ASSIGN_OR_RETURN(std::string answer, Receive(test_));
    RET_CHECK(!answer.empty()) << "the process that serves dcfs has ended";
    if (answer == kOk) return absl::OkStatus();
    return InternalErrorBuilder() << "the process that serves dcfs: " << answer;
  }

  // In the server's process. A lost answer is one that the test misses.
  static void Serve(const FileDescriptor &server, const std::string &source,
                    const std::string &mountpoint,
                    const std::string &cache_db) {
    absl::StatusOr<std::unique_ptr<InProcessMount>> mount =
        InProcessMount::Start(source, mountpoint, cache_db);
    LinesWith named("no_root_squash");
    absl::Status sent = Send(server, AnswerOf(mount.status()));
    while (sent.ok() && mount.ok()) {
      absl::StatusOr<std::string> question = Receive(server);
      if (!question.ok() || question->empty()) return;
      if (*question == kStop) {
        LogIfFailed(Send(server, AnswerOf((*mount)->Stop())), "the answer");
        return;
      }
      std::string_view name = *question;
      if (absl::ConsumePrefix(&name, kCover)) {
        sent = Send(server, AnswerOf((*mount)->Between(
                                [name](Context &ctx, const Bookkeeping &) {
                                  ctx.mountpoints.names.emplace(name);
                                  return absl::OkStatus();
                                })));
        continue;
      }
      sent = Send(server, absl::StrCat(named.count()));
    }
  }

  FileDescriptor test_;
  const pid_t pid_;
};

class NfsAclTest : public DcfsCthon04Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(EnterDebian(), IsOk());
    server_ = absl::StrCat(Outside(kSrc), "/d");
    ASSERT_THAT(Mkdir(server_), IsOk());
    // The server looks up the groups of each user whom it knows itself
    // (mountd(8)): kMemberHere has none there.
    ASSERT_THAT(
        WriteFile(Outside("/etc/nfs.conf"), "[mountd]\nmanage-gids=1\n"),
        IsOk());
    ASSERT_THAT(
        WriteFile(Outside("/etc/group"),
                  absl::StrCat("owning:x:", kOwningGroup,
                               ":twice\nlisted:x:", kListedGroup, ":twice\n")),
        IsOk());
    ASSERT_THAT(StartServer(NfsVersion::kV4), IsOk());
    ASSERT_THAT(NoteRecalls(), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string users,
                         ReadFileToString(Outside("/etc/passwd")));
    ASSERT_THAT(
        WriteFile(Outside("/etc/passwd"),
                  absl::StrCat(users, "twice:x:", kTwiceMember, ":", kNoGroup,
                               "::/:/bin/sh\nhere:x:", kMemberHere, ":",
                               kNoGroup, "::/:/bin/sh\n")),
        IsOk());
    ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                          "rw,fsid=0,no_subtree_check,no_root_squash",
                          absl::StrCat("127.0.0.1:", kSrc)}),
                IsOk());
    ASSERT_THAT(
        InDebian(Command("/bin/mount", NfsMountArgs(NfsClientVersion::kV42,
                                                    "127.0.0.1:/", kNfs))),
        IsOk());
  }

  // Mounts dcfs, again with a new cache if it is mounted: what the server has
  // by then is what it finds.
  void MountDcfs() {
    if (mount_ != nullptr) ASSERT_THAT(mount_->Stop(), IsOk());
    // Before the next server is forked, which would hold this one's socket
    // open.
    mount_ = nullptr;
    ++mounts_;
    ASSERT_OK_AND_ASSIGN(
        mount_, ServedApart::Start(Outside(kNfs), Outside(kMnt),
                                   absl::StrCat("/cache/", mounts_, ".db")));
    // InChild's child has for ever each lock that another thread held at its
    // fork.
    ASSERT_THAT(ReadFileToString("/proc/self/status"),
                IsOkAndHolds(HasSubstr("\nThreads:\t1\n")));
  }
  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Stop(), IsOk());
    DcfsCthon04Test::TearDown();
  }

  std::string OnServer(std::string_view name) const {
    return absl::StrCat(server_, "/", name);
  }
  static std::string Natively(std::string_view name) {
    return absl::StrCat(Outside(kNfs), "/d/", name);
  }
  static std::string Through(std::string_view name) {
    return absl::StrCat(Outside(kMnt), "/d/", name);
  }

  // A file of kOwner's and kOwningGroup's on the server.
  absl::Status MakeFile(std::string_view name, mode_t mode,
                        const List &list = {}) {
    std::string path = OnServer(name);
    RETURN_IF_ERROR(WriteFile(path, "secret"));
    RETURN_IF_ERROR(
        BackingFchownat(DirFd::kCwd, path, kOwner, kOwningGroup, 0));
    RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, path, mode, 0));
    if (list.empty()) return absl::OkStatus();
    return SetList(path, list);
  }

  // Everybody fares through dcfs as natively with `name`, whose mode shows as
  // natively.
  static void ExpectTheSame(std::string_view name, std::string_view when = "") {
    EXPECT_EQ(ModeOf(Through(name)), ModeOf(Natively(name))) << name << when;
    // Natively first: dcfs may have the file open for writing a moment longer
    // than who wrote it, and nobody runs a file that is.
    std::vector<std::string> natively;
    for (const Asker &asker : Askers()) {
      natively.push_back(Fares(asker.who, Natively(name)));
      LOG(INFO) << "FACT " << name << when << " " << asker.name << ": "
                << natively.back();
    }
    auto native = natively.begin();
    for (const Asker &asker : Askers()) {
      SCOPED_TRACE(absl::StrCat(asker.name, " with ", name, when));
      std::string through = Fares(asker.who, Through(name));
      if (asker.who.uid == kMemberHere) {
        EXPECT_TRUE(IsNoMore(through, *native))
            << through << " and natively " << *native;
      } else {
        EXPECT_EQ(through, *native);
      }
      ++native;
    }
  }

  // The cases, each with files of its own. One test runs them, as the fixture
  // is one guest's.
  void WhoGetsInNativelyGetsInAndNobodyElse();
  void AWalkGoesByTheServersList();
  void AnUncoveredMountpointIsTheServersToOpen();
  void AChangeOfTheListIsSeenAtOnce();
  void TheServerDecidesForTheUser();
  void ACachedListingIsTheServersAnswer();
  void AServerThatRefusesRootIsNamed();
  void AnOpenBothDirectAndAppendingIsRefused();
  void UnsupportedFallocateCanRemoveSetid();
  void AFullServerIsToldAtTheClose();

  std::string server_;
  absl_nullable std::unique_ptr<ServedApart> mount_;
  int mounts_ = 0;
};

constexpr int kR = ACL_READ;
constexpr int kRW = ACL_READ | ACL_WRITE;
constexpr int kRX = ACL_READ | ACL_EXECUTE;
constexpr int kAll = ACL_READ | ACL_WRITE | ACL_EXECUTE;

// user:3000:r--, group::---, mask::r--, other::---
List OneMoreReader() {
  return {Entry(ACL_USER_OBJ, kRW), Entry(ACL_USER, kR, kListed),
          Entry(ACL_GROUP_OBJ, 0), Entry(ACL_MASK, kR), Entry(ACL_OTHER, 0)};
}

void NfsAclTest::WhoGetsInNativelyGetsInAndNobodyElse() {
  ASSERT_THAT(MakeFile("no_list", 0640), IsOk());
  // The mode shows 0640, the mask: by the mode alone the group reads.
  ASSERT_THAT(MakeFile("one_more_reader", 0600, OneMoreReader()), IsOk());
  // A mode cannot say this: all but one.
  ASSERT_THAT(MakeFile("all_but_one", 0644,
                       {Entry(ACL_USER_OBJ, kRW), Entry(ACL_USER, 0, kListed),
                        Entry(ACL_GROUP_OBJ, kR), Entry(ACL_MASK, kR),
                        Entry(ACL_OTHER, kR)}),
              IsOk());
  ASSERT_THAT(
      MakeFile("groups", 0660,
               {Entry(ACL_USER_OBJ, kRW), Entry(ACL_USER, kRW, kListed),
                Entry(ACL_GROUP_OBJ, kR), Entry(ACL_GROUP, kRW, kListedGroup),
                Entry(ACL_MASK, kRW), Entry(ACL_OTHER, 0)}),
      IsOk());
  // The mask takes writing from everybody named.
  ASSERT_THAT(
      MakeFile("masked", 0640,
               {Entry(ACL_USER_OBJ, kRW), Entry(ACL_USER, kRW, kListed),
                Entry(ACL_GROUP_OBJ, kR), Entry(ACL_GROUP, kRW, kListedGroup),
                Entry(ACL_MASK, kR), Entry(ACL_OTHER, 0)}),
      IsOk());
  // Of which the server does not know the 17th group's member.
  ASSERT_THAT(MakeFile("late_group", 0660), IsOk());
  ASSERT_THAT(
      BackingFchownat(DirFd::kCwd, OnServer("late_group"), 0, kLateGroup, 0),
      IsOk());
  // One that everybody may run and only its owner read.
  ASSERT_THAT(MakeFile("program", 0711), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string program, ReadFileToString("/bin/busybox"));
  ASSERT_THAT(WriteFile(OnServer("program"), program), IsOk());
  // The group has nothing, so the kernel asks no ACL, the server's neither:
  // the one it refuses reads as one of the others.
  ASSERT_THAT(MakeFile("group_nothing", 0604,
                       {Entry(ACL_USER_OBJ, kRW), Entry(ACL_USER, 0, kListed),
                        Entry(ACL_GROUP_OBJ, 0), Entry(ACL_MASK, 0),
                        Entry(ACL_OTHER, kR)}),
              IsOk());
  // A directory that one may not enter, though all others may.
  std::string closed = OnServer("closed_to_one");
  ASSERT_THAT(Mkdir(closed), IsOk());
  ASSERT_THAT(MakeFile("closed_to_one/f", 0644), IsOk());
  ASSERT_THAT(
      SetList(closed, {Entry(ACL_USER_OBJ, kRX), Entry(ACL_USER, 0, kListed),
                       Entry(ACL_GROUP_OBJ, kRX), Entry(ACL_MASK, kRX),
                       Entry(ACL_OTHER, kRX)}),
      IsOk());
  MountDcfs();
  for (std::string_view name :
       {"no_list", "one_more_reader", "all_but_one", "groups", "masked",
        "group_nothing", "late_group", "program", "closed_to_one/f"}) {
    ExpectTheSame(name);
  }
  // The names of its xattrs too are the server's to refuse, though a local
  // filesystem gives them to everybody.
  for (std::string_view name : {"names_native", "names_through"}) {
    ASSERT_THAT(MakeFile(name, 0600), IsOk());
    ASSERT_THAT(BackingSetxattr(OnServer(name), "user.k", BlobOf("v"), 0),
                IsOk());
  }
  MountDcfs();
  auto names_by_other = [](const std::string &path) {
    return Told(
        InChild([&]() -> absl::StatusOr<std::string> { return Names(path); },
                Identity{.uid = kOther, .gid = kNoGroup, .groups = {}}));
  };
  EXPECT_EQ(names_by_other(Natively("names_native")), "EACCES");
  EXPECT_EQ(names_by_other(Through("names_through")), "EACCES");
  // dcfs lists what the client does.
  EXPECT_EQ(Names(Through("one_more_reader")),
            Names(Natively("one_more_reader")));
  // From the cache too, once the kernel's are gone.
  ASSERT_THAT(DropCaches(Outside(kSrc)), IsOk());
  ExpectTheSame("one_more_reader", " again");
}

// The walk through a directory where the kernel may take somebody for another
// than the server does is the server's to refuse, and one who is refused takes
// nothing away that is mounted there (row F3093).
void NfsAclTest::AWalkGoesByTheServersList() {
  // What the client shows for a group that it cannot map, and here is the
  // server's own. Of one whom this machine alone has in it the server says no.
  constexpr gid_t kUnmappedGroup = 65534;
  ASSERT_THAT(Mkdir(OnServer("unmapped")), IsOk());
  // Of this one the kernel asks no ACL, as its group has nothing. A server over
  // ext4 goes by the mode alone then too, so the one refused gets in natively.
  ASSERT_THAT(Mkdir(OnServer("groupless")), IsOk());
  // Of this one's list the entry of 65534 takes nothing from the one beside it.
  ASSERT_THAT(Mkdir(OnServer("listed")), IsOk());
  for (std::string_view dir : {"unmapped", "groupless", "listed"}) {
    ASSERT_THAT(Mkdir(OnServer(absl::StrCat(dir, "/on"))), IsOk());
    ASSERT_THAT(MakeFile(absl::StrCat(dir, "/f"), 0644), IsOk());
  }
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, OnServer("unmapped"), kOwner,
                              kUnmappedGroup, 0),
              IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, OnServer("unmapped"), 0750, 0),
              IsOk());
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, OnServer("groupless"), kOwner,
                              kOwningGroup, 0),
              IsOk());
  ASSERT_THAT(SetList(OnServer("groupless"),
                      {Entry(ACL_USER_OBJ, kAll), Entry(ACL_USER, 0, kListed),
                       Entry(ACL_GROUP_OBJ, 0), Entry(ACL_MASK, 0),
                       Entry(ACL_OTHER, kRX)}),
              IsOk());
  ASSERT_THAT(
      BackingFchownat(DirFd::kCwd, OnServer("listed"), kOwner, kOwningGroup, 0),
      IsOk());
  ASSERT_THAT(
      SetList(OnServer("listed"),
              {Entry(ACL_USER_OBJ, kAll), Entry(ACL_USER, kAll, kListed),
               Entry(ACL_USER, kR, kUnmappedGroup), Entry(ACL_GROUP_OBJ, 0),
               Entry(ACL_MASK, kAll), Entry(ACL_OTHER, 0)}),
      IsOk());
  ASSERT_THAT(Mkdir("/over"), IsOk());
  ASSERT_THAT(WriteFile("/over/mounted", "m"), IsOk());
  MountDcfs();

  auto walk = [](const Identity &who, const std::string &path) {
    return Told(InChild(
        [&]() -> absl::StatusOr<std::string> {
          return Outcome(BackingFstatat(DirFd::kCwd, path).status());
        },
        who));
  };
  // The refused one first, before the kernel has the names.
  Identity refused = {
      .uid = kMemberHere, .gid = kNoGroup, .groups = {kUnmappedGroup}};
  EXPECT_EQ(walk(refused, Natively("unmapped/f")), "EACCES");
  EXPECT_EQ(walk(refused, Through("unmapped/f")), "EACCES");
  std::vector<Asker> askers = Askers();
  // (Of kOwningGroup the server does not know kMemberHere, so the two differ
  // about "groupless": the kernel refuses it as a member.)
  std::erase_if(
      askers, [](const Asker &asker) { return asker.who.uid == kMemberHere; });
  askers.push_back({.name = "refused", .who = refused});
  auto ask_all = [&](std::string_view when) {
    for (std::string_view name :
         {"unmapped/f", "unmapped/on", "unmapped/none", "groupless/f",
          "groupless/on", "groupless/none", "listed/f", "listed/none"}) {
      for (const Asker &asker : askers) {
        std::string native = walk(asker.who, Natively(name));
        std::string through = walk(asker.who, Through(name));
        LOG(INFO) << "FACT " << name << when << " " << asker.name << ": "
                  << native << " and through dcfs " << through;
        // Of a name that the kernel holds it is ENOMEM, which leaves the
        // mounts alone.
        if (native == "EACCES" && through == "ENOMEM") through = native;
        EXPECT_EQ(through, native) << asker.name << " with " << name << when;
      }
    }
  };
  ask_all("");
  std::string on = Through("unmapped/on");
  ASSERT_THAT(BackingMount("/over", on, nullptr, MS_BIND, nullptr), IsOk());
  ask_all(" under a mount");
  EXPECT_THAT(ReadFileToString(absl::StrCat(on, "/mounted")), IsOk());
  EXPECT_THAT(BackingUmount2(on, 0), IsOk());
}

// A mountpoint that nothing is mounted over is empty, but lets in whom the
// server does, as to what is below it that somebody holds (row F4230).
// No proof, and none was tried: the answers are those of the NFS client and of
// the server, whose code the prover does not run.
void NfsAclTest::AnUncoveredMountpointIsTheServersToOpen() {
  // As in AWalkGoesByTheServersList.
  constexpr gid_t kUnmappedGroup = 65534;
  static constexpr std::string_view kName = "covered";
  static constexpr std::string_view kHeld = "covered/sub";
  std::string on_server = absl::StrCat(Outside(kSrc), "/", kName);
  ASSERT_THAT(Mkdir(on_server), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(on_server, "/sub")), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(on_server, "/sub/f"), "secret"), IsOk());
  ASSERT_THAT(
      BackingFchownat(DirFd::kCwd, on_server, kOwner, kUnmappedGroup, 0),
      IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, on_server, 0750, 0), IsOk());
  MountDcfs();
  std::string native = absl::StrCat(Outside(kNfs), "/");
  std::string through = absl::StrCat(Outside(kMnt), "/");

  // The kernel finds the way to what is below by a handle from before.
  FileHandle handle;
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor sub,
        BackingOpenat(DirFd::kCwd, absl::StrCat(through, kHeld), O_PATH));
    ASSERT_OK_AND_ASSIGN(handle, FileHandle::FromFd(sub));
  }
  ASSERT_THAT(mount_->Cover(kName), IsOk());
  ASSERT_THAT(DropCaches(Outside(kSrc)), IsOk());
  ASSERT_THAT(BackingFstatat(DirFd::kCwd, absl::StrCat(through, kName)),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor root,
      BackingOpenat(DirFd::kCwd, through, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       handle.OpenOn(root, O_RDONLY | O_DIRECTORY));

  auto fares = [](const Identity &who, const std::string &top) {
    return Told(InChild(
        [&]() -> absl::StatusOr<std::string> {
          std::string dir = absl::StrCat(top, kName);
          std::string read = Outcome(
              ReadFileToString(absl::StrCat(top, kHeld, "/f")).status());
          // Of a name that the kernel holds it is ENOMEM, which leaves the
          // mounts alone.
          if (read == "ENOMEM") read = "EACCES";
          return absl::StrCat(
              "list=", Outcome(ListDirectory(dir).status()), " missing=",
              Outcome(BackingFstatat(DirFd::kCwd, absl::StrCat(dir, "/none"))
                          .status()),
              " held=", read);
        },
        who));
  };
  Identity refused = {
      .uid = kMemberHere, .gid = kNoGroup, .groups = {kUnmappedGroup}};
  Identity owner = {.uid = kOwner, .gid = kNoGroup, .groups = {}};
  constexpr std::string_view kRefused =
      "list=EACCES missing=EACCES held=EACCES";
  constexpr std::string_view kLetIn = "list=ok missing=ENOENT held=ok";
  EXPECT_EQ(fares(refused, native), kRefused);
  EXPECT_EQ(fares(refused, through), kRefused);
  EXPECT_EQ(fares(owner, native), kLetIn);
  EXPECT_EQ(fares(owner, through), kLetIn);
  EXPECT_THAT(ListDirectory(absl::StrCat(through, kName)),
              IsOkAndHolds(IsEmpty()));
}

void NfsAclTest::AChangeOfTheListIsSeenAtOnce() {
  ASSERT_THAT(MakeFile("pattern", 0600, OneMoreReader()), IsOk());
  ASSERT_THAT(MakeFile("changed", 0660), IsOk());
  ASSERT_THAT(MakeFile("narrowed", 0600, OneMoreReader()), IsOk());
  ASSERT_THAT(MakeFile("widened", 0600), IsOk());
  ASSERT_THAT(MakeFile("capable", 0600), IsOk());
  ASSERT_THAT(SetCapability(OnServer("capable")), IsOk());
  // Now, as Linux 7.3's client gets a delegation of the directory, which the
  // server would recall for a new name in it.
  for (std::string_view name : {"stale_native", "stale_through"}) {
    ASSERT_THAT(MakeFile(name, 04700), IsOk());
  }
  MountDcfs();
  ExpectTheSame("changed", " before");
  ExpectTheSame("narrowed", " before");
  ExpectTheSame("widened", " before");

  // A list set through dcfs takes the group's right away.
  constexpr char kList[] = "system.nfs4_acl";
  std::string list(kXattrRoom, '\0');
  ASSERT_OK_AND_ASSIGN(size_t size, BackingGetxattr(Natively("pattern"), kList,
                                                    list.data(), list.size()));
  list.resize(size);
  ASSERT_THAT(BackingSetxattr(Through("changed"), kList, BlobOf(list), 0),
              IsOk());
  ExpectTheSame("changed", " with a list");
  EXPECT_EQ(ModeOf(Through("changed")), ModeOf(OnServer("changed")));

  // Widened from a mode that gives the group nothing: with that one the kernel
  // would ask for no ACL, and refuse whom it lets in. So dcfs has the client
  // ask for the mode, whether it has a delegation of the file or not (row
  // F3136).
  Identity listed = {.uid = kListed, .gid = kNoGroup, .groups = {}};
  ASSERT_THAT(BackingSetxattr(Through("widened"), kList, BlobOf(list), 0),
              IsOk());
  ASSERT_THAT(NoRecallYet(), IsOk());
  EXPECT_EQ(ModeOf(OnServer("widened")), "640");
  EXPECT_THAT(Fares(listed, Natively("widened")), StartsWith("read=ok"));
  EXPECT_EQ(ModeOf(Through("widened")), "640");
  EXPECT_THAT(Fares(listed, Through("widened")), StartsWith("read=ok"));
  ExpectTheSame("widened", " with a list");
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, Through("widened"), 0640, 0),
              IsOk());
  ExpectTheSame("widened", " after a chmod to 0640");

  // A chown takes a file's capability on the server, so there is none where the
  // client shows the mode that the ACL made: nobody has written the file, so it
  // has no delegation of it and has asked.
  ASSERT_THAT(BackingSetxattr(Through("capable"), kList, BlobOf(list), 0),
              IsOk());
  EXPECT_EQ(ModeOf(Through("capable")), "640");
  EXPECT_THAT(Names(OnServer("capable")), HasSubstr("security.capability"));

  // A chmod is one of the list's mask.
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, Through("narrowed"), 0600, 0),
              IsOk());
  ExpectTheSame("narrowed", " after a chmod to 0600");
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, Through("narrowed"), 0664, 0),
              IsOk());
  ExpectTheSame("narrowed", " after a chmod to 0664");

  // Nor by anybody but the owner the server's.
  for (const Asker &asker : Askers()) {
    auto set = [&](const std::string &path) {
      return Told(InChild(
          [&]() -> absl::StatusOr<std::string> {
            return Outcome(BackingSetxattr(path, kList, BlobOf(list), 0));
          },
          asker.who));
    };
    EXPECT_EQ(set(Through("changed")), set(Natively("changed"))) << asker.name;
  }

  // A write takes setuid from what the server has, not from a mode that is
  // older than the ACL: it stays as wide as it was made.
  MountDcfs();
  Identity owner = {.uid = kOwner, .gid = kNoGroup, .groups = {}};
  auto write_after_acl = [&](const std::string &path) {
    // The first open for writing gets the client a delegation, as the owner's
    // write below would, before the ACL is set.
    EXPECT_THAT(BackingOpenat(DirFd::kCwd, path, O_RDWR), IsOk());
    EXPECT_THAT(NoRecallYet(), IsOk());
    EXPECT_THAT(BackingSetxattr(path, kList, BlobOf(list), 0), IsOk());
    return Told(InChild(
        [&]() -> absl::StatusOr<std::string> {
          ASSIGN_OR_RETURN(FileDescriptor fd,
                           BackingOpenat(DirFd::kCwd, path, O_WRONLY));
          RETURN_IF_ERROR(BackingPwrite(fd, "x", 1, 0).status());
          return Outcome(fd.Close());
        },
        owner));
  };
  EXPECT_EQ(write_after_acl(Natively("stale_native")), "ok");
  EXPECT_EQ(write_after_acl(Through("stale_through")), "ok");
  EXPECT_EQ(ModeOf(OnServer("stale_native")), "640");
  EXPECT_EQ(ModeOf(OnServer("stale_through")), "640");
  ExpectTheSame("stale_through", " after a write");

  // A write takes setuid from the mode, a truncate does not, and neither gives
  // anybody more than before.
  List listed_writes = {Entry(ACL_USER_OBJ, kRW), Entry(ACL_USER, kRW, kListed),
                        Entry(ACL_GROUP_OBJ, 0), Entry(ACL_MASK, kRW),
                        Entry(ACL_OTHER, kRW)};
  for (std::string_view name :
       {"write_native", "write_through", "cut_native", "cut_through"}) {
    ASSERT_THAT(MakeFile(name, 0666, listed_writes), IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::kCwd, OnServer(name), 04666, 0), IsOk());
  }
  MountDcfs();
  auto by_other = [](absl::FunctionRef<absl::Status()> change) {
    return Told(InChild(
        [&]() -> absl::StatusOr<std::string> { return Outcome(change()); },
        Identity{.uid = kOther, .gid = kNoGroup, .groups = {}}));
  };
  auto write = [&](const std::string &path) {
    return by_other([&]() -> absl::Status {
      ASSIGN_OR_RETURN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, path, O_WRONLY));
      RETURN_IF_ERROR(BackingPwrite(fd, "x", 1, 0).status());
      return fd.Close();
    });
  };
  auto cut = [&](const std::string &path) {
    return by_other([&] { return BackingTruncate(path, 1); });
  };
  EXPECT_EQ(write(Natively("write_native")), "ok");
  EXPECT_EQ(write(Through("write_through")), "ok");
  EXPECT_EQ(ModeOf(OnServer("write_native")), "666");
  EXPECT_EQ(ModeOf(OnServer("write_through")), "666");
  ExpectTheSame("write_through", " after a write");
  EXPECT_EQ(cut(Natively("cut_native")), "ok");
  EXPECT_EQ(cut(Through("cut_through")), "ok");
  EXPECT_EQ(ModeOf(OnServer("cut_through")), ModeOf(OnServer("cut_native")));

  // A POSIX ACL cannot be set, as natively.
  EXPECT_EQ(Outcome(SetList(Through("changed"), OneMoreReader())),
            Outcome(SetList(Natively("changed"), OneMoreReader())));
}

// What a user does with an object goes to the server as that user's.
void NfsAclTest::TheServerDecidesForTheUser() {
  ASSERT_THAT(MakeFile("chmod_native", 0644), IsOk());
  ASSERT_THAT(MakeFile("chmod_through", 0644), IsOk());
  ASSERT_THAT(MakeFile("times_native", 0644), IsOk());
  ASSERT_THAT(MakeFile("times_through", 0644), IsOk());
  // One directory may be written by kListed, by its list.
  std::string shared = OnServer("shared");
  ASSERT_THAT(Mkdir(shared), IsOk());
  ASSERT_THAT(SetList(shared, {Entry(ACL_USER_OBJ, kAll),
                               Entry(ACL_USER, kAll, kListed),
                               Entry(ACL_GROUP_OBJ, kRX), Entry(ACL_MASK, kAll),
                               Entry(ACL_OTHER, kRX)}),
              IsOk());
  for (std::string_view name : {"native_by_listed", "through_by_listed",
                                "native_by_other", "through_by_other"}) {
    ASSERT_THAT(MakeFile(absl::StrCat("shared/", name), 0644), IsOk());
  }
  MountDcfs();
  auto remove = [](uid_t uid, const std::string &path) {
    return Told(InChild(
        [&]() -> absl::StatusOr<std::string> {
          return Outcome(BackingUnlinkat(DirFd::kCwd, path, 0));
        },
        Identity{.uid = uid, .gid = kNoGroup, .groups = {}}));
  };
  EXPECT_EQ(remove(kListed, Natively("shared/native_by_listed")), "ok");
  EXPECT_EQ(remove(kListed, Through("shared/through_by_listed")), "ok");
  EXPECT_EQ(remove(kOther, Natively("shared/native_by_other")), "EACCES");
  EXPECT_EQ(remove(kOther, Through("shared/through_by_other")), "EACCES");

  // One who may do more on this machine than on the server: CAP_FOWNER passes
  // the kernel's check, and the server knows of none.
  auto as_fowner = [](absl::FunctionRef<absl::Status()> change) {
    return Told(InChild([&]() -> absl::StatusOr<std::string> {
      RETURN_IF_ERROR(syscalls::setresgid(kNoGroup, kNoGroup, kNoGroup));
      RETURN_IF_ERROR(syscalls::setgroups({}));
      RETURN_IF_ERROR(syscalls::setresuid(kListed, kListed, 0));
      syscalls::CapabilitySets sets;
      sets.effective.Add(CAP_FOWNER);
      sets.permitted.Add(CAP_FOWNER);
      RETURN_IF_ERROR(syscalls::capset(sets));
      return Outcome(change());
    }));
  };
  auto chmod = [&](const std::string &path) {
    return as_fowner(
        [&] { return BackingFchmodat(DirFd::kCwd, path, kModeBits, 0); });
  };
  EXPECT_EQ(chmod(Natively("chmod_native")), "EPERM");
  EXPECT_EQ(chmod(Through("chmod_through")), "EPERM");
  EXPECT_EQ(ModeOf(OnServer("chmod_through")), "644");
  EXPECT_EQ(ModeOf(Through("chmod_through")), "644");
  auto set_times = [&](const std::string &path) {
    struct timespec times[2] = {{.tv_sec = 1, .tv_nsec = 0},
                                {.tv_sec = 1, .tv_nsec = 0}};
    return as_fowner(
        [&] { return BackingUtimensat(DirFd::kCwd, path, times, 0); });
  };
  std::string native = set_times(Natively("times_native"));
  LOG(INFO) << "FACT times by CAP_FOWNER natively: " << native;
  EXPECT_NE(native, "ok");
  EXPECT_EQ(set_times(Through("times_through")), native);
}

// The client's requests, but for those of its lease.
int64_t Requests() {
  int64_t requests = 0;
  for (std::string_view op : {"ACCESS", "GETACL", "GETATTR", "GETXATTR",
                              "LISTXATTRS", "LOOKUP", "OPEN", "READDIR"}) {
    absl::StatusOr<int64_t> calls = NfsClientCalls(op);
    EXPECT_THAT(calls, IsOk());
    if (calls.ok()) requests += *calls;
  }
  return requests;
}

// A listing and an xattr that dcfs has in its cache go to whom the server would
// give them, and to whom it surely would, without a request.
void NfsAclTest::ACachedListingIsTheServersAnswer() {
  for (std::string_view name : {"dir_group", "dir_all"}) {
    std::string dir = OnServer(name);
    ASSERT_THAT(Mkdir(dir), IsOk());
    ASSERT_THAT(MakeFile(absl::StrCat(name, "/f"), 0644), IsOk());
    ASSERT_THAT(BackingFchownat(DirFd::kCwd, dir, kOwner, kOwningGroup, 0),
                IsOk());
    ASSERT_THAT(
        BackingFchmodat(DirFd::kCwd, dir, name == "dir_all" ? 0755 : 0750, 0),
        IsOk());
  }
  ASSERT_THAT(BackingSetxattr(OnServer("dir_all/f"), "user.k", BlobOf("v"), 0),
              IsOk());
  MountDcfs();
  auto lists = [](const Identity &who, const std::string &path) {
    return Told(InChild(
        [&]() -> absl::StatusOr<std::string> {
          return Outcome(ListDirectory(path).status());
        },
        who));
  };
  for (std::string_view name : {"dir_group", "dir_all"}) {
    for (const Asker &asker : Askers()) {  // Root first: it fills the cache.
      EXPECT_EQ(lists(asker.who, Through(name)),
                lists(asker.who, Natively(name)))
          << asker.name << " with " << name;
    }
  }

  Identity other = {.uid = kOther, .gid = kNoGroup, .groups = {}};
  auto reads_xattr = [&] {
    return Told(InChild(
        [&]() -> absl::StatusOr<std::string> {
          return Outcome(
              BackingGetxattr(Through("dir_all/f"), "user.k", nullptr, 0)
                  .status());
        },
        other));
  };
  EXPECT_EQ(reads_xattr(), "ok");
  // Neither kernel remembers anything of them now.
  ASSERT_THAT(DropCaches(Outside(kSrc)), IsOk());
  ASSERT_THAT(DropCaches(Outside(kSrc)), IsOk());
  int64_t before = Requests();
  EXPECT_EQ(lists(other, Through("dir_all")), "ok");
  EXPECT_EQ(reads_xattr(), "ok");
  EXPECT_EQ(Requests(), before);
}

// Where the server refuses root, nobody gets what only root's opens would read,
// and the log says what the export needs.
void NfsAclTest::AServerThatRefusesRootIsNamed() {
  ASSERT_THAT(MakeFile("squashed", 0600), IsOk());
  ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                        "rw,fsid=0,no_subtree_check,root_squash",
                        absl::StrCat("127.0.0.1:", kSrc)}),
              IsOk());
  MountDcfs();
  Identity owner = {.uid = kOwner, .gid = kNoGroup, .groups = {}};
  ASSERT_OK_AND_ASSIGN(int before, mount_->LinesAboutSquashing());
  EXPECT_THAT(Fares(owner, Natively("squashed")), StartsWith("read=ok"));
  EXPECT_EQ(ModeOf(Through("squashed")), "EACCES");
  EXPECT_THAT(mount_->LinesAboutSquashing(), IsOkAndHolds(before + 1));
  ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                        "rw,fsid=0,no_subtree_check,no_root_squash",
                        absl::StrCat("127.0.0.1:", kSrc)}),
              IsOk());
}

// The close of a file that the server's full disk refused, through dcfs beside
// the native one (kernel_facts_nfs_test, AFullServerThroughPassthroughIsThe
// Backings).
void NfsAclTest::AFullServerIsToldAtTheClose() {
  constexpr size_t kPage = 4096;
  ASSERT_THAT(MakeFile("full_native", 0644), IsOk());
  ASSERT_THAT(MakeFile("full_through", 0644), IsOk());
  MountDcfs();
  // Pages until the disk has none left, for root too.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor filler,
      BackingOpenat(DirFd::kCwd, OnServer("filler"), O_WRONLY | O_CREAT, 0600));
  std::string page(kPage, 'p');
  off_t at = 0;
  for (int pass = 0; pass < 2; ++pass) {
    while (BackingPwrite(filler, page.data(), page.size(), at).ok()) {
      at += static_cast<off_t>(kPage);
    }
    ASSERT_THAT(BackingSyncfs(filler), IsOk());
  }
  auto write_and_close = [&](const std::string &path) {
    absl::StatusOr<FileDescriptor> fd =
        BackingOpenat(DirFd::kCwd, path, O_WRONLY);
    if (!fd.ok()) return Outcome(fd.status());
    absl::Status written =
        BackingPwrite(*fd, page.data(), page.size(), 2 * kPage).status();
    absl::Status closed = fd->Close();
    LOG(INFO) << "FACT " << path << ": write=" << Outcome(written)
              << " close=" << Outcome(closed);
    // On Linux 6.12 the write may be told in place of the close.
    written.Update(closed);
    return Outcome(written);
  };
  EXPECT_EQ(write_and_close(Natively("full_native")), "ENOSPC");
  EXPECT_EQ(write_and_close(Through("full_through")), "ENOSPC");
}

// The NFS client refuses an open that is both direct and appending, of a file
// that is there and of a new one, which it does not make then
// (fs/nfs/file.c:nfs_check_flags, Linux v6.18). Either flag alone it takes.
void NfsAclTest::AnOpenBothDirectAndAppendingIsRefused() {
  constexpr mode_t kMode = 0600;
  ASSERT_THAT(MakeFile("both_flags", kMode), IsOk());
  MountDcfs();
  for (const std::string &dir : {Natively(""), Through("")}) {
    SCOPED_TRACE(dir);
    auto open = [&](std::string_view name, int flags) {
      return Outcome(BackingOpenat(DirFd::kCwd, absl::StrCat(dir, name),
                                   O_RDWR | flags, kMode)
                         .status());
    };
    EXPECT_EQ(open("both_flags", O_DIRECT | O_APPEND), "EINVAL");
    EXPECT_EQ(open("both_flags", O_DIRECT), "ok");
    EXPECT_EQ(open("both_flags", O_APPEND), "ok");
    constexpr int kNew = O_CREAT | O_EXCL;
    EXPECT_EQ(open("not_made", O_CREAT | O_DIRECT | O_APPEND), "EINVAL");
    EXPECT_EQ(open("not_made", kNew | O_DIRECT | O_APPEND), "EINVAL");
    EXPECT_EQ(open("not_made", 0), "ENOENT");
    // dcfs adds O_DIRECT of its own to an exclusive create (CreateAt).
    EXPECT_EQ(open("made", kNew | O_APPEND), "ok");
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, absl::StrCat(dir, "made"), 0),
                IsOk());
  }
}

TEST_F(NfsAclTest, ThroughDcfsAsNatively) {
  // First: it needs delegations. Another case's use of the directory may get
  // Linux 7.3's client one of it, which this one's new files would recall.
  {
    SCOPED_TRACE("AChangeOfTheListIsSeenAtOnce");
    AChangeOfTheListIsSeenAtOnce();
  }
  {
    SCOPED_TRACE("WhoGetsInNativelyGetsInAndNobodyElse");
    WhoGetsInNativelyGetsInAndNobodyElse();
  }
  {
    SCOPED_TRACE("AWalkGoesByTheServersList");
    AWalkGoesByTheServersList();
  }
  {
    SCOPED_TRACE("AnUncoveredMountpointIsTheServersToOpen");
    AnUncoveredMountpointIsTheServersToOpen();
  }
  {
    SCOPED_TRACE("TheServerDecidesForTheUser");
    TheServerDecidesForTheUser();
  }
  {
    SCOPED_TRACE("ACachedListingIsTheServersAnswer");
    ACachedListingIsTheServersAnswer();
  }
  {
    SCOPED_TRACE("AServerThatRefusesRootIsNamed");
    AServerThatRefusesRootIsNamed();
  }
  {
    SCOPED_TRACE("AnOpenBothDirectAndAppendingIsRefused");
    AnOpenBothDirectAndAppendingIsRefused();
  }
  {
    SCOPED_TRACE("UnsupportedFallocateCanRemoveSetid");
    UnsupportedFallocateCanRemoveSetid();
  }
  {
    SCOPED_TRACE("AFullServerIsToldAtTheClose");
    AFullServerIsToldAtTheClose();
  }
}

// No proof: tried reusing space_calls. Its stubs cannot observe
// nfs42_fallocate's refusal or the preceding privilege removal through FUSE.
void NfsAclTest::UnsupportedFallocateCanRemoveSetid() {
  constexpr mode_t kSetid = S_ISUID | S_ISGID;
  // One block, enough to request preallocation without changing file size.
  constexpr off_t kLength = 4096;
  ASSERT_THAT(MakeFile("native_fallocate", kSetid | 0755), IsOk());
  ASSERT_THAT(MakeFile("served_fallocate", kSetid | 0755), IsOk());
  MountDcfs();
  for (const auto &[path, expected] :
       {std::pair{Natively("native_fallocate"), kSetid},
        std::pair{Through("served_fallocate"), mode_t{0}}}) {
    SCOPED_TRACE(path);
    EXPECT_THAT(
        InChild(
            [&]() -> absl::StatusOr<std::string> {
              ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDWR));
              return Outcome(
                  BackingFallocate(fd, FALLOC_FL_KEEP_SIZE, 0, kLength));
            },
            Identity{.uid = kOwner, .gid = kOwningGroup, .groups = {}}),
        IsOkAndHolds("EOPNOTSUPP"));
    ASSERT_OK_AND_ASSIGN(
        struct statx stx,
        BackingStatx(DirFd::kCwd, path, AT_STATX_FORCE_SYNC, STATX_MODE));
    EXPECT_EQ(stx.stx_mode & kSetid, expected);
  }
}

}  // namespace
}  // namespace dcfs
