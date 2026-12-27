// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the kernel checks of its own on a FUSE mount, and what it asks the
// server first: the ground of a chmod that runs as its caller (docs/design.md,
// "Caller credentials"), and of a LOOKUP that answers though the attributes
// cannot be read ("A name whose attributes cannot be read"). The server is this
// file's own, mounted as dcfs is, with no code of dcfs's protocol in it. Read
// at Linux v7.3-rc7, v6.18 and v6.12, and run on each.
// include-cleaner has ESTALE from here, not from <cerrno>.
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fuse.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/thread_annotations.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "fusewire/testonly/fuse_read_buffer.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

// The served tree: the root, a directory "d" of root's, and alice's file "f",
// setuid and setgid.
constexpr uint64_t kDirNode = 2;
constexpr uint64_t kFileNode = 3;
constexpr mode_t kDirMode = 0755;
constexpr mode_t kSetidMode = 06777;
constexpr uint64_t kFileSize = 4096;
constexpr uint32_t kMaxWrite = 4096;
constexpr std::string_view kXattr = "user.k";
// The longest timeout. Pinned:
// FuseTimeoutFactsTest.TheLongestTimeoutHasNotEndedAtTheNextWalk
constexpr uint64_t kLongest = std::numeric_limits<uint64_t>::max();

// What the server answers, which a test changes between its syscalls.
struct Answers {
  // Of a LOOKUP of "d": an errno, or 0 for its entry, and the entry's
  // generation.
  int lookup_error = 0;
  uint64_t generation = 1;
  // Of the attributes of "d": an errno of a GETATTR, and the timeout of any
  // reply that has them.
  int getattr_error = 0;
  uint64_t dir_attr_timeout = kLongest;
  // Of an FSYNC, a FLUSH and a GETXATTR of user.k.
  int op_error = 0;
};

// clang's -Wthread-safety-negative reads `!mutex_` in an annotation through an
// operator! that answers the mutex itself, which absl::Mutex lacks (as in
// kernel_facts_test.cc).
[[maybe_unused]] const absl::Mutex &operator!(const absl::Mutex &mutex) {
  // The analysis wants the mutex itself back, not a copy.
  // NOLINTNEXTLINE(bugprone-return-const-ref-from-parameter)
  return mutex;
}

