// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What two requests share in DirCacheFS (shared_memory_guest_test.bzl of
// bedrock): cached ones beside each other, and each beside a change.

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <sys/stat.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/shared_memory.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/disk_counters.h"
#include "dcfs/fuse_dispatch.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interrupts.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/session_loop.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/observers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

// The CPU that the calling thread takes itself to be on.
thread_local int thread_cpu = 0;

}  // namespace

// In place of libc's. The guest has one CPU, and dcfs keeps some things for
// each CPU, which two requests on two CPUs do not share.
extern "C" int ThreadCpu() noexcept asm("sched_getcpu");
extern "C" int ThreadCpu() noexcept { return thread_cpu; }

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// What a thread of the test has for itself. Its requests are of its own file,
// or of its own directory.
struct Own {
  std::string name;
  InodeId file = kRootInode;
  InodeId directory = kRootInode;
  int created = 0;
  // For a request that is not the same again for the same file: files that the
  // kernel has looked up once, one for each turn.
  std::vector<InodeId> files;
  // Even numbers for the first thread, and odd ones for the second.
  uint64_t unique = 0;
  // The last reply.
  struct fuse_out_header header = {};
  std::string payload;
};

// Nobody reads the device here.
class NoMessages final : public MessageSource {
 public:
  explicit NoMessages(FileDescriptor device) : device_(std::move(device)) {}
  const FileDescriptor &fd() const override { return device_; }
  absl::StatusOr<size_t> Read(std::span<char> /*buffer*/) override {
    return UnimplementedErrorBuilder() << "No message is read here";
  }

 private:
  FileDescriptor device_;
};

// Each reply goes to the thread that asked. Both have the fixture's `replies_`
// for theirs, and what the test itself shares is not to be in the list.
class ReplyToOwner final : public ReplySink {
 public:
  explicit ReplyToOwner(std::span<Own> owners) : owners_(owners) {}
  absl::Status Write(std::span<const struct iovec> parts) override {
    std::string reply;
    for (const struct iovec &part : parts) {
      reply.append(static_cast<const char *>(part.iov_base), part.iov_len);
    }
    struct fuse_out_header header = {};
    CHECK_GE(reply.size(), sizeof(header));
    ReadBytes(reply, header);
    // A notification, which answers no request.
    if (header.unique == 0) return absl::OkStatus();
    Own &own = owners_[header.unique % owners_.size()];
    CHECK_EQ(own.unique, header.unique);
    own.header = header;
    own.payload = reply.substr(sizeof(header));
    return absl::OkStatus();
  }

 private:
  std::span<Own> owners_;
};

// The daemon's one loop, as main.cc makes it, but for what comes before a
// request and after it: it polls and reads no device, so the buffer of the
// messages is not in the list, and it has no end check.
struct Session {
  Session(DirCacheFS &fs, FileDescriptor device, std::span<Own> owners)
      : source(std::move(device)), sink(owners), dispatch(fs) {}

  NoMessages source;
  ReplyToOwner sink;
  FuseDispatch dispatch;
  TerminationFlag termination;
  uint64_t served_unique = 0;
  SessionLoop loop{source,   served_unique, sink,
                   dispatch, termination,   NoProcDir()};
};

