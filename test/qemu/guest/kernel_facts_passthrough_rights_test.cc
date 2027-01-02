// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What FUSE passthrough does with the rights of whoever opens and writes, and
// which opens an inode in passthrough takes (F3199: a passthrough write runs
// with the credentials that registered the backing file, and the kernel takes
// one backing file per inode). A FUSE server of the test's own on /dev/fuse
// (no dcfs): it serves one file `f`, registers its backing file with the
// credentials the test picks, and answers each OPEN as the test says. Kernel
// citations are path:symbol (Linux v7.3-rc7; the same code in v6.12 and
// v6.18 unless said).

// No proof: tried crux-llvm and TLA+, which cannot execute the Linux kernel's
// FUSE passthrough and flush paths; only running the calls shows it.
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fuse.h>
#include <linux/quota.h>
#include <sched.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/mman.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/wait.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <future>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_fuse_backing_open.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "fusewire/testonly/fuse_read_buffer.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::IsEmpty;

constexpr uint64_t kRootNode = FUSE_ROOT_ID;
constexpr uint64_t kFileNode = 2;
constexpr uint64_t kEmptyDirNode = 3;
constexpr uint64_t kOtherDirNode = 4;
constexpr uint64_t kHandle = 7;
// dcfs's own (fusewire/init_choice.h: kMaxWritePages, ReadBufferSize), so
// that a WRITE here is as large as one that dcfs would get.
constexpr uint16_t kMaxPages = 256;
constexpr uint32_t kMaxWrite = uint32_t{kMaxPages} * 4096;
constexpr size_t kReadBuffer = size_t{kMaxWrite} + 4096;
constexpr int kFlags2Shift = 32;
constexpr size_t kBlock = 4096;
// A filesystem uid that is nobody's: ext4's reserve (resuid) is root's by
// default, and the real users here are 0, 1000 and 1001.
constexpr uid_t kMarkerUid = 4242;
constexpr mode_t kAnyone = 0777;
// chosen: longer than a test runs, so that a name is looked up once.
constexpr uint64_t kEntrySeconds = 1000000;
// The bytes of the short texts that tests write, and where a second one goes.
constexpr size_t kText = 4;

// The credentials a thread registers a backing file with: root's, but for the
// fsuid and CAP_SYS_RESOURCE, which the reserve and the quota limits turn on.
struct Registrar {
  uid_t fsuid = 0;
  bool sys_resource = true;
};
constexpr Registrar kMarkerWithout = {.fsuid = kMarkerUid,
                                      .sys_resource = false};

// Takes CAP_SYS_RESOURCE from the calling thread.
absl::Status DropSysResource() {
  ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
  sets.effective.Remove(CAP_SYS_RESOURCE);
  sets.permitted.Remove(CAP_SYS_RESOURCE);
  return syscalls::capset(sets);
}

// "ok", or the errno's name.
std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

// How the server answers one OPEN: the flags of the reply and the backing id.
struct OpenAnswer {
  uint32_t open_flags = 0;
  std::optional<int32_t> backing_id;
};

// What a READ request that reached the server said.
struct ReadSeen {
  uint64_t offset = 0;
  uint32_t size = 0;
};

// What a WRITE request that reached the server said.
struct WriteSeen {
  uint64_t offset = 0;
  uint32_t size = 0;
  uint32_t write_flags = 0;
};