// A FUSE server on a thread of its own, granted FUSE_HANDLE_KILLPRIV_V2 and
// mounted with default_permissions, as dcfs. It records each LOOKUP, GETATTR,
// SETATTR, FSYNC, FLUSH and GETXATTR of user.k before it replies, so a syscall
// that waited for the reply returns after the record is made.
class Server {
 public:
  static absl::StatusOr<std::unique_ptr<Server>> Mount(std::string_view name) {
    std::string mountpoint = absl::StrCat(TestTmp(), "/", name);
    RETURN_IF_ERROR(Mkdir(mountpoint));
    ASSIGN_OR_RETURN(FileDescriptor device,
                     BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR));
    std::string data =
        absl::StrCat(FuseMountData(device), ",default_permissions,allow_other");
    RETURN_IF_ERROR(
        BackingMount("checks-fact", mountpoint, "fuse", 0, data.c_str()));
    ASSIGN_OR_RETURN(
        FuseReadBuffer buffer,
        FuseReadBuffer::OfSize(sizeof(fuse_in_header) + sizeof(fuse_write_in) +
                               FUSE_MIN_READ_BUFFER));
    return std::unique_ptr<Server>(new Server(
        std::move(mountpoint), std::move(device), std::move(buffer)));
  }
  // Unmounts, which ends the connection and with it the thread
  // (fs/fuse/inode.c:fuse_conn_destroy). First the server has answered the
  // RELEASE of every file: no program waits for that answer, and one that the
  // unmount overtook would be ENOENT (fs/fuse/dev.c:fuse_dev_do_write).
  ~Server() {
    {
      absl::MutexLock lock(mutex_);
      // Said before a wait that a file nobody closes would never end.
      if (open_files_ > 0) {
        LOG(INFO) << "waiting for the RELEASE of " << open_files_ << " files";
      }
      auto all_released = [this]() ABSL_SHARED_LOCKS_REQUIRED(mutex_) {
        return open_files_ == 0 || !serving_goes_on_;
      };
      mutex_.Await(absl::Condition(&all_released));
    }
    EXPECT_THAT(BackingUmount2(mountpoint_, 0), IsOk());
    serving_.join();
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, mountpoint_, AT_REMOVEDIR),
                IsOk());
  }
  Server(const Server &) = delete;
  Server &operator=(const Server &) = delete;
  Server(Server &&) = delete;
  Server &operator=(Server &&) = delete;

  std::string In(std::string_view name) const {
    return absl::StrCat(mountpoint_, "/", name);
  }
  void Set(const Answers &answers) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    answers_ = answers;
  }
  // The records since the last call: "LOOKUP d", "GETATTR 2", "SETATTR mode".
  std::vector<std::string> Take() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    return std::exchange(records_, {});
  }

 private:
  Server(std::string mountpoint, FileDescriptor device, FuseReadBuffer buffer)
      : mountpoint_(std::move(mountpoint)),
        device_(std::move(device)),
        buffer_(std::move(buffer)),
        serving_([this] {
          Serve();
          absl::MutexLock lock(mutex_);
          serving_goes_on_ = false;
        }) {}

  template <typename T>
  static T BodyAs(std::span<const char> body) {
    std::array<char, sizeof(T)> raw = {};
    std::ranges::copy(body.first(std::min(sizeof(T), body.size())),
                      raw.begin());
    return std::bit_cast<T>(raw);
  }

  // The fields a SETATTR has set, but for its times: what decides who asks.
  static std::string SetattrRecord(const fuse_setattr_in &in) {
    std::string what = "SETATTR";
    for (auto [bit, name] :
         {std::pair<uint32_t, std::string_view>(FATTR_MODE, " mode"),
          std::pair<uint32_t, std::string_view>(FATTR_UID, " uid"),
          std::pair<uint32_t, std::string_view>(FATTR_GID, " gid"),
          std::pair<uint32_t, std::string_view>(FATTR_SIZE, " size"),
          std::pair<uint32_t, std::string_view>(FATTR_KILL_SUIDGID,
                                                " kill_suidgid")}) {
      if ((in.valid & bit) != 0) absl::StrAppend(&what, name);
    }
    return what;
  }

  static fuse_attr AttrOf(uint64_t node) {
    fuse_attr attr = {};
    attr.ino = node;
    attr.nlink = 1;
    attr.blksize = kMaxWrite;
    attr.mode = S_IFDIR | kDirMode;
    if (node == kFileNode) {
      attr.mode = S_IFREG | kSetidMode;
      attr.uid = kAliceUid;
      attr.gid = kAliceGid;
      attr.size = kFileSize;
    }
    return attr;
  }

  // Serves until the device is gone.
  void Serve() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    while (true) {
      absl::StatusOr<std::span<const char>> message = buffer_.Read(device_);
      if (!message.ok()) {
        EXPECT_EQ(StatusToErrno(message.status()), ENODEV) << message.status();
        return;
      }
      Answer(Load<fuse_in_header>(*message),
             message->subspan(sizeof(fuse_in_header)));
    }
  }

  void Answer(const fuse_in_header &header, std::span<const char> body)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    Answers answers;
    {
      absl::MutexLock lock(mutex_);
      answers = answers_;
    }
    switch (header.opcode) {
      case FUSE_INIT:
        AnswerInit(header, BodyAs<fuse_init_in>(body));
        return;
      case FUSE_LOOKUP:
        AnswerLookup(header, body, answers);
        return;
      case FUSE_GETATTR:
        Record(absl::StrCat("GETATTR ", header.nodeid));
        AnswerAttr(header, answers);
        return;
      case FUSE_SETATTR:
        Record(SetattrRecord(BodyAs<fuse_setattr_in>(body)));
        AnswerAttr(header, answers);
        return;
      case FUSE_OPEN:
      case FUSE_OPENDIR:
        CountOpen(1);
        Reply(header, fuse_open_out{});
        return;
      case FUSE_WRITE: {
        fuse_write_out out = {};
        out.size = BodyAs<fuse_write_in>(body).size;
        Reply(header, out);
        return;
      }
      case FUSE_GETXATTR:
        AnswerGetxattr(header, body, answers);
        return;
      case FUSE_FSYNC:
        Record("FSYNC");
        Send(header, answers.op_error, "");
        return;
      case FUSE_FLUSH:
        Record("FLUSH");
        Send(header, answers.op_error, "");
        return;
      case FUSE_FALLOCATE:
        Send(header, 0, "");
        return;
      case FUSE_RELEASE:
      case FUSE_RELEASEDIR:
        Send(header, 0, "");
        CountOpen(-1);
        return;
      case FUSE_FORGET:
      case FUSE_BATCH_FORGET:
        return;  // no reply is read
      default:
        ADD_FAILURE() << "opcode " << header.opcode;
        Send(header, ENOSYS, "");
        return;
    }
  }

  void AnswerInit(const fuse_in_header &header, const fuse_init_in &in) {
    fuse_init_out out = {};
    out.major = FUSE_KERNEL_VERSION;
    out.minor = std::min<uint32_t>(in.minor, FUSE_KERNEL_MINOR_VERSION);
    out.max_readahead = in.max_readahead;
    out.max_write = kMaxWrite;
    out.time_gran = 1;
    EXPECT_NE(in.flags & FUSE_HANDLE_KILLPRIV_V2, 0u) << "not offered";
    out.flags = FUSE_HANDLE_KILLPRIV_V2;
    Reply(header, out);
  }

  void AnswerLookup(const fuse_in_header &header, std::span<const char> body,
                    const Answers &answers)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    std::string_view name(body.data(), body.size());
    name = name.substr(0, name.find('\0'));
    Record(absl::StrCat("LOOKUP ", name));
    fuse_entry_out out = {};
    out.entry_valid = kLongest;
    out.attr_valid = kLongest;
    out.generation = 1;
    if (header.nodeid == FUSE_ROOT_ID && name == "d") {
      if (answers.lookup_error != 0) {
        Send(header, answers.lookup_error, "");
        return;
      }
      out.nodeid = kDirNode;
      out.generation = answers.generation;
      out.attr_valid = answers.dir_attr_timeout;
    } else if (header.nodeid == FUSE_ROOT_ID && name == "f") {
      out.nodeid = kFileNode;
      // As dcfs replies attributes that may be old: a change by the owner held
      // must not wait for a refresh.
      out.attr_valid = 0;
    } else {
      Send(header, ENOENT, "");
      return;
    }
    out.attr = AttrOf(out.nodeid);
    Reply(header, out);
  }

  // ENODATA of any but user.k: of security.capability, before a change.
  void AnswerGetxattr(const fuse_in_header &header, std::span<const char> body,
                      const Answers &answers)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    std::span<const char> name = body.subspan(sizeof(fuse_getxattr_in));
    if (!std::string_view(name.data(), name.size()).starts_with(kXattr)) {
      Send(header, ENODATA, "");
      return;
    }
    Record("GETXATTR");
    Send(header, answers.op_error, "");
  }

  void AnswerAttr(const fuse_in_header &header, const Answers &answers)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    fuse_attr_out out = {};
    out.attr_valid = header.nodeid == FUSE_ROOT_ID ? kLongest : 0;
    if (header.nodeid == kDirNode) {
      if (answers.getattr_error != 0) {
        Send(header, answers.getattr_error, "");
        return;
      }
      out.attr_valid = answers.dir_attr_timeout;
    }
    out.attr = AttrOf(header.nodeid);
    Reply(header, out);
  }

  void CountOpen(int change) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    open_files_ += change;
  }

  void Record(std::string record) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    records_.push_back(std::move(record));
  }

  template <typename T>
  void Reply(const fuse_in_header &header, const T &out) {
    auto raw = std::bit_cast<std::array<char, sizeof(T)>>(out);
    Send(header, 0, std::string_view(raw.data(), raw.size()));
  }
  void Send(const fuse_in_header &header, int error, std::string_view body) {
    fuse_out_header reply = {};
    reply.len = static_cast<uint32_t>(sizeof(reply) + body.size());
    reply.error = -error;
    reply.unique = header.unique;
    auto raw = std::bit_cast<std::array<char, sizeof(reply)>>(reply);
    std::string bytes =
        absl::StrCat(std::string_view(raw.data(), raw.size()), body);
    EXPECT_THAT(BackingWrite(device_, bytes.data(), bytes.size()),
                IsOkAndHolds(bytes.size()));
  }

  const std::string mountpoint_;
  const FileDescriptor device_;
  FuseReadBuffer buffer_;  // the serving thread's
  absl::Mutex mutex_;
  Answers answers_ ABSL_GUARDED_BY(mutex_);
  // The files and directories opened whose RELEASE is not answered yet.
  int open_files_ ABSL_GUARDED_BY(mutex_) = 0;
  bool serving_goes_on_ ABSL_GUARDED_BY(mutex_) = true;
  std::vector<std::string> records_ ABSL_GUARDED_BY(mutex_);
  // Last, so that it starts once the members it uses are made.
  std::thread serving_;
};