class SharedMemoryGuest : public DirCacheFSTest {
 protected:
  void Share(std::string_view pair) {
    std::pair<std::string_view, std::string_view> kinds =
        absl::StrSplit(pair, '+');
    ASSERT_NO_FATAL_FAILURE(MakeFiles(0, kinds.first));
    ASSERT_NO_FATAL_FAILURE(MakeFiles(1, kinds.second));
    Start();
    // As in the daemon: no checker, whose hooks are the test's.
    Observe(ctx_, &NoProtocolEvents());
    observers_->Remove(checker_.get());
    checker_.reset();
    HarnessDb() = nullptr;
    ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                         BackingOpenat(DirFd::Cwd(), "/dev/null", O_RDWR));
    session_ = std::make_unique<Session>(*fs_, std::move(device), own_);
    BeAsInTheDaemon();
    Ask(own_.front(), FUSE_INIT, InodeId{0}, init_body_);
    ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
    for (size_t i = 0; i < own_.size(); ++i) {
      ASSERT_OK_AND_ASSIGN(own_.at(i).directory,
                           Id(absl::StrCat("directory", i)));
      ASSERT_THAT(ListAndProbe(ctx_, own_.at(i).directory), IsOk());
      auto [reply, entry] = Lookup(kRootInode, own_.at(i).name);
      ASSERT_EQ(reply.error, 0);
      own_.at(i).file = static_cast<InodeId>(entry.nodeid);
      if (IsOnce(i == 0 ? kinds.first : kinds.second)) {
        ASSERT_NO_FATAL_FAILURE(LookUpFiles(own_.at(i)));
      }
    }
    bedrock::AnswerInTurn([&](int thread) -> absl::AnyInvocable<void()> {
      thread_cpu = thread;
      return
          [this, &own = own_.at(static_cast<size_t>(thread)),
           kind = thread == 0 ? kinds.first : kinds.second] { Do(kind, own); };
    });
    ctx_.interrupts = &NoInterrupts();
    ctx_.kernel_cache = &NoKernelCache();
    // Before the DirCacheFS that it serves.
    session_.reset();
  }

 private:
  // Whether a request of `kind` is another one the second time: an OPEN of a
  // file that is open does less.
  static bool IsOnce(std::string_view kind) {
    return kind == "open" || kind == "open_to_write" || kind == "forget";
  }

  // In the source: what thread `i`, which makes requests of `kind`, has.
  void MakeFiles(size_t i, std::string_view kind) {
    Own &own = own_.at(i);
    own.unique = i;
    own.name = absl::StrCat("own", i);
    WriteFile(Path(own.name));
    std::string directory = absl::StrCat("directory", i);
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(directory), kDirMode),
                IsOk());
    for (std::string_view name : {"a", "b", "c"}) {
      WriteFile(Path(absl::StrCat(directory, "/", name)));
    }
    if (!IsOnce(kind)) return;
    std::string turns = absl::StrCat(own.name, "turns");
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(turns), kDirMode), IsOk());
    for (int turn = 0; turn < kFiles; ++turn) {
      WriteFile(Path(absl::StrCat(turns, "/", turn)));
    }
  }

  // What main.cc gives dcfs besides: the loop, the sync timer and the counters
  // of the disks, which do nothing here.
  void BeAsInTheDaemon() {
    ctx_.interrupts = &session_->loop;
    ctx_.kernel_cache = &session_->loop;
    fs_->UseSyncTimer([](absl::Duration) {});
    ASSERT_OK_AND_ASSIGN(absl::Time now, ctx_.now().ToStatusOr());
    fs_->spinups().WatchDisks(
        []() -> absl::StatusOr<DiskIos> { return DiskIos(); }, now);
  }

  // At least as many as AnswerInTurn has each thread answer.
  static constexpr int kFiles = 8;

  void LookUpFiles(Own &own) {
    ASSERT_OK_AND_ASSIGN(InodeId turns, Id(absl::StrCat(own.name, "turns")));
    ASSERT_THAT(ListAndProbe(ctx_, turns), IsOk());
    for (int turn = 0; turn < kFiles; ++turn) {
      auto [reply, entry] = Lookup(turns, absl::StrCat(turn));
      ASSERT_EQ(reply.error, 0);
      own.files.push_back(static_cast<InodeId>(entry.nodeid));
    }
  }

  // A file of `own`'s that no turn had yet.
  static InodeId Next(Own &own) {
    CHECK(!own.files.empty());
    InodeId file = own.files.back();
    own.files.pop_back();
    return file;
  }

  void Open(Own &own, InodeId file, int flags) {
    std::string body;
    struct fuse_open_in in = {};
    in.flags = static_cast<uint32_t>(flags);
    AppendBytes(body, in);
    Ask(own, FUSE_OPEN, file, body);
  }

  // Has the kernel let go of a file that it has looked up once.
  void Forget(Own &own) {
    std::string body;
    AppendBytes(body, fuse_forget_in{.nlookup = 1});
    own.unique += own_.size();
    // It has no reply.
    session_->loop.ServeMessage(RequestMessage(
        own.unique, FUSE_FORGET, static_cast<uint64_t>(Next(own)), body, 0, 0));
  }

  void Do(std::string_view kind, Own &own) {
    std::string body;
    if (kind == "getattr") {
      AppendBytes(body, fuse_getattr_in{});
      Ask(own, FUSE_GETATTR, own.file, body);
    } else if (kind == "lookup") {
      Ask(own, FUSE_LOOKUP, own.directory, std::string_view("a\0", 2));
    } else if (kind == "open") {
      Open(own, Next(own), O_RDONLY);
    } else if (kind == "open_to_write") {
      Open(own, Next(own), O_RDWR);
    } else if (kind == "forget") {
      Forget(own);
    } else if (kind == "opendir") {
      AppendBytes(body, fuse_open_in{});
      Ask(own, FUSE_OPENDIR, own.directory, body);
    } else if (kind == "readdirplus") {
      struct fuse_read_in in = {};
      in.size = kPageBytes;
      AppendBytes(body, in);
      Ask(own, FUSE_READDIRPLUS, own.directory, body);
      // With `.` and `..`.
      constexpr size_t kNames = 5;
      CHECK_GE(own.payload.size(), kNames * FUSE_NAME_OFFSET_DIRENTPLUS);
    } else if (kind == "create") {
      struct fuse_create_in in = {};
      in.flags = O_RDWR;
      in.mode = S_IFREG | kFileMode;
      AppendBytes(body, in);
      absl::StrAppend(&body, "new", own.created++);
      body.push_back('\0');
      Ask(own, FUSE_CREATE, own.directory, body);
    } else {
      LOG(FATAL) << kind;
    }
  }

  // Has dcfs answer a request of `own`'s, which must not fail.
  void Ask(Own &own, uint32_t opcode, InodeId id, std::string_view body) {
    own.unique += own_.size();
    session_->loop.ServeMessage(RequestMessage(
        own.unique, opcode, static_cast<uint64_t>(id), body, 0, 0));
    CHECK_EQ(own.header.unique, own.unique);
    CHECK_EQ(own.header.error, 0);
  }

  std::array<Own, 2> own_;
  absl_nullable std::unique_ptr<Session> session_;
};

// No proof: tried none. What is claimed is of two programs, one of which runs
// in a guest under valgrind, and no prover here runs either.
TEST_F(SharedMemoryGuest, PrintsWhatIsShared) {
  bedrock::PrintSharedMemory([&](std::string_view pair) { Share(pair); });
}

}  // namespace
}  // namespace dcfs