class PassthroughServer {
 public:
  // Mounts a FUSE file system of one file `f`, backed by `backing_path`, an
  // existing regular file, and answers its INIT with passthrough on and
  // FUSE_HANDLE_KILLPRIV_V2 when `killpriv`.
  static absl::StatusOr<std::unique_ptr<PassthroughServer>> Start(
      std::string_view name, std::string_view backing_path, bool killpriv) {
    ASSIGN_OR_RETURN(std::string mountpoint,
                     MakeTempDirectory(TestTmp(), name));
    ASSIGN_OR_RETURN(
        FileDescriptor device,
        BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR | O_NONBLOCK));
    std::string data =
        absl::StrCat(FuseMountData(device), ",default_permissions,allow_other");
    RETURN_IF_ERROR(BackingMount(std::string(name).c_str(), mountpoint, "fuse",
                                 0, data.c_str()));
    ASSIGN_OR_RETURN(FuseReadBuffer buffer,
                     FuseReadBuffer::OfSize(kReadBuffer));
    ASSIGN_OR_RETURN(
        FileDescriptor backing,
        BackingOpenat(DirFd::kCwd, backing_path, O_RDWR | O_CLOEXEC));
    std::unique_ptr<PassthroughServer> server(new PassthroughServer(
        std::move(mountpoint), std::string(backing_path), std::move(device),
        std::move(buffer), std::move(backing)));
    RETURN_IF_ERROR(server->AnswerInit(killpriv));
    return server;
  }

  PassthroughServer(const PassthroughServer &) = delete;
  PassthroughServer &operator=(const PassthroughServer &) = delete;
  PassthroughServer(PassthroughServer &&) = delete;
  PassthroughServer &operator=(PassthroughServer &&) = delete;

  ~PassthroughServer() {
    EXPECT_THAT(Serve([this] { return BackingUmount2(mountpoint_, 0); }),
                IsOk());
  }

  std::string In(std::string_view name) const {
    return absl::StrCat(mountpoint_, "/", name);
  }

  // Registers the backing file from a thread that has the credentials `as`
  // (FUSE_DEV_IOC_BACKING_OPEN keeps the registering thread's credentials:
  // fs/fuse/backing.c:fuse_backing_open), and CAP_SYS_ADMIN, which the ioctl
  // itself needs. `open_flags` is the access mode of the registered fd.
  absl::StatusOr<int32_t> Register(Registrar as,
                                   int open_flags = O_RDWR) const {
    std::future<absl::StatusOr<int32_t>> id =
        std::async(std::launch::async, [&]() -> absl::StatusOr<int32_t> {
          RETURN_IF_ERROR(syscalls::setfsuid(as.fsuid));
          if (!as.sys_resource) RETURN_IF_ERROR(DropSysResource());
          ASSIGN_OR_RETURN(FileDescriptor file,
                           BackingOpenat(DirFd::kCwd, backing_path_,
                                         open_flags | O_CLOEXEC));
          return BackingIoctl<FUSE_DEV_IOC_BACKING_OPEN>(device_, file);
        });
    return id.get();
  }

  const FileDescriptor &device() const { return device_; }

  // Answers requests on /dev/fuse until `stop_fd` becomes readable.
  absl::Status ServeUntil(const FileDescriptor &stop_fd) {
    while (true) {
      syscalls::PollEntry fds[] = {{.fd = device_, .events = POLLIN},
                                   {.fd = stop_fd, .events = POLLIN}};
      ASSIGN_OR_RETURN(int polled,
                       syscalls::poll(fds, absl::InfiniteDuration()));
      (void)polled;
      if (fds[0].revents != 0) {
        if (!ReadAndAnswer()) break;
        continue;
      }
      if (fds[1].revents != 0) return absl::OkStatus();
    }
    return InternalErrorBuilder() << "FUSE device ended before stop_fd";
  }

  // Reads one queued request from /dev/fuse without replying to it yet.
  absl::StatusOr<std::string> ReadOne() {
    ASSIGN_OR_RETURN(std::span<const char> read, buffer_.Read(device_));
    return std::string(read.data(), read.size());
  }

  // Answers a request previously read with ReadOne().
  void AnswerMessage(const std::string &message) { Answer(message); }

  // Reads and answers one queued request from /dev/fuse, returning its opcode.
  absl::StatusOr<uint32_t> AnswerOne() {
    ASSIGN_OR_RETURN(std::string message, ReadOne());
    uint32_t opcode =
        Load<fuse_in_header>(std::span<const char>(message)).opcode;
    Answer(message);
    return opcode;
  }

  // Reads and answers every request currently queued on /dev/fuse.
  absl::StatusOr<std::vector<uint32_t>> DrainPending() {
    std::vector<uint32_t> opcodes;
    while (true) {
      absl::StatusOr<std::span<const char>> read = buffer_.Read(device_);
      if (!read.ok() && StatusToErrno(read.status()) == EAGAIN) return opcodes;
      RETURN_IF_ERROR(read.status());
      std::string message(read->data(), read->size());
      uint32_t opcode =
          Load<fuse_in_header>(std::span<const char>(message)).opcode;
      Answer(message);
      opcodes.push_back(opcode);
    }
  }

  // The answers to the next OPENs, in order; an OPEN after them is refused.
  void AnswerOpens(std::vector<OpenAnswer> answers) {
    opens_.assign(answers.begin(), answers.end());
  }
  // Answers each READ from here on with `error`, or with its data for 0.
  void AnswerReadsWith(int error) { read_error_ = error; }
  const std::vector<WriteSeen> &writes() const { return writes_; }
  const std::vector<ReadSeen> &reads() const { return reads_; }
  size_t getattrs() const { return getattrs_; }
  // How many requests of each opcode (FUSE_*) the server has answered.
  const absl::btree_map<uint32_t, size_t> &opcodes() const { return opcodes_; }

  // Runs `action`, which returns a Status or a StatusOr, on a thread of its
  // own and answers the kernel's requests until it returns; its result.
  template <typename Action>
  std::invoke_result_t<Action &> Serve(Action action) {
    using Result = std::invoke_result_t<Action &>;
    ASSIGN_OR_RETURN(FileDescriptor done, syscalls::eventfd(0));
    std::future<Result> result =
        std::async(std::launch::async, [&]() -> Result {
          Result outcome = action();
          EXPECT_THAT(syscalls::eventfd_write(done, 1), IsOk());
          return outcome;
        });
    while (true) {
      syscalls::PollEntry fds[] = {{.fd = device_, .events = POLLIN},
                                   {.fd = done, .events = POLLIN}};
      absl::StatusOr<int> polled =
          syscalls::poll(fds, absl::InfiniteDuration());
      if (!polled.ok()) {
        ADD_FAILURE() << polled.status();
        break;
      }
      if (fds[0].revents != 0) {
        if (!ReadAndAnswer()) break;
        continue;
      }
      if (fds[1].revents != 0) break;
    }
    return result.get();
  }

 private:
  PassthroughServer(std::string mountpoint, std::string backing_path,
                    FileDescriptor device, FuseReadBuffer buffer,
                    FileDescriptor backing)
      : mountpoint_(std::move(mountpoint)),
        backing_path_(std::move(backing_path)),
        device_(std::move(device)),
        buffer_(std::move(buffer)),
        backing_(std::move(backing)) {}

  absl::Status AnswerInit(bool killpriv) {
    while (true) {
      ASSIGN_OR_RETURN(short ready, syscalls::poll(device_, POLLIN, -1));
      (void)ready;
      absl::StatusOr<std::span<const char>> read = buffer_.Read(device_);
      if (!read.ok() && StatusToErrno(read.status()) == EAGAIN) continue;
      RETURN_IF_ERROR(read.status());
      auto header = Load<fuse_in_header>(*read);
      if (header.opcode != FUSE_INIT) {
        return InternalErrorBuilder() << "the first request is not INIT";
      }
      auto in = Load<fuse_init_in>(read->subspan(sizeof header));
      fuse_init_out out = {};
      out.major = FUSE_KERNEL_VERSION;
      out.minor = in.minor;
      // FUSE_PARALLEL_DIROPS: no mutex of FUSE's own on a directory, so that
      // what waits there waits for the VFS's lock.
      out.flags = FUSE_INIT_EXT | FUSE_MAX_PAGES | FUSE_PARALLEL_DIROPS |
                  (killpriv ? FUSE_HANDLE_KILLPRIV_V2 : 0);
      out.flags2 = static_cast<uint32_t>(FUSE_PASSTHROUGH >> kFlags2Shift);
      out.max_stack_depth = 1;
      out.max_write = kMaxWrite;
      out.max_pages = kMaxPages;
      out.time_gran = 1;
      Reply(header.unique, 0,
            std::string_view(reinterpret_cast<const char *>(&out), sizeof out));
      return absl::OkStatus();
    }
  }

  // False once the connection is aborted.
  bool ReadAndAnswer() {
    absl::StatusOr<std::span<const char>> read = buffer_.Read(device_);
    if (read.ok()) {
      Answer(std::string(read->data(), read->size()));
      return true;
    }
    if (StatusToErrno(read.status()) == EAGAIN) return true;
    if (StatusToErrno(read.status()) != ENODEV) ADD_FAILURE() << read.status();
    return false;
  }

  void Reply(uint64_t unique, int error, std::string_view body) {
    fuse_out_header header = {};
    header.len = static_cast<uint32_t>(sizeof header + body.size());
    header.error = -error;
    header.unique = unique;
    std::string bytes(reinterpret_cast<const char *>(&header), sizeof header);
    bytes.append(body);
    absl::StatusOr<size_t> written =
        BackingWrite(device_, bytes.data(), bytes.size());
    // ENOENT: the request was interrupted or aborted meanwhile.
    if (!written.ok() && StatusToErrno(written.status()) != ENOENT) {
      ADD_FAILURE() << "reply failed: " << written.status();
    }
  }
  template <typename T>
  void ReplyWith(uint64_t unique, const T &body) {
    Reply(unique, 0,
          std::string_view(reinterpret_cast<const char *>(&body), sizeof body));
  }

  fuse_attr AttrOf(uint64_t node) {
    fuse_attr attr = {};
    attr.ino = node;
    attr.nlink = 1;
    if (node == kRootNode || node == kEmptyDirNode || node == kOtherDirNode) {
      attr.mode = S_IFDIR | kAnyone;
      attr.nlink = 2;
      return attr;
    }
    absl::StatusOr<struct stat> st = BackingFstat(backing_);
    if (!st.ok()) {
      ADD_FAILURE() << st.status();
      return attr;
    }
    attr.mode = st->st_mode;
    attr.uid = st->st_uid;
    attr.gid = st->st_gid;
    attr.size = static_cast<uint64_t>(st->st_size);
    attr.blocks = static_cast<uint64_t>(st->st_blocks);
    return attr;
  }

  void AnswerLookup(const fuse_in_header &header, std::span<const char> body) {
    std::string_view name(body.data());
    uint64_t node = 0;
    if (header.nodeid == kRootNode) {
      if (name == "f") node = kFileNode;
      if (name == "empty") node = kEmptyDirNode;
      if (name == "other") node = kOtherDirNode;
    }
    if (node == 0) {
      Reply(header.unique, ENOENT, "");
      return;
    }
    fuse_entry_out out = {};
    out.nodeid = node;
    out.entry_valid = kEntrySeconds;
    if (node != kFileNode) out.attr_valid = kEntrySeconds;
    out.attr = AttrOf(node);
    ReplyWith(header.unique, out);
  }

  void AnswerOpen(const fuse_in_header &header) {
    if (opens_.empty()) {
      Reply(header.unique, EPERM, "");
      return;
    }
    OpenAnswer answer = opens_.front();
    opens_.pop_front();
    fuse_open_out out = {};
    out.fh = kHandle;
    out.open_flags = answer.open_flags;
    if (answer.backing_id.has_value()) {
      out.open_flags |= FOPEN_PASSTHROUGH;
      out.backing_id = *answer.backing_id;
    }
    ReplyWith(header.unique, out);
  }

  void AnswerRead(const fuse_in_header &header, std::span<const char> body) {
    auto in = Load<fuse_read_in>(body);
    reads_.push_back({.offset = in.offset, .size = in.size});
    if (read_error_ != 0) {
      Reply(header.unique, read_error_, "");
      return;
    }
    std::string data(in.size, '\0');
    absl::StatusOr<size_t> n = BackingPread(backing_, data.data(), data.size(),
                                            static_cast<off_t>(in.offset));
    if (!n.ok()) {
      Reply(header.unique, StatusToErrno(n.status()), "");
      return;
    }
    data.resize(*n);
    Reply(header.unique, 0, data);
  }

  void AnswerWrite(const fuse_in_header &header, std::span<const char> body) {
    auto in = Load<fuse_write_in>(body);
    std::span<const char> data = body.subspan(sizeof in);
    writes_.push_back(
        {.offset = in.offset, .size = in.size, .write_flags = in.write_flags});
    absl::StatusOr<size_t> n = BackingPwrite(backing_, data.data(), in.size,
                                             static_cast<off_t>(in.offset));
    if (!n.ok()) {
      Reply(header.unique, StatusToErrno(n.status()), "");
      return;
    }
    fuse_write_out out = {};
    out.size = static_cast<uint32_t>(*n);
    ReplyWith(header.unique, out);
  }

  void Answer(const std::string &message) {
    std::span<const char> bytes(message);
    auto header = Load<fuse_in_header>(bytes);
    std::span<const char> body = bytes.subspan(sizeof header);
    ++opcodes_[header.opcode];
    switch (header.opcode) {
      case FUSE_LOOKUP:
        AnswerLookup(header, body);
        return;
      case FUSE_GETATTR: {
        ++getattrs_;
        fuse_attr_out out = {};
        if (header.nodeid != kFileNode) out.attr_valid = kEntrySeconds;
        out.attr = AttrOf(header.nodeid);
        ReplyWith(header.unique, out);
        return;
      }
      case FUSE_SETATTR: {
        auto in = Load<fuse_setattr_in>(body);
        if ((in.valid & FATTR_SIZE) != 0) {
          EXPECT_THAT(BackingFtruncate(backing_, static_cast<off_t>(in.size)),
                      IsOk());
        }
        fuse_attr_out out = {};
        out.attr = AttrOf(header.nodeid);
        ReplyWith(header.unique, out);
        return;
      }
      case FUSE_OPEN:
        AnswerOpen(header);
        return;
      case FUSE_READ:
        AnswerRead(header, body);
        return;
      case FUSE_WRITE:
        AnswerWrite(header, body);
        return;
      case FUSE_GETXATTR:
        Reply(header.unique, ENODATA, "");
        return;
      case FUSE_STATFS: {
        fuse_statfs_out out = {};
        out.st.bsize = kBlock;
        out.st.frsize = kBlock;
        ReplyWith(header.unique, out);
        return;
      }
      case FUSE_FORGET:
      case FUSE_BATCH_FORGET:
      case FUSE_INTERRUPT:
        return;
      case FUSE_FLUSH:
      case FUSE_RELEASE:
      case FUSE_FSYNC:
      case FUSE_READDIR:  // The end of the directory.
      case FUSE_RMDIR:
      case FUSE_UNLINK:
      case FUSE_ACCESS:
      case FUSE_DESTROY:
        Reply(header.unique, 0, "");
        return;
      case FUSE_MKDIR:
      case FUSE_CREATE:
        Reply(header.unique, EPERM, "");
        return;
      default:
        Reply(header.unique, ENOSYS, "");
        return;
    }
  }

  const std::string mountpoint_;
  const std::string backing_path_;
  const FileDescriptor device_;
  FuseReadBuffer buffer_;
  const FileDescriptor backing_;
  std::deque<OpenAnswer> opens_;
  std::vector<WriteSeen> writes_;
  std::vector<ReadSeen> reads_;
  int read_error_ = 0;
  size_t getattrs_ = 0;
  absl::btree_map<uint32_t, size_t> opcodes_;
};

// A new file of the test's disk (ext4), world-writable, owned by alice.
absl::StatusOr<std::string> NewBackingFile(std::string_view name) {
  ASSIGN_OR_RETURN(std::string dir, MakeTempDirectory(TestTmp(), name));
  std::string path = absl::StrCat(dir, "/backing");
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_CREAT | O_RDWR, 0666));
  RETURN_IF_ERROR(BackingFchmod(fd, 0666));
  RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, path, kAliceUid, kAliceGid, 0));
  return path;
}

absl::StatusOr<FileDescriptor> OpenFile(std::string_view path, int flags) {
  return BackingOpenat(DirFd::kCwd, path, flags | O_CLOEXEC);
}

// `text` written at `at` through `fd`.
absl::Status WriteText(const FileDescriptor &fd, std::string_view text,
                       off_t at = 0) {
  return BackingPwrite(fd, text.data(), text.size(), at).status();
}

// A pass-through open, a direct one, and a joined one (FOPEN_PASSTHROUGH and
// FOPEN_DIRECT_IO: reads and writes go to the server, mmap to the backing
// file: fs/fuse/file.c:fuse_file_read_iter, fuse_file_mmap).
OpenAnswer Pure(int32_t id) { return {.open_flags = 0, .backing_id = id}; }
OpenAnswer Joined(int32_t id) {
  return {.open_flags = FOPEN_DIRECT_IO, .backing_id = id};
}