// "ok" or the errno's name.
std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  return std::string(ErrnoToErrorName(StatusToErrno(status)));
}

// ---------------------------------------------------------------------------
// A SETATTR with a mode is a chmod
//
// The kernel takes setuid and setgid away itself at a write, a fallocate, a
// truncate and a chown (fs/attr.c:notify_change makes a mode of
// ATTR_KILL_SUID). Under FUSE_HANDLE_KILLPRIV_V2 fs/fuse/dir.c:fuse_setattr
// takes that mode out again, for the server to clear the bits. So dcfs runs a
// mode that it is sent as the caller, and clears the bits as root where none
// is. Were a removal sent with a mode, a writer who does not own the file would
// be refused its write; were a chmod sent as something else, dcfs would do it
// as root for whoever asks.
// ---------------------------------------------------------------------------

// The SETATTRs of `change` of the setuid and setgid file, by alice, who owns it
// and holds no capability.
std::string SetattrsOf(
    absl::FunctionRef<absl::Status(const std::string &file)> change) {
  absl::StatusOr<std::unique_ptr<Server>> server = Server::Mount("setattrs");
  if (!server.ok()) return absl::StrCat(server.status());
  std::string file = (*server)->In("f");
  absl::StatusOr<std::string> outcome = InChild(
      [&]() -> absl::StatusOr<std::string> { return Outcome(change(file)); },
      Identity{.uid = kAliceUid, .gid = kAliceGid, .groups = {kAliceGid}});
  std::vector<std::string> setattrs;
  for (std::string &record : (*server)->Take()) {
    if (record.starts_with("SETATTR")) setattrs.push_back(std::move(record));
  }
  return absl::StrCat(outcome.ok() ? *outcome : absl::StrCat(outcome.status()),
                      ": ", absl::StrJoin(setattrs, ", "));
}

TEST(FuseSetattrFactsTest, OnlyAChmodSendsAMode) {
  constexpr mode_t kAsked = 0600;
  constexpr off_t kShorter = 4;
  constexpr auto kSame = static_cast<uid_t>(-1);
  auto open = [](const std::string &file, int flags) {
    return BackingOpenat(DirFd::kCwd, file, O_WRONLY | flags);
  };
  EXPECT_EQ(SetattrsOf([&](const std::string &file) {
              return BackingFchmodat(DirFd::kCwd, file, kAsked, 0);
            }),
            "ok: SETATTR mode");
  EXPECT_EQ(SetattrsOf([&](const std::string &file) -> absl::Status {
              ASSIGN_OR_RETURN(FileDescriptor fd, open(file, 0));
              return BackingWrite(fd, "w", 1).status();
            }),
            "ok: SETATTR");
  EXPECT_EQ(SetattrsOf([&](const std::string &file) -> absl::Status {
              ASSIGN_OR_RETURN(FileDescriptor fd, open(file, 0));
              return BackingFallocate(fd, 0, 0, kShorter);
            }),
            "ok: SETATTR");
  EXPECT_EQ(SetattrsOf([&](const std::string &file) {
              return BackingTruncate(file, kShorter);
            }),
            "ok: SETATTR size kill_suidgid");
  EXPECT_EQ(SetattrsOf([&](const std::string &file) -> absl::Status {
              ASSIGN_OR_RETURN(FileDescriptor fd, open(file, 0));
              return BackingFtruncate(fd, kShorter);
            }),
            "ok: SETATTR size kill_suidgid");
  EXPECT_EQ(SetattrsOf([&](const std::string &file) {
              return open(file, O_TRUNC).status();
            }),
            "ok: SETATTR size kill_suidgid");
  EXPECT_EQ(SetattrsOf([&](const std::string &file) {
              return BackingFchownat(DirFd::kCwd, file, kSame, kAliceGid, 0);
            }),
            "ok: SETATTR gid kill_suidgid");
  EXPECT_EQ(SetattrsOf([&](const std::string &file) {
              return BackingFchownat(DirFd::kCwd, file, kSame,
                                     static_cast<gid_t>(-1), 0);
            }),
            "ok: SETATTR");
}