// fs/fuse/iomode.c:fuse_file_io_open: an inode with a backing file takes only
// opens that ask for passthrough (EINVAL, which fuse_finish_open's caller
// turns into EIO), a joined open's reads and writes reach the server, and
// the pure open's do not.
TEST(PassthroughRightsFactsTest, OnlyPassthroughOpensJoinAPassthroughInode) {
  ASSERT_OK_AND_ASSIGN(std::string backing, NewBackingFile("joins"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<PassthroughServer> server,
                       PassthroughServer::Start("joins", backing, false));
  ASSERT_OK_AND_ASSIGN(int32_t id, server->Register({}));
  server->AnswerOpens({Pure(id),
                       {.open_flags = FOPEN_DIRECT_IO, .backing_id = {}},
                       {.open_flags = 0, .backing_id = {}},
                       Joined(id)});
  std::string file = server->In("f");
  EXPECT_THAT(server->Serve([&]() -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(FileDescriptor first, OpenFile(file, O_RDWR));
    absl::StatusOr<FileDescriptor> direct = OpenFile(file, O_RDWR);
    std::string direct_outcome = Outcome(direct.status());
    absl::StatusOr<FileDescriptor> cached = OpenFile(file, O_RDWR);
    std::string cached_outcome = Outcome(cached.status());
    ASSIGN_OR_RETURN(FileDescriptor joined, OpenFile(file, O_RDWR));
    RETURN_IF_ERROR(BackingPwrite(first, "pass", 4, 0).status());
    RETURN_IF_ERROR(BackingPwrite(joined, "join", 4, 4).status());
    char buf[8] = {};
    ASSIGN_OR_RETURN(size_t n, BackingPread(first, buf, sizeof buf, 0));
    char again[4] = {};
    ASSIGN_OR_RETURN(size_t m, BackingPread(joined, again, sizeof again, 4));
    return absl::StrCat("direct-only ", direct_outcome, ", cached ",
                        cached_outcome, ", contents ", std::string_view(buf, n),
                        ", joined read ", std::string_view(again, m));
  }),
              IsOkAndHolds("direct-only EIO, cached EIO, contents passjoin, "
                           "joined read join"));
  // Only the joined open's write and read reached the server.
  ASSERT_EQ(server->writes().size(), 1u);
  EXPECT_EQ(server->writes()[0].offset, 4u);
  ASSERT_EQ(server->reads().size(), 1u);
  EXPECT_EQ(server->reads()[0].offset, 4u);
  EXPECT_EQ(server->reads()[0].size, 4u);
}

// fs/fuse/file.c:fuse_flush: a close of an open that was answered with
// FOPEN_NOFLUSH sends no FLUSH, whatever another open of the inode was.
TEST(PassthroughRightsFactsTest, ACloseSendsNoFlushWhereTheOpenSaidSo) {
  ASSERT_OK_AND_ASSIGN(std::string backing, NewBackingFile("noflush"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<PassthroughServer> server,
                       PassthroughServer::Start("noflush", backing, false));
  ASSERT_OK_AND_ASSIGN(int32_t id, server->Register({}));
  server->AnswerOpens(
      {Pure(id), {.open_flags = FOPEN_NOFLUSH, .backing_id = id}});
  auto open = [&] { return OpenFile(server->In("f"), O_RDWR); };
  ASSERT_OK_AND_ASSIGN(FileDescriptor flushed, server->Serve(open));
  ASSERT_OK_AND_ASSIGN(FileDescriptor unflushed, server->Serve(open));
  auto flushes_of = [&](FileDescriptor fd) {
    auto count = [&] {
      auto it = server->opcodes().find(FUSE_FLUSH);
      return it == server->opcodes().end() ? size_t{0} : it->second;
    };
    size_t before = count();
    EXPECT_THAT(server->Serve([&] { return syscalls::close(std::move(fd)); }),
                IsOk());
    return count() - before;
  };
  EXPECT_EQ(flushes_of(std::move(unflushed)), 0u);
  EXPECT_EQ(flushes_of(std::move(flushed)), 1u);
}

// fs/fuse/iomode.c:fuse_inode_uncached_io_start: a second backing file of the
// inode is EBUSY while any passthrough open of it lives (the open fails with
// EIO), and the inode takes another once the last one is closed.
TEST(PassthroughRightsFactsTest, AnotherBackingFileWaitsForTheLastOpen) {
  ASSERT_OK_AND_ASSIGN(std::string backing, NewBackingFile("busy"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<PassthroughServer> server,
                       PassthroughServer::Start("busy", backing, false));
  ASSERT_OK_AND_ASSIGN(int32_t first_id, server->Register({}));
  ASSERT_OK_AND_ASSIGN(int32_t second_id, server->Register({}));
  ASSERT_NE(first_id, second_id);
  server->AnswerOpens({Pure(first_id), Pure(second_id), Pure(second_id)});
  std::string file = server->In("f");
  EXPECT_THAT(server->Serve([&]() -> absl::StatusOr<std::string> {
    std::string refused;
    {
      ASSIGN_OR_RETURN(FileDescriptor first, OpenFile(file, O_RDWR));
      refused = Outcome(OpenFile(file, O_RDWR).status());
    }
    return absl::StrCat("while open ", refused, ", after close ",
                        Outcome(OpenFile(file, O_RDWR).status()));
  }),
              IsOkAndHolds("while open EIO, after close ok"));
}

// The four bytes at the start of the file `from_fd` that sendfile(2) copies
// into an empty file `scratch`, or the errno.
absl::StatusOr<std::string> SendfileOf(const FileDescriptor &from_fd,
                                       std::string_view scratch,
                                       size_t length = kText) {
  ASSIGN_OR_RETURN(FileDescriptor out, OpenFile(scratch, O_RDWR | O_TRUNC));
  ASSIGN_OR_RETURN(size_t sent, Sendfile(out, from_fd, 0, length));
  if (sent != length) {
    return InternalErrorBuilder() << "sendfile gave " << sent;
  }
  char buf[kText] = {};
  ASSIGN_OR_RETURN(size_t n, BackingPread(out, buf, sizeof buf, 0));
  return std::string(buf, n);
}

// The four bytes at the start of `fd`'s file, by a read, a sendfile(2) into the
// file `scratch` and a mapping that is told to read ahead first.
absl::StatusOr<std::string> ReadEveryWay(const FileDescriptor &fd,
                                         std::string_view scratch) {
  char buf[kText] = {};
  ASSIGN_OR_RETURN(size_t n, BackingPread(fd, buf, sizeof buf, 0));
  ASSIGN_OR_RETURN(std::string sent, SendfileOf(fd, scratch));
  ASSIGN_OR_RETURN(
      void *at, syscalls::mmap(nullptr, kBlock, PROT_READ, MAP_SHARED, fd, 0));
  absl::Status advised = Madvise(at, kBlock, MADV_WILLNEED);
  std::string mapped(static_cast<const char *>(at), kText);
  RETURN_IF_ERROR(syscalls::munmap(at, kBlock));
  RETURN_IF_ERROR(advised);
  return absl::StrCat(std::string_view(buf, n), " ", sent, " ", mapped);
}

// Four bytes stored through a shared mapping of `fd`.
absl::Status StoreThroughMapping(const FileDescriptor &fd,
                                 std::string_view text) {
  ASSIGN_OR_RETURN(void *at,
                   syscalls::mmap(nullptr, kBlock, PROT_READ | PROT_WRITE,
                                  MAP_SHARED, fd, 0));
  std::span<char> bytes = SpanOf(static_cast<char *>(at), kBlock);
  absl::c_copy(text, bytes.begin());
  return syscalls::munmap(at, kBlock);
}

// Runs `write` as the client of `server`, then a sendfile of `joined` into
// `scratch`: a line of what the sendfile gave and how many READs and GETATTRs
// reached the server meanwhile, after `what`.
std::string SendfileAfter(PassthroughServer &server,
                          const FileDescriptor &joined,
                          std::string_view scratch, std::string_view what,
                          absl::FunctionRef<absl::Status()> write) {
  size_t reads = server.reads().size();
  size_t getattrs = server.getattrs();
  absl::StatusOr<std::string> sent =
      server.Serve([&]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(write());
        return SendfileOf(joined, scratch);
      });
  std::string where;
  for (size_t i = reads; i < server.reads().size(); ++i) {
    absl::StrAppend(&where, " [", server.reads()[i].offset, "+",
                    server.reads()[i].size, "]");
  }
  return absl::StrCat(what, ": sendfile ",
                      sent.ok() ? *sent : Outcome(sent.status()), ", ",
                      server.reads().size() - reads, " READ", where, ", ",
                      server.getattrs() - getattrs, " GETATTR\n");
}

// Nothing that reads a file through a passthrough open sends a READ
// (fs/fuse/file.c:fuse_file_read_iter, fuse_splice_read, fuse_file_mmap): only
// a hint does (mm/fadvise.c:generic_fadvise, fuse_readahead), and an error in
// answer to it is told to nobody (fuse_readpages_end). It leaves the file's
// size as it was, and its pages are no data: neither the open nor a later one
// without passthrough, which reads the mount's page cache, sees them.
TEST(PassthroughRightsFactsTest, OnlyAHintReadsAPassthroughFile) {
  ASSERT_OK_AND_ASSIGN(std::string backing, NewBackingFile("hint"));
  ASSERT_OK_AND_ASSIGN(std::string scratch, NewBackingFile("hint_out"));
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, OpenFile(backing, O_RDWR));
    ASSERT_THAT(WriteText(fd, std::string(2 * kBlock, 'a')), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<PassthroughServer> server,
                       PassthroughServer::Start("hint", backing, false));
  ASSERT_OK_AND_ASSIGN(int32_t id, server->Register({}));
  server->AnswerOpens({Pure(id), {.open_flags = 0, .backing_id = {}}});
  server->AnswerReadsWith(EIO);
  std::string file = server->In("f");
  ASSERT_OK_AND_ASSIGN(FileDescriptor pure,
                       server->Serve([&] { return OpenFile(file, O_RDONLY); }));
  auto read = [&] { return ReadEveryWay(pure, scratch); };
  EXPECT_THAT(server->Serve(read), IsOkAndHolds("aaaa aaaa aaaa"));
  EXPECT_THAT(server->reads(), IsEmpty());

  EXPECT_THAT(server->Serve([&] {
    return BackingPosixFadvise(pure, 0, 2 * kBlock, POSIX_FADV_WILLNEED);
  }),
              IsOk());
  ASSERT_EQ(server->reads().size(), 1u);
  EXPECT_EQ(server->reads()[0].offset, 0u);
  EXPECT_EQ(server->reads()[0].size, 2 * kBlock);

  EXPECT_THAT(server->Serve(read), IsOkAndHolds("aaaa aaaa aaaa"));
  EXPECT_EQ(server->reads().size(), 1u);
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       server->Serve([&] { return BackingFstat(pure); }));
  EXPECT_EQ(st.st_size, 2 * kBlock);
  ASSERT_THAT(server->Serve([&] { return syscalls::close(std::move(pure)); }),
              IsOk());

  server->AnswerReadsWith(0);
  EXPECT_THAT(server->Serve([&]() -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(FileDescriptor cached, OpenFile(file, O_RDONLY));
    return ReadEveryWay(cached, scratch);
  }),
              IsOkAndHolds("aaaa aaaa aaaa"));
  EXPECT_GT(server->reads().size(), 1u);
}