// Root with CAP_CHOWN alone chowns alice's setuid and setgid file. Natively
// fs/attr.c:notify_change makes the loss of those bits a change of mode, which
// setattr_prepare refuses to anyone but the owner and a holder of CAP_FOWNER.
// On FUSE that mode is gone before it is asked (fs/fuse/dir.c:fuse_setattr), so
// the request comes, and the server alone can refuse: that a SETATTR came says
// nothing of its caller's CAP_FOWNER.
TEST(FuseSetattrFactsTest, AChownThatClearsSetuidIsNotAskedOfTheCaller) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Server> server, Server::Mount("chowns"));
  std::string native = absl::StrCat(TestTmp(), "/chowns-native");
  ASSERT_THAT(WriteFile(native), IsOk());
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, native, kAliceUid, kAliceGid, 0),
              IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, native, kSetidMode, 0), IsOk());
  auto chown_holding = [](const std::string &file, uid_t to,
                          std::span<const int> held) {
    return InChild([&]() -> absl::StatusOr<std::string> {
      syscalls::CapabilitySets sets;
      for (int capability : held) {
        sets.effective.Add(capability);
        sets.permitted.Add(capability);
      }
      RETURN_IF_ERROR(syscalls::capset(sets));
      return Outcome(
          BackingFchownat(DirFd::kCwd, file, to, static_cast<gid_t>(-1), 0));
    });
  };
  std::string served = server->In("f");
  constexpr auto kSame = static_cast<uid_t>(-1);
  constexpr std::array kChown = {CAP_CHOWN};
  constexpr std::array kAndFowner = {CAP_CHOWN, CAP_FOWNER};
  for (auto [to, sent] :
       {std::pair<uid_t, std::string_view>(kSame, "SETATTR"),
        std::pair<uid_t, std::string_view>(0, "SETATTR uid kill_suidgid")}) {
    SCOPED_TRACE(sent);
    server->Take();
    EXPECT_THAT(chown_holding(native, to, kChown), IsOkAndHolds("EPERM"));
    EXPECT_THAT(chown_holding(served, to, kChown), IsOkAndHolds("ok"));
    EXPECT_THAT(server->Take(), testing::Contains(sent));
  }
  EXPECT_THAT(chown_holding(native, 0, kAndFowner), IsOkAndHolds("ok"));
}

// The kernel judges a chmod by the owner it holds (fs/attr.c:setattr_prepare),
// and asks for no attributes first, though their timeout has ended: so an old
// owner's may reach the server, and dcfs has the backing judge it again.
TEST(FuseSetattrFactsTest, AChmodIsJudgedByTheOwnerHeldAndNothingIsAsked) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Server> server, Server::Mount("judged"));
  std::string file = server->In("f");
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::kCwd, file, O_PATH));
  auto chmod_by = [&](uid_t uid) {
    server->Take();
    return InChild(
        [&]() -> absl::StatusOr<std::string> {
          return Outcome(BackingFchmodat(DirFd::kCwd, file, S_IRUSR, 0));
        },
        Identity{.uid = uid, .gid = kBobGid, .groups = {}});
  };
  EXPECT_THAT(chmod_by(kAliceUid), IsOkAndHolds("ok"));
  EXPECT_THAT(server->Take(), ElementsAre("SETATTR mode"));
  EXPECT_THAT(chmod_by(kBobUid), IsOkAndHolds("EPERM"));
  EXPECT_THAT(server->Take(), IsEmpty());
}

// ---------------------------------------------------------------------------
// What a LOOKUP's answer does to a mount on the name
//
// A mkdir of a name asks for it again, whatever the entry's timeout
// (LOOKUP_EXCL, fs/fuse/dir.c:fuse_dentry_revalidate). For an error but ENOMEM
// and EINTR, and for another object, that says the entry is invalid, and
// fs/namei.c:lookup_dcache has d_invalidate detach what is mounted there.
// ---------------------------------------------------------------------------

// What a mkdir of "d", with a tmpfs mounted on it, says when the LOOKUP it
// sends is answered so, and whether the tmpfs is still there.
std::string MkdirOverAMount(const Answers &answers) {
  constexpr std::string_view kOnTop = "/on_top";
  absl::StatusOr<std::unique_ptr<Server>> server = Server::Mount("over_mount");
  if (!server.ok()) return absl::StrCat(server.status());
  std::string dir = (*server)->In("d");
  absl::Status mounted = BackingMount("tmpfs", dir, "tmpfs", 0, nullptr);
  if (mounted.ok()) mounted = WriteFile(absl::StrCat(dir, kOnTop));
  if (!mounted.ok()) return absl::StrCat(mounted);
  (*server)->Take();
  (*server)->Set(answers);
  std::string outcome = Outcome(Mkdir(dir));
  EXPECT_THAT((*server)->Take(), testing::Contains("LOOKUP d"));
  (*server)->Set({});
  if (!BackingFstatat(DirFd::kCwd, absl::StrCat(dir, kOnTop), 0).ok()) {
    return absl::StrCat(outcome, ", detached");
  }
  EXPECT_THAT(BackingUmount2(dir, 0), IsOk());
  return absl::StrCat(outcome, ", mounted");
}

TEST(FuseRevalidateFactsTest, AFailedLookupDetachesWhatIsMountedOnTheName) {
  EXPECT_EQ(MkdirOverAMount({}), "EEXIST, mounted");
  EXPECT_EQ(MkdirOverAMount({.dir_attr_timeout = 0}), "EEXIST, mounted");
  EXPECT_EQ(MkdirOverAMount({.lookup_error = EIO}), "EIO, detached");
  EXPECT_EQ(MkdirOverAMount({.lookup_error = ENOSPC}), "ENOSPC, detached");
  EXPECT_EQ(MkdirOverAMount({.lookup_error = ESTALE}), "ESTALE, detached");
  EXPECT_EQ(MkdirOverAMount({.lookup_error = ENOMEM}), "ENOMEM, mounted");
  EXPECT_EQ(MkdirOverAMount({.lookup_error = EINTR}), "EINTR, mounted");
  // Another object of the same number.
  EXPECT_EQ(MkdirOverAMount({.generation = 2}), "EEXIST, detached");
}

// ---------------------------------------------------------------------------
// An op that was answered ENOSYS is asked for no more
//
// The kernel takes it for one the server does not have (fc->no_fsync and
// no_flush, fs/fuse/file.c:fuse_fsync and fuse_flush; no_getxattr,
// fs/fuse/xattr.c:fuse_getxattr): an fsync and a close then succeed without the
// server, and an xattr is EOPNOTSUPP. So no backing call's ENOSYS may reach it.
// ---------------------------------------------------------------------------

// What `op` of "f" says and the `request`s it sends, twice, on a mount that
// answers it with `error`.
std::string Twice(std::string_view request, int error,
                  absl::FunctionRef<absl::Status(const std::string &file)> op) {
  absl::StatusOr<std::unique_ptr<Server>> server = Server::Mount("twice");
  if (!server.ok()) return absl::StrCat(server.status());
  (*server)->Set({.op_error = error});
  std::vector<std::string> said;
  for (int i = 0; i < 2; ++i) {
    std::string outcome = Outcome(op((*server)->In("f")));
    said.push_back(absl::StrCat(outcome, " after ",
                                absl::c_count((*server)->Take(), request)));
  }
  return absl::StrJoin(said, ", ");
}