// sendfile(2) writes at the output's own file position, which a sendfile
// leaves after what it wrote: a second sendfile into the same output puts its
// bytes after the first's, so a pread at 0 after it gives the first bytes
// again. (An earlier version of this test read at 0 and took that for a stale
// page.)
TEST(PassthroughRightsFactsTest, ASendfileWritesAtItsOutputsPosition) {
  ASSERT_OK_AND_ASSIGN(std::string backing, NewBackingFile("splice_pos"));
  ASSERT_OK_AND_ASSIGN(std::string scratch, NewBackingFile("splice_pos_out"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<PassthroughServer> server,
                       PassthroughServer::Start("splice_pos", backing, false));
  ASSERT_OK_AND_ASSIGN(int32_t id, server->Register({}));
  server->AnswerOpens({Pure(id), Joined(id)});
  std::string file = server->In("f");
  EXPECT_THAT(server->Serve([&]() -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(FileDescriptor writer, OpenFile(file, O_RDWR));
    ASSIGN_OR_RETURN(FileDescriptor reader, OpenFile(file, O_RDWR));
    ASSIGN_OR_RETURN(FileDescriptor out, OpenFile(scratch, O_RDWR));
    for (std::string_view text : {"aaaa", "bbbb"}) {
      RETURN_IF_ERROR(WriteText(writer, text));
      ASSIGN_OR_RETURN(size_t sent, Sendfile(out, reader, 0, kText));
      if (sent != kText) {
        return InternalErrorBuilder() << "sendfile gave " << sent;
      }
    }
    char at0[4] = {};
    char at4[4] = {};
    ASSIGN_OR_RETURN(size_t n0, BackingPread(out, at0, sizeof at0, 0));
    ASSIGN_OR_RETURN(size_t n4, BackingPread(out, at4, sizeof at4, 4));
    return absl::StrCat("at 0 ", std::string_view(at0, n0), ", at 4 ",
                        std::string_view(at4, n4));
  }),
              IsOkAndHolds("at 0 aaaa, at 4 bbbb"));
}

// What a sendfile of a joined open gives after each kind of write of the same
// inode, with a new output each time, and what reached the server meanwhile.
// Every sendfile is one READ of exactly the length asked, no GETATTR, and
// sees the latest bytes: fs/fuse/file.c:fuse_splice_read sends a
// FOPEN_DIRECT_IO open to copy_splice_read (a direct read at the server) from
// 6.12.119, 6.18.65 and 7.3.6 on (upstream 10bd6b329652). Before them it sends
// it to filemap_splice_read, on the FUSE inode's page cache, which a write of
// another open does not invalidate (read, not run: no such guest).
TEST(PassthroughRightsFactsTest, WhatASendfileOfAJoinedOpenSeesAfterWrites) {
  ASSERT_OK_AND_ASSIGN(std::string backing, NewBackingFile("splice"));
  ASSERT_THAT(BackingTruncate(backing, kBlock), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string scratch, NewBackingFile("splice_out"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<PassthroughServer> server,
                       PassthroughServer::Start("splice", backing, false));
  ASSERT_OK_AND_ASSIGN(int32_t id, server->Register({}));
  server->AnswerOpens({Pure(id), Joined(id)});
  std::string file = server->In("f");
  auto open = [&] { return OpenFile(file, O_RDWR); };
  ASSERT_OK_AND_ASSIGN(FileDescriptor pure, server->Serve(open));
  ASSERT_OK_AND_ASSIGN(FileDescriptor joined, server->Serve(open));
  constexpr size_t kPart = 100;
  auto after = [&](std::string_view what,
                   absl::FunctionRef<absl::Status()> write) {
    return SendfileAfter(*server, joined, scratch, what, write);
  };
  std::string seen =
      after("pure write", [&] { return WriteText(pure, "aaaa"); });
  seen += after("second pure write", [&] { return WriteText(pure, "bbbb"); });
  seen += after("store through the pure open's mapping",
                [&] { return StoreThroughMapping(pure, "cccc"); });
  seen += after("store through the joined open's mapping",
                [&] { return StoreThroughMapping(joined, "eeee"); });
  seen += after("joined write", [&] { return WriteText(joined, "dddd"); });
  seen += after("nothing written", [] { return absl::OkStatus(); });
  seen += after("nothing written, 100 bytes",
                [&] { return SendfileOf(joined, scratch, kPart).status(); });
  seen += after("nothing written, 4096 bytes",
                [&] { return SendfileOf(joined, scratch, kBlock).status(); });
  // The closes send FLUSH and RELEASE, which only a serving server answers.
  EXPECT_THAT(server->Serve([&] { return syscalls::close(std::move(pure)); }),
              IsOk());
  EXPECT_THAT(server->Serve([&] { return syscalls::close(std::move(joined)); }),
              IsOk());
  EXPECT_EQ(seen,
            "pure write: sendfile aaaa, 1 READ [0+4], 0 GETATTR\n"
            "second pure write: sendfile bbbb, 1 READ [0+4], 0 GETATTR\n"
            "store through the pure open's mapping: sendfile cccc, "
            "1 READ [0+4], 0 GETATTR\n"
            "store through the joined open's mapping: sendfile eeee, "
            "1 READ [0+4], 0 GETATTR\n"
            "joined write: sendfile dddd, 1 READ [0+4], 0 GETATTR\n"
            "nothing written: sendfile dddd, 1 READ [0+4], 0 GETATTR\n"
            "nothing written, 100 bytes: sendfile dddd, "
            "2 READ [0+100] [0+4], 0 GETATTR\n"
            "nothing written, 4096 bytes: sendfile dddd, "
            "2 READ [0+4096] [0+4], 0 GETATTR\n");
}

constexpr uint32_t kKillSuidgid = FUSE_WRITE_KILL_SUIDGID;

// What a caller without CAP_FSETID makes the kernel ask of the server on a
// write through a joined open (fs/fuse/file.c:fuse_direct_io; the flag is the
// kernel's own `!capable(CAP_FSETID)`).
TEST(PassthroughRightsFactsTest, AJoinedWriteSaysWhoLacksCapFsetid) {
  ASSERT_OK_AND_ASSIGN(std::string backing, NewBackingFile("killpriv"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<PassthroughServer> server,
                       PassthroughServer::Start("killpriv", backing, true));
  ASSERT_OK_AND_ASSIGN(int32_t id, server->Register({}));
  server->AnswerOpens({Joined(id), Joined(id)});
  std::string file = server->In("f");
  Identity alice = {.uid = kAliceUid, .gid = kAliceGid, .groups = {kAliceGid}};
  auto write_one = [&]() -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(FileDescriptor fd, OpenFile(file, O_WRONLY));
    return Outcome(BackingPwrite(fd, "x", 1, 0).status());
  };
  EXPECT_THAT(server->Serve([&]() -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(std::string as_root, InChild(write_one));
    ASSIGN_OR_RETURN(std::string as_alice, InChild(write_one, alice));
    return absl::StrCat("root ", as_root, ", alice ", as_alice);
  }),
              IsOkAndHolds("root ok, alice ok"));
  // The kernel asks for the privilege bits to go only of the one without
  // CAP_FSETID: the writes arrive in the order of the calls.
  ASSERT_EQ(server->writes().size(), 2u);
  EXPECT_EQ(server->writes()[0].write_flags & kKillSuidgid, 0u) << "root";
  EXPECT_NE(server->writes()[1].write_flags & kKillSuidgid, 0u) << "alice";
}

// A disk (sda, mkfs -m 25) mounted so that a write takes its blocks when it is
// made, and filled to the blocks reserved for root.
class ReserveDisk {
 public:
  static absl::StatusOr<std::unique_ptr<ReserveDisk>> Start(
      std::string_view name) {
    ASSIGN_OR_RETURN(std::string dir, MakeTempDirectory(TestTmp(), name));
    RETURN_IF_ERROR(
        BackingMount("/dev/dcfs-scsi/sda", dir, "ext4", 0, "nodelalloc"));
    std::unique_ptr<ReserveDisk> disk(new ReserveDisk(std::move(dir)));
    ASSIGN_OR_RETURN(
        FileDescriptor fill,
        BackingOpenat(DirFd::kCwd, disk->In("fill"), O_CREAT | O_WRONLY, 0600));
    ASSIGN_OR_RETURN(struct statfs before, BackingFstatfs(fill));
    // The disk outlives a test that filled it: already full is full.
    if (before.f_bavail > 0) {
      RETURN_IF_ERROR(BackingFallocate(
          fill, 0, 0,
          static_cast<off_t>(before.f_bavail *
                             static_cast<uint64_t>(before.f_bsize))));
    }
    ASSIGN_OR_RETURN(struct statfs after, BackingFstatfs(fill));
    if (after.f_bavail != 0 || after.f_bfree == 0) {
      return InternalErrorBuilder() << "sda not filled to the reserve";
    }
    return disk;
  }
  ~ReserveDisk() { EXPECT_THAT(BackingUmount2(dir_, 0), IsOk()); }
  ReserveDisk(const ReserveDisk &) = delete;
  ReserveDisk &operator=(const ReserveDisk &) = delete;
  ReserveDisk(ReserveDisk &&) = delete;
  ReserveDisk &operator=(ReserveDisk &&) = delete;