TEST(FuseEnosysFactsTest, AnOpAnsweredEnosysIsAskedForNoMore) {
  auto open = [](const std::string &file) {
    return BackingOpenat(DirFd::kCwd, file, O_RDWR);
  };
  auto fsync = [&](const std::string &file) -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor fd, open(file));
    return BackingFsync(fd);
  };
  EXPECT_EQ(Twice("FSYNC", ENOSYS, fsync), "ok after 1, ok after 0");
  EXPECT_EQ(Twice("FSYNC", EOPNOTSUPP, fsync),
            "EOPNOTSUPP after 1, EOPNOTSUPP after 1");
  auto close = [&](const std::string &file) -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor fd, open(file));
    return fd.Close();
  };
  EXPECT_EQ(Twice("FLUSH", ENOSYS, close), "ok after 1, ok after 0");
  EXPECT_EQ(Twice("FLUSH", EOPNOTSUPP, close),
            "EOPNOTSUPP after 1, EOPNOTSUPP after 1");
  auto getxattr = [](const std::string &file) {
    char value = 0;
    return BackingGetxattr(file, kXattr, &value, 1).status();
  };
  EXPECT_EQ(Twice("GETXATTR", ENOSYS, getxattr),
            "EOPNOTSUPP after 1, EOPNOTSUPP after 0");
  EXPECT_EQ(Twice("GETXATTR", EOPNOTSUPP, getxattr),
            "EOPNOTSUPP after 1, EOPNOTSUPP after 1");
}

// ---------------------------------------------------------------------------
// Attributes with a timeout of 0 let nobody in
//
// fs/fuse/dir.c:fuse_permission asks for attributes whose timeout has ended
// before it looks at the mode, and gives the GETATTR's error to the walk; in an
// RCU walk fuse_perm_getattr says -ECHILD, and the walk is done again. So the
// old attributes that dcfs answers a LOOKUP with decide nothing.
// ---------------------------------------------------------------------------

TEST(FusePermissionFactsTest, AWalkAsksForAttributesWhoseTimeoutHasEnded) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Server> server, Server::Mount("walk"));
  std::string below = server->In("d/x");
  auto walk = [&] {
    return StatusToErrno(BackingFstatat(DirFd::kCwd, below).status());
  };
  // The control: with a timeout that lasts, only the name is asked for.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir,
      BackingOpenat(DirFd::kCwd, server->In("d"), O_PATH | O_DIRECTORY));
  server->Take();
  EXPECT_EQ(walk(), ENOENT);
  EXPECT_THAT(server->Take(), ElementsAre("LOOKUP x"));

  // The mkdir's LOOKUP brings the timeout of 0.
  server->Set({.dir_attr_timeout = 0});
  ASSERT_EQ(StatusToErrno(Mkdir(server->In("d"))), EEXIST);
  server->Take();
  EXPECT_EQ(walk(), ENOENT);
  EXPECT_THAT(server->Take(), ElementsAre("GETATTR 2", "LOOKUP x"));

  server->Set({.getattr_error = EIO, .dir_attr_timeout = 0});
  EXPECT_EQ(walk(), EIO);
  EXPECT_THAT(server->Take(), ElementsAre("GETATTR 2"));
  // From a descriptor that was open before.
  EXPECT_EQ(StatusToErrno(BackingOpenat(dir, "x", O_RDONLY).status()), EIO);
  EXPECT_THAT(server->Take(), ElementsAre("GETATTR 2"));
  // A stat asks too, but for one that says it need not.
  EXPECT_EQ(StatusToErrno(BackingFstat(dir).status()), EIO);
  EXPECT_THAT(server->Take(), ElementsAre("GETATTR 2"));
  EXPECT_THAT(BackingStatx(dir, "", AT_EMPTY_PATH | AT_STATX_DONT_SYNC,
                           STATX_BASIC_STATS),
              IsOk());
  EXPECT_THAT(server->Take(), IsEmpty());
}

}  // namespace
}  // namespace dcfs