  std::string In(std::string_view name) const {
    return absl::StrCat(dir_, "/", name);
  }

  // A new empty file of root's that anyone may write.
  absl::StatusOr<std::string> NewFile() {
    std::string path = In(absl::StrCat("file", n_++));
    ASSIGN_OR_RETURN(FileDescriptor made,
                     BackingOpenat(DirFd::kCwd, path, O_CREAT | O_RDWR, 0666));
    RETURN_IF_ERROR(BackingFchmod(made, 0666));
    return path;
  }

 private:
  explicit ReserveDisk(std::string dir) : dir_(std::move(dir)) {}
  std::string dir_;
  int n_ = 0;
};

// A writer: alice (no capabilities), root, or root without CAP_SYS_RESOURCE
// (fsuid 0, as a container's root is).
enum class Writer { kAlice, kRoot, kRootWithoutResource };

std::string_view Name(Writer writer) {
  switch (writer) {
    case Writer::kAlice:
      return "alice";
    case Writer::kRoot:
      return "root";
    case Writer::kRootWithoutResource:
      return "root-without-sys-resource";
  }
  return "";
}

// One 4 KiB write at the start of `path`, as `writer`: "ok" or the errno.
std::string WriteBlockAs(Writer writer, std::string_view path) {
  Identity alice = {.uid = kAliceUid, .gid = kAliceGid, .groups = {kAliceGid}};
  auto write = [&]() -> absl::StatusOr<std::string> {
    if (writer == Writer::kRootWithoutResource) {
      RETURN_IF_ERROR(DropSysResource());
    }
    ASSIGN_OR_RETURN(FileDescriptor fd, OpenFile(path, O_WRONLY));
    std::string block(kBlock, 'x');
    return Outcome(BackingPwrite(fd, block.data(), block.size(), 0).status());
  };
  absl::StatusOr<std::string> done =
      writer == Writer::kAlice ? InChild(write, alice) : InChild(write);
  return done.ok() ? *done : Outcome(done.status());
}

// A registration: the credentials the backing file is registered with.
struct Registration {
  std::string_view name;
  Registrar as;
};

// The four ways to register: fsuid 0 or another fsuid, each with
// CAP_SYS_RESOURCE or without it.
std::vector<Registration> Registrations() {
  return {
      {.name = "fsuid 0 with the capability", .as = {}},
      {.name = "fsuid 0 without the capability", .as = {.sys_resource = false}},
      {.name = "other fsuid with the capability", .as = {.fsuid = kMarkerUid}},
      {.name = "other fsuid without the capability", .as = kMarkerWithout},
  };
}

// One line per (way of writing, writer): each writer's one-block write at the
// start of a file made by `make_file` (a path of a backing file whose write
// is limited the way the test sets up), natively and through a pure
// passthrough open of it registered as each of Registrations(). No write
// reaches the server: the kernel's alone, the server (root) would say ok to
// anything.
absl::StatusOr<std::string> RegistrationTable(
    absl::FunctionRef<absl::StatusOr<std::string>()> make_file) {
  std::string table;
  for (Writer writer :
       {Writer::kAlice, Writer::kRoot, Writer::kRootWithoutResource}) {
    ASSIGN_OR_RETURN(std::string native_file, make_file());
    absl::StrAppend(&table, Name(writer), " natively ",
                    WriteBlockAs(writer, native_file), "\n");
  }
  int n = 0;
  for (const Registration &r : Registrations()) {
    for (Writer writer :
         {Writer::kAlice, Writer::kRoot, Writer::kRootWithoutResource}) {
      ASSIGN_OR_RETURN(std::string backing, make_file());
      ASSIGN_OR_RETURN(
          std::unique_ptr<PassthroughServer> server,
          PassthroughServer::Start(absl::StrCat("reg", n++), backing, false));
      ASSIGN_OR_RETURN(int32_t id, server->Register(r.as));
      server->AnswerOpens({Pure(id)});
      std::string file = server->In("f");
      ASSIGN_OR_RETURN(std::string outcome,
                       server->Serve([&]() -> absl::StatusOr<std::string> {
                         return WriteBlockAs(writer, file);
                       }));
      EXPECT_THAT(server->writes(), IsEmpty())
          << Name(writer) << " registered as " << r.name;
      absl::StrAppend(&table, Name(writer), " registered as ", r.name, ": ",
                      outcome, "\n");
    }
  }
  return table;
}

// Who may write into the blocks reserved for root, natively and through a
// passthrough registration made with each credential: ext4 asks the fsuid
// before the capability (fs/ext4/balloc.c:ext4_has_free_clusters), and a
// passthrough write runs with the registering credentials
// (fs/backing-file.c:backing_file_write_iter).
TEST(PassthroughRightsFactsTest, WhoMayUseTheReserveThroughPassthrough) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<ReserveDisk> disk,
                       ReserveDisk::Start("reserve"));
  ASSERT_OK_AND_ASSIGN(std::string table,
                       RegistrationTable([&] { return disk->NewFile(); }));
  EXPECT_EQ(
      table,
      "alice natively ENOSPC\n"
      "root natively ok\n"
      "root-without-sys-resource natively ok\n"
      "alice registered as fsuid 0 with the capability: ok\n"
      "root registered as fsuid 0 with the capability: ok\n"
      "root-without-sys-resource registered as fsuid 0 with the capability: "
      "ok\n"
      "alice registered as fsuid 0 without the capability: ok\n"
      "root registered as fsuid 0 without the capability: ok\n"
      "root-without-sys-resource registered as fsuid 0 without the "
      "capability: ok\n"
      "alice registered as other fsuid with the capability: ok\n"
      "root registered as other fsuid with the capability: ok\n"
      "root-without-sys-resource registered as other fsuid with the "
      "capability: ok\n"
      "alice registered as other fsuid without the capability: ENOSPC\n"
      "root registered as other fsuid without the capability: ENOSPC\n"
      "root-without-sys-resource registered as other fsuid without the "
      "capability: ENOSPC\n");
}

// A disk (sdb, mke2fs -O quota) with alice's hard limit on blocks one
// kilobyte, so that every block of a file of hers is over it, mounted so that
// a write takes its blocks when it is made.
class QuotaDisk {
 public:
  static absl::StatusOr<std::unique_ptr<QuotaDisk>> Start(
      std::string_view name) {
    ASSIGN_OR_RETURN(std::string dir, MakeTempDirectory(TestTmp(), name));
    // usrquota: the feature alone only counts, the option enforces limits.
    RETURN_IF_ERROR(BackingMount("/dev/dcfs-scsi/sdb", dir, "ext4", 0,
                                 "nodelalloc,usrquota"));
    std::unique_ptr<QuotaDisk> disk(new QuotaDisk(std::move(dir)));
    struct if_dqblk limit = {};
    limit.dqb_bhardlimit = 1;
    limit.dqb_valid = QIF_BLIMITS;
    RETURN_IF_ERROR(syscalls::quotactl(QCMD(Q_SETQUOTA, USRQUOTA),
                                       "/dev/dcfs-scsi/sdb",
                                       static_cast<int>(kAliceUid), &limit));
    return disk;
  }
  ~QuotaDisk() { EXPECT_THAT(BackingUmount2(dir_, 0), IsOk()); }
  QuotaDisk(const QuotaDisk &) = delete;
  QuotaDisk &operator=(const QuotaDisk &) = delete;
  QuotaDisk(QuotaDisk &&) = delete;
  QuotaDisk &operator=(QuotaDisk &&) = delete;

  // A new empty file of alice's that anyone may write.
  absl::StatusOr<std::string> NewFileOfAlice() {
    std::string path = absl::StrCat(dir_, "/file", n_++);
    ASSIGN_OR_RETURN(FileDescriptor made,
                     BackingOpenat(DirFd::kCwd, path, O_CREAT | O_RDWR, 0666));
    RETURN_IF_ERROR(BackingFchmod(made, 0666));
    RETURN_IF_ERROR(
        BackingFchownat(DirFd::kCwd, path, kAliceUid, kAliceGid, 0));
    return path;
  }

  const std::string &dir() const { return dir_; }

 private:
  explicit QuotaDisk(std::string dir) : dir_(std::move(dir)) {}
  std::string dir_;
  int n_ = 0;
};

// Who may go over a user's hard block limit, natively and through a
// passthrough registration made with each credential: only the capability
// counts, whatever the fsuid (fs/quota/dquot.c:ignore_hardlimit), and a
// passthrough write runs with the registering credentials. The files are
// alice's, so the limit is hers whoever writes.
TEST(PassthroughRightsFactsTest, WhoMayExceedAQuotaThroughPassthrough) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<QuotaDisk> disk,
                       QuotaDisk::Start("quota"));
  ASSERT_OK_AND_ASSIGN(std::string table, RegistrationTable([&] {
                         return disk->NewFileOfAlice();
                       }));
  EXPECT_EQ(
      table,
      "alice natively EDQUOT\n"
      "root natively ok\n"
      "root-without-sys-resource natively EDQUOT\n"
      "alice registered as fsuid 0 with the capability: ok\n"
      "root registered as fsuid 0 with the capability: ok\n"
      "root-without-sys-resource registered as fsuid 0 with the capability: "
      "ok\n"
      "alice registered as fsuid 0 without the capability: EDQUOT\n"
      "root registered as fsuid 0 without the capability: EDQUOT\n"
      "root-without-sys-resource registered as fsuid 0 without the "
      "capability: EDQUOT\n"
      "alice registered as other fsuid with the capability: ok\n"
      "root registered as other fsuid with the capability: ok\n"
      "root-without-sys-resource registered as other fsuid with the "
      "capability: ok\n"
      "alice registered as other fsuid without the capability: EDQUOT\n"
      "root registered as other fsuid without the capability: EDQUOT\n"
      "root-without-sys-resource registered as other fsuid without the "
      "capability: EDQUOT\n");
}

// A link's new name takes a block of its directory, charged to the directory's
// owner, whose limit binds a user that makes the link with the capabilities
// that let it past the checks of linkat(2) itself: the right to change the
// directory, and protected_hardlinks (Linux v6.12, v6.18 and v7.3).
TEST(PassthroughRightsFactsTest, ALinkMadePastTheChecksKeepsToTheQuota) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<QuotaDisk> disk,
                       QuotaDisk::Start("quota_link"));
  ASSERT_OK_AND_ASSIGN(std::string file, disk->NewFileOfAlice());
  std::string links = absl::StrCat(disk->dir(), "/links");
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, links, 0700), IsOk());
  // Its first block is hers with it, over the limit as root may give it.
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, links, kAliceUid, kAliceGid, 0),
              IsOk());
  auto link_until_refused =
      [&](std::string_view prefix,
          std::initializer_list<int> held) -> absl::StatusOr<std::string> {
    return InChild([&]() -> absl::StatusOr<std::string> {
      ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
      CapabilitySet effective;
      for (int capability : held) effective.Add(capability);
      RETURN_IF_ERROR(syscalls::setfsgid(kAliceGid));
      RETURN_IF_ERROR(syscalls::setfsuid(kAliceUid));
      sets.effective = effective;
      RETURN_IF_ERROR(syscalls::capset(sets));
      constexpr int kLinks = 100;
      constexpr size_t kLongName = 200;
      for (int i = 0; i < kLinks; ++i) {
        absl::Status linked = BackingLinkat(
            DirFd::kCwd, file, DirFd::kCwd,
            absl::StrCat(links, "/", prefix, i, std::string(kLongName, 'n')),
            0);
        if (!linked.ok()) return Outcome(linked);
      }
      return "ok";
    });
  };
  EXPECT_THAT(link_until_refused("a", {}), IsOkAndHolds("EDQUOT"));
  EXPECT_THAT(link_until_refused(
                  "b", {CAP_DAC_OVERRIDE, CAP_DAC_READ_SEARCH, CAP_FOWNER}),
              IsOkAndHolds("EDQUOT"));
  EXPECT_THAT(link_until_refused("c", {CAP_DAC_OVERRIDE, CAP_DAC_READ_SEARCH,
                                       CAP_FOWNER, CAP_SYS_RESOURCE}),
              IsOkAndHolds("ok"));
}

// A store through a shared mapping of a passthrough file (pure or joined)
// takes its block with the faulting task's own credentials, whatever the
// registering ones are: backing_file_mmap switches credentials for the mmap(2)
// call alone (fs/backing-file.c:backing_file_mmap), and the fault runs in the
// task (the backing file's own vm_ops). Alice dies of the SIGBUS of an ENOSPC
// that a registration as root's would have let her write(2) through; root
// stores fine through a registration that refuses it write(2).
TEST(PassthroughRightsFactsTest, AStoreThroughAMappingUsesTheFaultersRights) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<ReserveDisk> disk,
                       ReserveDisk::Start("mapped"));
  struct Case {
    std::string_view name;
    Registrar as = {};
    bool joined = false;
    Writer writer = Writer::kAlice;
    // The block is already allocated, by root's write(2) before the mapping.
    bool allocated = false;
  };
  Case cases[] = {
      {.name = "pure, registered as root, alice"},
      {.name = "joined, registered as root, alice", .joined = true},
      {.name = "pure, registered without, root",
       .as = kMarkerWithout,
       .writer = Writer::kRoot},
      {.name = "joined, registered without, root",
       .as = kMarkerWithout,
       .joined = true,
       .writer = Writer::kRoot},
      {.name = "pure, registered as root, alice, block allocated",
       .allocated = true},
      {.name = "joined, registered as root, alice, block allocated",
       .joined = true,
       .allocated = true},
  };
  std::string table;
  int n = 0;
  for (const Case &c : cases) {
    std::string backing = disk->In(absl::StrCat("mapped", n));
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor made,
        BackingOpenat(DirFd::kCwd, backing, O_CREAT | O_RDWR, 0666));
    ASSERT_THAT(BackingFchmod(made, 0666), IsOk());
    if (c.allocated) {
      std::string block(kBlock, 'r');
      ASSERT_THAT(BackingPwrite(made, block.data(), block.size(), 0), IsOk());
    } else {
      ASSERT_THAT(BackingFtruncate(made, kBlock), IsOk());
    }
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<PassthroughServer> server,
        PassthroughServer::Start(absl::StrCat("map", n), backing, false));
    ++n;
    ASSERT_OK_AND_ASSIGN(int32_t id, server->Register(c.as));
    server->AnswerOpens({c.joined ? Joined(id) : Pure(id)});
    std::string file = server->In("f");
    Identity alice = {
        .uid = kAliceUid, .gid = kAliceGid, .groups = {kAliceGid}};
    absl::StatusOr<std::string> outcome =
        server->Serve([&]() -> absl::StatusOr<std::string> {
          auto store = [&]() -> absl::StatusOr<std::string> {
            ASSIGN_OR_RETURN(FileDescriptor fd, OpenFile(file, O_RDWR));
            ASSIGN_OR_RETURN(void *at, syscalls::mmap(nullptr, kBlock,
                                                      PROT_READ | PROT_WRITE,
                                                      MAP_SHARED, fd, 0));
            // AddressSanitizer's handler would turn the death into an exit.
            RETURN_IF_ERROR(syscalls::sigaction(SIGBUS, SIG_DFL));
            *static_cast<volatile char *>(at) = 'x';
            return std::string("ok");
          };
          absl::StatusOr<std::string> done = c.writer == Writer::kAlice
                                                 ? InChild(store, alice)
                                                 : InChild(store);
          if (done.ok()) return *done;
          // Only the SIGBUS of the ENOSPC is "died"; any other failure (an
          // open, the mmap, another signal) stays the error it is.
          if (absl::StrContains(absl::StrCat(done.status()),
                                absl::StrCat("killed by signal ", SIGBUS))) {
            return std::string("SIGBUS");
          }
          return done.status();
        });
    ASSERT_THAT(outcome, IsOk());
    absl::StrAppend(&table, c.name, ": ", *outcome, "\n");
  }
  EXPECT_EQ(table,
            "pure, registered as root, alice: SIGBUS\n"
            "joined, registered as root, alice: SIGBUS\n"
            "pure, registered without, root: ok\n"
            "joined, registered without, root: ok\n"
            "pure, registered as root, alice, block allocated: ok\n"
            "joined, registered as root, alice, block allocated: ok\n");
}

std::string OpcodeName(uint32_t opcode) {
  switch (opcode) {
    case FUSE_WRITE:
      return "WRITE";
    case FUSE_GETXATTR:
      return "GETXATTR";
    case FUSE_GETATTR:
      return "GETATTR";
    default:
      return absl::StrCat("opcode ", opcode);
  }
}

// A workload of write(2)s.
struct Writes {
  std::string_view name;
  size_t count = 0;
  size_t size = 0;
  // Where in a page the caller's buffer starts.
  size_t in_page = 0;
  // Each at the end of the file, else each at its start.
  bool append = false;
  // An fstat after each.
  bool stat = false;
};

absl::Status Write(const FileDescriptor &fd, const Writes &writes) {
  std::string room(writes.size + (2 * kBlock), 'x');
  size_t past = reinterpret_cast<uintptr_t>(room.data()) % kBlock;
  std::span<const char> data = std::span<const char>(room).subspan(
      kBlock - past + writes.in_page, writes.size);
  for (size_t i = 0; i < writes.count; ++i) {
    off_t at = writes.append ? static_cast<off_t>(i * writes.size) : 0;
    ASSIGN_OR_RETURN(size_t n, BackingPwrite(fd, data.data(), data.size(), at));
    if (n != writes.size) return InternalErrorBuilder() << "short write";
    if (writes.stat) RETURN_IF_ERROR(BackingFstat(fd).status());
  }
  return absl::OkStatus();
}

// The requests that reach a server while `writes` run through an open of its
// file, joined or pure, as " OPCODE=count" each.
absl::StatusOr<std::string> RequestsOf(const Writes &writes, bool joined) {
  ASSIGN_OR_RETURN(std::string backing, NewBackingFile(writes.name));
  ASSIGN_OR_RETURN(std::unique_ptr<PassthroughServer> server,
                   PassthroughServer::Start(writes.name, backing, true));
  ASSIGN_OR_RETURN(int32_t id, server->Register({}));
  server->AnswerOpens({joined ? Joined(id) : Pure(id)});
  std::string file = server->In("f");
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   server->Serve([&] { return OpenFile(file, O_WRONLY); }));
  absl::btree_map<uint32_t, size_t> before = server->opcodes();
  RETURN_IF_ERROR(server->Serve([&] { return Write(fd, writes); }));
  std::string requests;
  for (const auto &[opcode, count] : server->opcodes()) {
    size_t had = before.contains(opcode) ? before.at(opcode) : 0;
    if (count == had) continue;
    absl::StrAppend(&requests, " ", OpcodeName(opcode), "=", count - had);
  }
  RETURN_IF_ERROR(
      server->Serve([&] { return syscalls::close(std::move(fd)); }));
  return requests;
}

// What a joined open costs over a pure one at the server, whose INIT grants
// what dcfs's does for writes (FUSE_HANDLE_KILLPRIV_V2, 1 MiB of max_write). A
// pure write asks for security.capability once, then again only after a GETATTR
// (fs/fuse/inode.c:fuse_change_attributes_common clears S_NOSEC). A joined one
// is a WRITE for each 256 pages that the caller's buffer touches: 1 MiB from
// inside a page touches 257. The counts do not depend on CPUs or clocks.
TEST(PassthroughRightsFactsTest, WhatAJoinedOpenCostsOverAPureOne) {
  constexpr size_t kMiB = size_t{1} << 20;
  constexpr size_t kMany = 256;
  constexpr size_t kUnaligned = 16;
  constexpr Writes kCases[] = {
      {.name = "no_write"},
      {.name = "one_small", .count = 1, .size = kBlock},
      {.name = "appends", .count = kMany, .size = kBlock, .append = true},
      {.name = "rewrites", .count = kMany, .size = kBlock},
      {.name = "rewrites_with_stat",
       .count = kMany,
       .size = kBlock,
       .stat = true},
      {.name = "one_mib", .count = 1, .size = kMiB},
      {.name = "one_mib_unaligned",
       .count = 1,
       .size = kMiB,
       .in_page = kUnaligned},
  };
  std::string table;
  for (bool joined : {false, true}) {
    for (const Writes &writes : kCases) {
      ASSERT_OK_AND_ASSIGN(std::string requests, RequestsOf(writes, joined));
      absl::StrAppend(&table, joined ? "joined " : "pure ", writes.name, ":",
                      requests, "\n");
    }
  }
  EXPECT_EQ(table,
            "pure no_write:\n"
            "pure one_small: GETXATTR=1\n"
            "pure appends: GETXATTR=1\n"
            "pure rewrites: GETXATTR=1\n"
            "pure rewrites_with_stat: GETATTR=256 GETXATTR=256\n"
            "pure one_mib: GETXATTR=1\n"
            "pure one_mib_unaligned: GETXATTR=1\n"
            "joined no_write:\n"
            "joined one_small: WRITE=1\n"
            "joined appends: WRITE=256\n"
            "joined rewrites: WRITE=256\n"
            "joined rewrites_with_stat: GETATTR=256 WRITE=256\n"
            "joined one_mib: WRITE=1\n"
            "joined one_mib_unaligned: WRITE=2\n");
}

// fs/fuse/passthrough.c:fuse_passthrough_open opens its own backing file for
// each client open with the client's flags on the registered file's path: the
// descriptor passed to FUSE_DEV_IOC_BACKING_OPEN only names the object. A
// backing file registered O_RDONLY still lets a client open the FUSE file
// O_RDWR | O_DIRECT | O_SYNC and read and write it directly on the backing
// (dcfs/dir_cache_fs_opens.cc:MakeBackingFile registers an O_RDONLY
// descriptor).
TEST(PassthroughRightsFactsTest, AClientOpensItsBackingWithItsFlags) {
  ASSERT_OK_AND_ASSIGN(std::string backing, NewBackingFile("own_flags"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<PassthroughServer> server,
                       PassthroughServer::Start("own_flags", backing, false));
  ASSERT_OK_AND_ASSIGN(int32_t id, server->Register({}, O_RDONLY));
  server->AnswerOpens({Pure(id)});
  std::string file = server->In("f");
  alignas(kBlock) std::array<char, kBlock> written = {};
  written.fill('p');
  alignas(kBlock) std::array<char, kBlock> read_back = {};
  // chosen: an unaligned length; ext4's O_DIRECT refuses it with EINVAL,
  // showing O_DIRECT reached the kernel's own backing file.
  constexpr size_t kUnaligned = 100;
  EXPECT_THAT(server->Serve([&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     OpenFile(file, O_RDWR | O_DIRECT | O_SYNC));
    ASSIGN_OR_RETURN(size_t n,
                     BackingPwrite(fd, written.data(), written.size(), 0));
    if (n != written.size()) {
      return InternalErrorBuilder() << "short write: " << n;
    }
    absl::Status unaligned =
        BackingPwrite(fd, written.data(), kUnaligned, 0).status();
    if (StatusToErrno(unaligned) != EINVAL) {
      return InternalErrorBuilder()
             << "unaligned O_DIRECT write: " << unaligned;
    }
    ASSIGN_OR_RETURN(size_t m,
                     BackingPread(fd, read_back.data(), read_back.size(), 0));
    if (m != read_back.size()) {
      return InternalErrorBuilder() << "short read: " << m;
    }
    return absl::OkStatus();
  }),
              IsOk());
  EXPECT_EQ(read_back, written);
  EXPECT_THAT(server->writes(), IsEmpty());
  EXPECT_THAT(server->reads(), IsEmpty());
  EXPECT_THAT(ReadFileToString(backing),
              IsOkAndHolds(std::string(written.data(), written.size())));
}

absl::Status PinToCpuZero() {
  std::array<uint64_t, sizeof(cpu_set_t) / sizeof(uint64_t)> words = {};
  words.front() = 1;
  return syscalls::sched_setaffinity(0, std::bit_cast<cpu_set_t>(words));
}

absl::StatusOr<char> ProcStateOf(pid_t pid) {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString(absl::StrCat("/proc/", pid, "/stat")));
  size_t close = text.rfind(") ");
  if (close == std::string::npos || close + 2 >= text.size()) {
    return InternalErrorBuilder() << "a stat line with no state: " << text;
  }
  return text[close + 2];
}

enum class ChildAction {
  kClose,
  kFsync,
  kRmdir,
  kUnlink,
  kMkdir,
  kCreate,
  kStat,
  kList,
};

[[noreturn]] void RunFifoChild(std::string_view path, ChildAction action,
                               const FileDescriptor &ready,
                               const FileDescriptor &go) {
  // chosen: lowest real-time priority, above the parent's SCHED_OTHER.
  constexpr int kFifoPriority = 1;
  // chosen: distinct exit codes for setup vs call failure.
  constexpr int kSetupFailed = 23;
  constexpr int kCallFailed = 22;
  auto fail_if = [](const absl::Status &status, int code) {
    if (status.ok()) return;
    LogIfFailed(status, "fifo child step");
    syscalls::_exit(code);
  };
  fail_if(syscalls::sched_setscheduler(0, SCHED_FIFO, kFifoPriority),
          kSetupFailed);
  std::optional<FileDescriptor> fd;
  bool of_directory = action == ChildAction::kList;
  if (of_directory || action == ChildAction::kClose ||
      action == ChildAction::kFsync) {
    absl::StatusOr<FileDescriptor> opened =
        OpenFile(path, of_directory ? O_RDONLY | O_DIRECTORY : O_RDWR);
    fail_if(opened.status(), kSetupFailed);
    fd = *std::move(opened);
  }
  constexpr char kReady = 'r';
  fail_if(BackingWrite(ready, &kReady, sizeof(kReady)).status(), kSetupFailed);
  char cue = 0;
  fail_if(BackingRead(go, &cue, sizeof(cue)).status(), kSetupFailed);
  switch (action) {
    case ChildAction::kClose:
      if (!fd.has_value()) syscalls::_exit(kSetupFailed);
      fail_if(fd->Close(), kCallFailed);
      syscalls::_exit(0);
    case ChildAction::kFsync:
      if (!fd.has_value()) syscalls::_exit(kSetupFailed);
      fail_if(BackingFsync(*fd), kCallFailed);
      syscalls::_exit(0);
    case ChildAction::kRmdir: {
      absl::Status status = BackingUnlinkat(DirFd::kCwd, path, AT_REMOVEDIR);
      syscalls::_exit(status.ok() ? 0 : StatusToErrno(status));
    }
    case ChildAction::kUnlink: {
      absl::Status status = BackingUnlinkat(DirFd::kCwd, path, 0);
      syscalls::_exit(status.ok() ? 0 : StatusToErrno(status));
    }
    case ChildAction::kMkdir: {
      absl::Status status = Mkdir(path);
      syscalls::_exit(status.ok() ? 0 : StatusToErrno(status));
    }
    case ChildAction::kCreate: {
      absl::Status status =
          BackingOpenat(DirFd::kCwd, path, O_CREAT | O_EXCL | O_WRONLY, kAnyone)
              .status();
      syscalls::_exit(status.ok() ? 0 : StatusToErrno(status));
    }
    case ChildAction::kStat: {
      absl::Status status = BackingFstatat(DirFd::kCwd, path, 0).status();
      syscalls::_exit(status.ok() ? 0 : StatusToErrno(status));
    }
    case ChildAction::kList: {
      if (!fd.has_value()) syscalls::_exit(kSetupFailed);
      std::array<char, kBlock> entries;
      fail_if(BackingGetdents64(*fd, entries.data(), entries.size()).status(),
              kCallFailed);
      syscalls::_exit(0);
    }
  }
  syscalls::_exit(kCallFailed);
}

// A SCHED_FIFO child ready to invoke one FUSE operation on Trigger(). Its
// destructor always unblocks and reaps the child so the server's unmount
// cannot hang on a failed assertion.
class FlushChild {
 public:
  static absl::StatusOr<FlushChild> Start(PassthroughServer &server,
                                          std::string_view path,
                                          bool is_flush) {
    return Start(server, path,
                 is_flush ? ChildAction::kClose : ChildAction::kFsync);
  }

  static absl::StatusOr<FlushChild> Start(PassthroughServer &server,
                                          std::string_view path,
                                          ChildAction action) {
    ASSIGN_OR_RETURN(auto ready, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    ASSIGN_OR_RETURN(auto go, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
    if (pid == 0) RunFifoChild(path, action, ready.second, go.first);
    RETURN_IF_ERROR(ready.second.Close());
    RETURN_IF_ERROR(go.first.Close());
    ASSIGN_OR_RETURN(FileDescriptor pidfd, syscalls::pidfd_open(pid));
    FlushChild child(server, pid, std::move(pidfd), std::move(go.second));
    RETURN_IF_ERROR(server.ServeUntil(ready.first));
    char byte = 0;
    ASSIGN_OR_RETURN(size_t n, BackingRead(ready.first, &byte, sizeof(byte)));
    if (n != sizeof(byte)) {
      return InternalErrorBuilder() << "short ready read: " << n;
    }
    return child;
  }

  FlushChild(const FlushChild &) = delete;
  FlushChild &operator=(const FlushChild &) = delete;
  FlushChild(FlushChild &&other) noexcept
      : server_(other.server_),
        pid_(std::exchange(other.pid_, 0)),
        pidfd_(std::move(other.pidfd_)),
        go_(std::move(other.go_)) {}
  FlushChild &operator=(FlushChild &&) = delete;

  ~FlushChild() {
    if (pid_ == 0) return;
    LogIfFailed(syscalls::kill(pid_, SIGKILL), "kill flush child");
    LogIfFailed(server_.ServeUntil(pidfd_), "drain flush child");
    int status = 0;
    LogIfFailed(syscalls::waitpid(pid_, &status, 0), "reap flush child");
  }

  pid_t pid() const { return pid_; }
  const FileDescriptor &pidfd() const { return pidfd_; }

  absl::Status Trigger() const {
    constexpr char kGo = 'g';
    ASSIGN_OR_RETURN(size_t n, BackingWrite(go_, &kGo, sizeof(kGo)));
    if (n != sizeof(kGo)) {
      return InternalErrorBuilder() << "short go write: " << n;
    }
    return absl::OkStatus();
  }

  absl::StatusOr<int> Reap(int options = 0) {
    int status = 0;
    ASSIGN_OR_RETURN(pid_t reaped, syscalls::waitpid(pid_, &status, options));
    if (reaped != pid_) {
      return InternalErrorBuilder() << "waitpid returned " << reaped;
    }
    pid_ = 0;
    return status;
  }

 private:
  FlushChild(PassthroughServer &server, pid_t pid, FileDescriptor pidfd,
             FileDescriptor go)
      : server_(server),
        pid_(pid),
        pidfd_(std::move(pidfd)),
        go_(std::move(go)) {}

  PassthroughServer &server_;
  pid_t pid_ = 0;
  FileDescriptor pidfd_;
  FileDescriptor go_;
};

// fs/fuse/file.c:fuse_flush sets args.force = true, so request_wait_answer
// skips wait_event_killable and enters uninterruptible wait_event: even
// SIGKILL while FUSE_FLUSH is still pending on /dev/fuse cannot end the close
// until the server reads and answers it. The control (fsync, FUSE_FSYNC,
// opened FOPEN_NOFLUSH so exit_files sends no FLUSH) is not forced: SIGKILL
// removes FUSE_FSYNC from /dev/fuse and kills the child at once.
TEST(PassthroughRightsFactsTest, NoSignalEndsAFlushWait) {
  ASSERT_THAT(PinToCpuZero(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string backing, NewBackingFile("flush_force"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<PassthroughServer> server,
                       PassthroughServer::Start("flush_force", backing, false));
  for (bool is_flush : {false, true}) {
    SCOPED_TRACE(is_flush ? "FUSE_FLUSH (forced)" : "FUSE_FSYNC (control)");
    server->AnswerOpens({{.open_flags = is_flush ? 0u : uint32_t{FOPEN_NOFLUSH},
                          .backing_id = {}}});
    ASSERT_OK_AND_ASSIGN(FlushChild child,
                         FlushChild::Start(*server, server->In("f"), is_flush));
    ASSERT_THAT(child.Trigger(), IsOk());
    // The SCHED_FIFO child on the same CPU has now queued its request and is
    // sleeping in request_wait_answer (wait_event_interruptible, state 'S').
    ASSERT_THAT(syscalls::poll(server->device(), POLLIN, 0),
                IsOkAndHolds(POLLIN));
    ASSERT_THAT(ProcStateOf(child.pid()), IsOkAndHolds('S'));
    ASSERT_THAT(syscalls::pidfd_send_signal(child.pidfd(), SIGKILL), IsOk());
    if (!is_flush) {
      EXPECT_THAT(syscalls::poll(child.pidfd(), POLLIN, 0),
                  IsOkAndHolds(POLLIN));
      ASSERT_OK_AND_ASSIGN(int status, child.Reap(WNOHANG));
      ASSERT_TRUE(WIFSIGNALED(status));
      EXPECT_EQ(WTERMSIG(status), SIGKILL);
      ASSERT_OK_AND_ASSIGN(std::vector<uint32_t> pending,
                           server->DrainPending());
      EXPECT_FALSE(absl::c_contains(pending, uint32_t{FUSE_FSYNC}));
    } else {
      EXPECT_THAT(syscalls::poll(child.pidfd(), POLLIN, 0), IsOkAndHolds(0));
      EXPECT_THAT(ProcStateOf(child.pid()), IsOkAndHolds('D'));
      EXPECT_THAT(server->AnswerOne(), IsOkAndHolds(FUSE_FLUSH));
      ASSERT_THAT(server->ServeUntil(child.pidfd()), IsOk());
      ASSERT_OK_AND_ASSIGN(int status, child.Reap(0));
      ASSERT_TRUE(WIFSIGNALED(status));
      EXPECT_EQ(WTERMSIG(status), SIGKILL);
    }
  }
}

// One call of a child: what it does, where, the request that it sends, and the
// errno that it ends with.
struct Call {
  ChildAction action;
  std::string_view path;
  uint32_t opcode;
  int error = 0;
};

// While the server has `held`'s request and does not answer it, `waits` sleeps
// for a lock and sends nothing, and `control` sends its request. Once the
// server answers, all three end.
struct Overlap {
  std::string_view name;
  Call held;
  Call waits;
  Call control;
};

// `call`'s child, started and sent off.
absl::Status Send(PassthroughServer &server, const Call &call,
                  std::optional<FlushChild> &child) {
  ASSIGN_OR_RETURN(FlushChild started, FlushChild::Start(server,
                                                         server.In(call.path),
                                                         call.action));
  return child.emplace(std::move(started)).Trigger();
}

void ExpectEnds(PassthroughServer &server, const Call &call,
                FlushChild &child) {
  ASSERT_THAT(server.ServeUntil(child.pidfd()), IsOk());
  ASSERT_OK_AND_ASSIGN(int status, child.Reap());
  EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == call.error) << status;
}

void ExpectWaits(const Overlap &overlap) {
  SCOPED_TRACE(overlap.name);
  ASSERT_OK_AND_ASSIGN(std::string backing, NewBackingFile(overlap.name));
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<PassthroughServer> server,
      PassthroughServer::Start(overlap.name, backing, false));
  // Pre-cache the names so that no call asks for one before it locks.
  ASSERT_THAT(server->Serve([&]() -> absl::Status {
    for (std::string_view name : {"f", "empty", "other"}) {
      RETURN_IF_ERROR(
          BackingFstatat(DirFd::kCwd, server->In(name), 0).status());
    }
    return absl::OkStatus();
  }),
              IsOk());

  // Declared before `reply_held` so that it answers the held request before any
  // child's destructor kills and drains its child; otherwise an assertion that
  // fails meanwhile hangs in ~FlushChild, which waits for a child that is stuck
  // in state 'D' or waits for the reply.
  std::optional<FlushChild> held;
  std::optional<FlushChild> waits;
  std::optional<FlushChild> control;
  std::optional<std::string> held_request;
  absl::Cleanup reply_held = [&] {
    if (held_request.has_value()) {
      server->AnswerMessage(*held_request);
      held_request.reset();
    }
  };
  ASSERT_THAT(Send(*server, overlap.held, held), IsOk());
  while (!held_request.has_value()) {
    ASSERT_THAT(syscalls::poll(server->device(), POLLIN, 0),
                IsOkAndHolds(POLLIN));
    ASSERT_OK_AND_ASSIGN(std::string msg, server->ReadOne());
    if (Load<fuse_in_header>(std::span<const char>(msg)).opcode ==
        overlap.held.opcode) {
      held_request = std::move(msg);
    } else {
      server->AnswerMessage(msg);
    }
  }
  ASSERT_THAT(ProcStateOf(held->pid()), IsOkAndHolds('S'));
  ASSERT_THAT(syscalls::poll(server->device(), POLLIN, 0), IsOkAndHolds(0));

  ASSERT_THAT(Send(*server, overlap.waits, waits), IsOk());
  EXPECT_THAT(ProcStateOf(waits->pid()), IsOkAndHolds('D'));
  EXPECT_THAT(syscalls::poll(server->device(), POLLIN, 0), IsOkAndHolds(0));

  ASSERT_THAT(Send(*server, overlap.control, control), IsOk());
  EXPECT_THAT(ProcStateOf(control->pid()), IsOkAndHolds('S'));
  EXPECT_THAT(syscalls::poll(server->device(), POLLIN, 0),
              IsOkAndHolds(POLLIN));

  std::move(reply_held).Invoke();
  ExpectEnds(*server, overlap.held, *held);
  ExpectEnds(*server, overlap.waits, *waits);
  ExpectEnds(*server, overlap.control, *control);
  // Each request was sent once. (A LOOKUP is also how a name was pre-cached,
  // and what an open that creates sends first.)
  const std::array<Call, 3> calls = {overlap.held, overlap.waits,
                                     overlap.control};
  for (const Call &call : calls) {
    if (call.opcode == FUSE_LOOKUP) continue;
    EXPECT_EQ(server->opcodes().at(call.opcode),
              absl::c_count_if(calls, [&](const Call &other) {
                return other.opcode == call.opcode;
              }));
  }
}

// From before FUSE_RMDIR is sent until its reply, the kernel holds the parent
// directory's lock (fs/namei.c: do_rmdir at v6.12 and v6.18, filename_rmdir's
// start_dirop at v7.3-rc7): another change in the same parent waits in state
// 'D' without sending a request, while a change in another directory is sent.
TEST(PassthroughRightsFactsTest, NoOtherChangeIsSentWhileRmdirWaits) {
  ASSERT_THAT(PinToCpuZero(), IsOk());
  ExpectWaits({.name = "rmdir_lock",
               .held = {ChildAction::kRmdir, "empty", FUSE_RMDIR},
               .waits = {ChildAction::kUnlink, "f", FUSE_UNLINK},
               .control = {ChildAction::kMkdir, "other/n", FUSE_MKDIR, EPERM}});
}

// An open that creates holds the directory's lock for itself until FUSE_CREATE
// is answered (fs/namei.c:open_last_lookups, in v7.3-rc7 lookup_open). The
// first lookup of a name (lookup_slow) and a listing (fs/readdir.c:iterate_dir)
// share that lock, so neither is sent meanwhile. dcfs records what they find
// (formal/late_requests.tla). A name that the kernel has already is asked for
// again with no lock (fs/fuse/dir.c:fuse_dentry_revalidate).
// No proof: fusewire's table of the locks that a request is sent under, which
// is derived from the kernel's source (kernel/extract/table.txt), has
// fuse_atomic_open with the lock shared too. It does not tell that an open
// without O_CREAT, which shares it, sends no CREATE.
TEST(PassthroughRightsFactsTest, ACreateKeepsLookupAndListingAway) {
  ASSERT_THAT(PinToCpuZero(), IsOk());
  constexpr Call kCreate = {ChildAction::kCreate, "new", FUSE_CREATE, EPERM};
  ExpectWaits({.name = "create_lookup",
               .held = kCreate,
               .waits = {ChildAction::kStat, "absent", FUSE_LOOKUP, ENOENT},
               .control = {ChildAction::kStat, "other/absent", FUSE_LOOKUP,
                           ENOENT}});
  ExpectWaits(
      {.name = "create_listing",
       .held = kCreate,
       .waits = {ChildAction::kList, ".", FUSE_READDIR},
       .control = {ChildAction::kList, "other", FUSE_READDIR}});
}

}  // namespace
}  // namespace dcfs
