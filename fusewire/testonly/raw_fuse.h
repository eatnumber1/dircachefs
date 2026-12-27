// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A FUSE server of the test's own on /dev/fuse (no libfuse, no dcfs), for the
// guest tests that pin what the kernel sends: it serves a small tree, answers
// each request so that the syscall of the test returns, and keeps every
// message it reads, which //fusewire:fuse_wire then decodes. The golden request
// bytes of docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 4, are
// the kernel's own, never typed. Every wait is for an event, never a time.
#ifndef FUSEWIRE_TESTONLY_RAW_FUSE_H_
#define FUSEWIRE_TESTONLY_RAW_FUSE_H_

#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep
#include <linux/fuse.h>
// include-cleaner looks for RENAME_* in <linux/fs.h> or in <stdio.h>, by which
// a file that includes this one has first; never in <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdio.h>  // IWYU pragma: keep
#include <sys/poll.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_fuse_backing_open.h"  // IWYU pragma: keep
#include "bedrock/ioctl_requests.h"           // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/fuse_read_buffer.h"
#include "fusewire/testonly/observed.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {

// chosen: the nodes the server has from the start, and the first node id of
// the ones it makes.
inline constexpr uint64_t kRoot = FUSE_ROOT_ID;
inline constexpr uint64_t kFile = 2;
inline constexpr uint64_t kOtherFile = 3;
inline constexpr uint64_t kDir = 4;
inline constexpr uint64_t kLink = 5;
inline constexpr uint64_t kFirstMade = 10;
inline constexpr uint64_t kFileSize = 8192;
inline constexpr std::string_view kLinkTarget = "t";
// A file's handle is this plus its node id, a directory's the next, a created
// file's the one after, so that a request's fh says which node it opened.
inline constexpr uint64_t kFileHandle = 1000;
inline constexpr uint64_t kDirHandle = 2000;
inline constexpr uint64_t kCreatedHandle = 3000;
// The largest WRITE the server takes, and so (with the headers) the size of
// the buffer it reads with (fs/fuse/dev.c:fuse_dev_do_read).
inline constexpr uint32_t kMaxWrite = uint32_t{128} * 1024;
inline constexpr size_t kReadBuffer = size_t{256} * 1024;
inline constexpr uint32_t kFusePage = 4096;
inline constexpr std::string_view kXattrValue = "v";
inline constexpr std::string_view kCapabilityName = "security.capability";
// A vfs_cap_data of VFS_CAP_REVISION_2 that grants CAP_CHOWN (bit 0).
inline constexpr std::string_view kCapabilityValue =
    std::string_view("\0\0\0\2\1\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 20);
inline constexpr std::string_view kXattrList = std::string_view("user.k\0", 7);
// The permission bits (S_IRWXUGO | S_ISUID | S_ISGID | S_ISVTX) and the modes
// the server's nodes have.
inline constexpr mode_t kPermissionBits = 07777;
inline constexpr mode_t kDirMode = 0755;
inline constexpr mode_t kFileMode = 0644;
inline constexpr mode_t kLinkMode = 0777;
// The inode numbers of the directory entries the server lists.
inline constexpr uint64_t kFirstEntryIno = 100;

inline struct stat StatOf(uint64_t ino, mode_t mode, uint64_t size) {
  struct stat st = {};
  st.st_ino = ino;
  st.st_mode = mode;
  st.st_nlink = S_ISDIR(mode) ? 2 : 1;
  st.st_size = static_cast<off_t>(size);
  st.st_blksize = kFusePage;
  return st;
}

struct Node {
  struct stat st = {};
  std::string target = {};
  uint64_t generation = 1;
};

// The shape key (observed.h) of every message that any RawFuse of this
// process read, so that a test binary can say at its end which shapes its
// kernel sent (kernel_facts_fuse_requests_test).
inline ShapeSet &ObservedShapes() {
  static absl::NoDestructor<ShapeSet> shapes;
  return *shapes;
}

// What the INIT replies of every RawFuse of this process granted, for the
// check that the shape keys mean what they say (InitReplyProblem): the
// lowest minor replied and every flag granted.
struct InitRepliesSent {
  uint32_t lowest_minor = kNoInitReply;
  uint64_t granted_flags = 0;
};
inline InitRepliesSent &ObservedInitReplies() {
  static InitRepliesSent replies;
  return replies;
}

// A FUSE server of a small tree on a mount of its own. It answers what the
// kernel asks (a fixed tree, and the objects the tests make in it), and
// keeps each message it read.
class RawFuse {
 public:
  struct Options {
    // FUSE_DO_READDIRPLUS: READDIRPLUS for every directory read.
    bool readdirplus = false;
    // FUSE_EXPORT_SUPPORT: the server answers LOOKUP of "." and "..", and the
    // kernel then makes file handles of its inodes (name_to_handle_at).
    bool export_support = false;
    // As dcfs's mount is made (fuse_init_policy.cc, dir_cache_fs.cc): the
    // kernel is offered DO_READDIRPLUS and READDIRPLUS_AUTO, and the entries
    // and the attributes of what a lookup or a listing replies have infinite
    // timeouts (not those of GETATTR, SETATTR or a negative entry, which dcfs
    // gives others), so what the kernel knows it does not ask again.
    bool dcfs_policy = false;
    // FUSE_PASSTHROUGH: the server may register backing files
    // (FUSE_DEV_IOC_BACKING_OPEN) and answer an OPEN with one's id.
    bool passthrough = false;
    // With `passthrough`: how many filesystems may lie on one another, the
    // FUSE one included (fs/fuse/backing.c:fuse_backing_open's ELOOP).
    uint32_t max_stack_depth = 1;
    // FUSE_ASYNC_READ, which dcfs grants: a readahead does not wait for its
    // reply.
    bool async_read = false;
    // FUSE_CACHE_SYMLINKS: the kernel keeps the target of a symlink.
    bool cache_symlinks = false;
    // The entries of what a lookup or a listing replies have a timeout of 0,
    // whatever dcfs_policy says: as dcfs replies of what may be below a name of
    // dcfs.mountpoints.
    bool entries_expire = false;
    // FUSE_POSIX_ACL: the kernel keeps the ACLs it reads in the inode.
    bool posix_acl = false;
    // The mount option default_permissions: the kernel checks each access.
    bool default_permissions = false;
    // FUSE_HANDLE_KILLPRIV_V2: a write that must clear the set-id bits sends a
    // SETATTR at once, no GETATTR before it (fs/fuse/dir.c:fuse_setattr).
    bool handle_killpriv_v2 = false;
    // The attributes a GETATTR replies have an infinite timeout.
    bool getattr_lasts = false;
  };
  // How a LOOKUP of "." answers in place of the node itself (see
  // AnswerDotWith).
  enum class DotAnswer { kAnotherNode, kAnotherGeneration, kNotFound };

  static absl::StatusOr<std::unique_ptr<RawFuse>> Mount(std::string_view name,
                                                        Options options) {
    std::string mountpoint =
        absl::StrCat(absl::StripSuffix(::testing::TempDir(), "/"), "/", name);
    std::string source(name);
    RETURN_IF_ERROR(syscalls::mkdir(mountpoint, kDirMode));
    // Not blocking: a poll that saw the device readable does not promise a
    // message (a killed caller's request leaves it).
    ASSIGN_OR_RETURN(
        FileDescriptor device,
        BackingOpenat(DirFd::Cwd(), "/dev/fuse", O_RDWR | O_NONBLOCK));
    std::string data = FuseMountData(device);
    if (options.default_permissions) {
      absl::StrAppend(&data, ",default_permissions,allow_other");
    }
    RETURN_IF_ERROR(
        BackingMount(source.c_str(), mountpoint, "fuse", 0, data.c_str()));
    ASSIGN_OR_RETURN(FuseReadBuffer buffer,
                     FuseReadBuffer::OfSize(kReadBuffer));
    return std::unique_ptr<RawFuse>(new RawFuse(
        std::move(mountpoint), std::move(device), std::move(buffer), options));
  }

  RawFuse(const RawFuse &) = delete;
  RawFuse &operator=(const RawFuse &) = delete;
  RawFuse(RawFuse &&) = delete;
  RawFuse &operator=(RawFuse &&) = delete;

  ~RawFuse() {
    if (!unmounted_) EXPECT_THAT(Unmount(), ::absl_testing::IsOk());
  }

  const std::string &mountpoint() const { return mountpoint_; }
  std::string In(std::string_view name) const {
    return absl::StrCat(mountpoint_, "/", name);
  }
  const FileDescriptor &device() const { return device_; }

  // The id of the thread the last Serve ran its action on: the pid the
  // action's requests carry.
  pid_t caller_thread() const { return caller_thread_; }

  // From now on the root's names are those of the directory `source` now,
  // each with the attributes of the object it names there, and an open of a
  // file is by passthrough: the file is registered at its first open and the
  // registration ended after its last RELEASE, as dcfs does (a file the
  // kernel refuses to register for its depth, ELOOP, is served as "f" is).
  // For before the first Serve.
  absl::Status Mirror(std::string_view source) {
    nodes_ = {{kRoot, nodes_[kRoot]}};
    names_.clear();
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(source));
    for (std::string &name : names) {
      ASSIGN_OR_RETURN(
          FileDescriptor path,
          BackingOpenat(DirFd::Cwd(), absl::StrCat(source, "/", name),
                        O_PATH | O_NOFOLLOW));
      uint64_t id = MakeNode(0);
      mirrored_[id] = {.path = std::move(path)};
      names_[{kRoot, std::move(name)}] = id;
    }
    return absl::OkStatus();
  }

  // Ends every registration that an open still has, as a daemon that stops in
  // order does.
  absl::Status EndRegistrations() {
    for (auto &[id, file] : mirrored_) RETURN_IF_ERROR(EndRegistration(file));
    return absl::OkStatus();
  }

  // The server's death: the close of the device, which this process alone may
  // hold, aborts the connection (fs/fuse/dev.c:fuse_dev_release). Its
  // registrations and its mount stay; the test unmounts it.
  absl::Status Die() {
    unmounted_ = true;
    return device_.Close();
  }

  // Unmounts, answering what the kernel sends meanwhile.
  absl::Status Unmount() {
    unmounted_ = true;
    return Serve([this] { return BackingUmount2(mountpoint_, 0); });
  }

  // Gives node `id` to a new object: `parent`'s name `name` leads to it, and
  // every later reply names it with `generation`. For between two Serves, or
  // in what OnNext calls.
  void ReuseNode(uint64_t id, uint64_t generation, std::string name,
                 uint64_t parent = kRoot) {
    nodes_[id].generation = generation;
    names_[{parent, std::move(name)}] = id;
  }

  // Whom `node` lets in: its owner, group and mode, and its ACL, or none if
  // empty. For between two Serves.
  void SetAccess(uint64_t node, uid_t uid, gid_t gid, mode_t mode,
                 std::vector<uint8_t> acl = {}) {
    struct stat &st = nodes_[node].st;
    st.st_uid = uid;
    st.st_gid = gid;
    st.st_mode = (st.st_mode & S_IFMT) | mode;
    acls_[node] = std::string(acl.begin(), acl.end());
  }

  // Whether `node` has a security.capability: from the SETXATTR of one until
  // its next SETATTR. A REMOVEXATTR of it is answered EOPNOTSUPP and removes
  // nothing. For between two Serves.
  bool HasCapability(uint64_t node) const { return capable_.contains(node); }

  // Adds `count` files named `prefix` and a number to directory `parent`, so
  // that a listing of it takes more than one reply. For between two Serves.
  void AddFiles(uint64_t parent, int count, std::string_view prefix) {
    for (int i = 0; i < count; ++i) {
      uint64_t id = MakeNode(S_IFREG | kFileMode);
      names_[{parent, absl::StrCat(prefix, absl::Dec(i, absl::kZeroPad3))}] =
          id;
    }
  }

  // From now on the LOOKUPs of "." in directory or file `node` are answered
  // as `how` says: with another node, with the node's own id and another
  // generation, or not found (ENOENT). For between two Serves.
  void AnswerDotWith(uint64_t node, DotAnswer how) { dot_[node] = how; }
  void AnswerDotNormally(uint64_t node) { dot_.erase(node); }

  // From now on the kernel is told that a node's attributes are invalid while
  // it waits for the reply of a GETXATTR of the node. For between two Serves.
  void InvalidateDuringGetxattr() { invalidate_during_getxattr_ = true; }

  // Makes the next request COPY_FILE_RANGE_64 answered ENOSYS, as a server
  // that does not know it (the kernel then asks with COPY_FILE_RANGE).
  void RefuseWideCopyOnce() { refuse_wide_copy_ = true; }
  // From now on every copy is answered EOPNOTSUPP.
  void DeclineCopies() { decline_copies_ = true; }

  // Calls `act` when the next request of one of `opcodes` is to be answered,
  // once: true if it has answered it (Send, Fail), false for the server's own
  // answer.
  void OnNext(std::vector<uint32_t> opcodes,
              absl::AnyInvocable<bool(const RequestHeader &)> act) {
    on_next_ = {.opcodes = std::move(opcodes), .act = std::move(act)};
  }
  void OnNext(uint32_t opcode,
              absl::AnyInvocable<bool(const RequestHeader &)> act) {
    OnNext(std::vector<uint32_t>{opcode}, std::move(act));
  }
  // Whether no request has called it yet.
  bool ActIsDue() const { return on_next_.act != nullptr; }

  // Runs `action` (a Status or StatusOr result) on a thread of its own and
  // answers the requests it makes until it returns; its result. With
  // `read_after`, the device is not read until `action` has returned: for an
  // action that only queues requests the server must not read one by one (a
  // FORGET).
  template <typename Action>
  std::invoke_result_t<Action &> Serve(Action action, bool read_after = false) {
    using Result = std::invoke_result_t<Action &>;
    ASSIGN_OR_RETURN(FileDescriptor done, syscalls::eventfd(0));
    std::promise<pid_t> started;
    std::future<pid_t> thread = started.get_future();
    std::future<Result> result =
        std::async(std::launch::async, [&]() -> Result {
          started.set_value(syscalls::gettid());
          Result outcome = action();
          EXPECT_THAT(syscalls::eventfd_write(done, 1), ::absl_testing::IsOk());
          return outcome;
        });
    bool reading = !read_after;
    while (true) {
      // An entry with no descriptor is ignored: the device is not polled
      // before the action has returned, if the server reads after.
      syscalls::PollEntry fds[] = {
          reading ? syscalls::PollEntry{.fd = device_, .events = POLLIN}
                  : syscalls::PollEntry{},
          {.fd = done, .events = POLLIN}};
      absl::StatusOr<int> polled =
          syscalls::poll(fds, absl::InfiniteDuration());
      if (!polled.ok()) {
        ADD_FAILURE() << polled.status();
        break;
      }
      bool device_ready = fds[0].revents != 0;
      bool action_done = fds[1].revents != 0;
      if (!reading && action_done) {
        reading = true;
        continue;
      }
      if (device_ready) {
        if (!ReadAndAnswer()) break;
        continue;
      }
      if (action_done) break;
    }
    caller_thread_ = thread.get();
    return result.get();
  }

  // Reads and answers what is queued now, waiting for nothing: a FORGET above
  // all, which a kernel may let later requests overtake (fs/fuse/dev.c:
  // fuse_dev_do_read's forget_batch), so that a Barrier does not show it.
  void ReadQueued() {
    while (true) {
      auto ready = syscalls::poll(device_, POLLIN, 0);
      EXPECT_THAT(ready, ::absl_testing::IsOk());
      if (!ready.ok() || *ready == 0 || !ReadAndAnswer()) return;
    }
  }

  // Reads one message, waiting for it: poll, then a read that may find none
  // (a request that left the device meanwhile). Empty once the connection is
  // aborted.
  std::optional<std::string> Next() {
    while (true) {
      auto ready = syscalls::poll(device_, POLLIN, -1);
      if (!ready.ok()) {
        ADD_FAILURE() << ready.status();
        return std::nullopt;
      }
      absl::StatusOr<std::span<const char>> read = buffer_.Read(device_);
      if (read.ok()) {
        std::string message(read->data(), read->size());
        ObservedShapes().insert(ShapeKey(message));
        return message;
      }
      if (StatusToErrno(read.status()) == ENODEV) return std::nullopt;
      if (StatusToErrno(read.status()) != EAGAIN) {
        ADD_FAILURE() << read.status();
        return std::nullopt;
      }
    }
  }

  // Keeps `message` as read, and answers it as Serve does.
  void Take(std::string message) {
    ObservedShapes().insert(ShapeKey(message));
    log_.push_back(std::move(message));
    Answer(log_.back());
  }

  // How many messages have been read: a mark for Decoded(from).
  size_t LogSize() const { return log_.size(); }

  // The messages read from the `from`th on, decoded; from 0 on, INIT is
  // first. They point into the log.
  std::vector<DecodedRequest> Decoded(size_t from = 0) const {
    std::vector<DecodedRequest> all;
    SessionState state =
        from == 0 ? SessionState::kAwaitingInit : SessionState::kInitialized;
    for (size_t i = from; i < log_.size(); ++i) {
      const std::string &message = log_[i];
      absl::StatusOr<DecodedRequest> decoded =
          DecodeDeviceMessage(std::span<const char>(message), state);
      if (!decoded.ok()) {
        ADD_FAILURE() << decoded.status();
        continue;
      }
      all.push_back(*decoded);
      state = SessionState::kInitialized;
    }
    return all;
  }

  // The reply of `unique` with `body`, or its error.
  void Send(uint64_t unique, std::string_view body) {
    WireBytes<kFuseOutHeaderSize> header =
        EncodeReplyHeader(unique, static_cast<uint32_t>(body.size()));
    std::string bytes(header.data(), header.size());
    bytes.append(body);
    Write(bytes);
  }
  template <size_t kSize>
  void Send(uint64_t unique, const WireBytes<kSize> &body) {
    Send(unique, std::string_view(body.data(), body.size()));
  }
  // The reply of a STATFS.
  void SendStatfs(uint64_t unique) {
    struct statvfs stats = {};
    stats.f_bsize = kFusePage;
    Send(unique, EncodeStatfs(stats));
  }
  void Fail(uint64_t unique, ReplyError error) {
    WireBytes<kFuseOutHeaderSize> header = EncodeErrorReply(unique, error);
    Write(std::string(header.data(), header.size()));
  }
  void Write(const std::string &bytes) {
    absl::StatusOr<size_t> written =
        BackingWrite(device_, bytes.data(), bytes.size());
    // ENOENT: the request was interrupted or aborted meanwhile.
    if (!written.ok() && StatusToErrno(written.status()) != ENOENT) {
      ADD_FAILURE() << "reply failed: " << written.status();
    }
  }

 private:
  RawFuse(std::string mountpoint, FileDescriptor device, FuseReadBuffer buffer,
          Options options)
      : mountpoint_(std::move(mountpoint)),
        device_(std::move(device)),
        buffer_(std::move(buffer)),
        options_(options) {
    nodes_[kRoot] = {.st = StatOf(kRoot, S_IFDIR | kDirMode, 0)};
    nodes_[kFile] = {.st = StatOf(kFile, S_IFREG | kFileMode, kFileSize)};
    nodes_[kOtherFile] = {
        .st = StatOf(kOtherFile, S_IFREG | kFileMode, kFileSize)};
    nodes_[kDir] = {.st = StatOf(kDir, S_IFDIR | kDirMode, 0)};
    nodes_[kLink] = {
        .st = StatOf(kLink, S_IFLNK | kLinkMode, kLinkTarget.size()),
        .target = std::string(kLinkTarget)};
    names_[{kRoot, "f"}] = kFile;
    names_[{kRoot, "g"}] = kOtherFile;
    names_[{kRoot, "d"}] = kDir;
    names_[{kRoot, "l"}] = kLink;
  }

  // False once the connection is aborted.
  bool ReadAndAnswer() {
    absl::StatusOr<std::span<const char>> read = buffer_.Read(device_);
    if (read.ok()) {
      Take(std::string(read->data(), read->size()));
      return true;
    }
    int error = StatusToErrno(read.status());
    if (error == EAGAIN) return true;
    // ECONNABORTED: this read took a request while the abort was under way
    // (fs/fuse/dev.c:fuse_dev_do_read, Linux v6.12, v6.18 and v7.3-rc7).
    // Read, not pinned: no test can hold the kernel there.
    if (error != ENODEV && error != ECONNABORTED) {
      ADD_FAILURE() << read.status();
    }
    return false;
  }

  uint64_t MakeNode(mode_t mode, std::string target = "") {
    uint64_t id = next_node_++;
    nodes_[id] = {.st = StatOf(id, mode, target.size()),
                  .target = std::move(target)};
    return id;
  }

  // An object of the mirrored directory.
  struct Mirrored {
    FileDescriptor path;                               // O_PATH
    std::optional<int32_t> backing_id = std::nullopt;  // while registered
    int opens = 0;
  };

  absl::Status Register(Mirrored &file) {
    ASSIGN_OR_RETURN(FileDescriptor opened,
                     syscalls::open(ProcFdPath(file.path), O_RDWR));
    absl::StatusOr<int> id =
        BackingIoctl<FUSE_DEV_IOC_BACKING_OPEN>(device_, opened);
    if (!id.ok() && StatusToErrno(id.status()) == ELOOP) {
      return absl::OkStatus();
    }
    RETURN_IF_ERROR(id.status());
    file.backing_id = *id;
    return absl::OkStatus();
  }
  absl::Status EndRegistration(Mirrored &file) {
    std::optional<int32_t> id = std::exchange(file.backing_id, std::nullopt);
    if (!id.has_value()) return absl::OkStatus();
    auto number = static_cast<uint32_t>(*id);
    return BackingIoctl<FUSE_DEV_IOC_BACKING_CLOSE>(device_, &number).status();
  }

  // The backing id an OPEN of node `id` is answered with, if any.
  std::optional<int32_t> OpenedBy(uint64_t id) {
    auto it = mirrored_.find(id);
    if (it == mirrored_.end()) return std::nullopt;
    if (it->second.opens++ == 0) {
      EXPECT_THAT(Register(it->second), ::absl_testing::IsOk());
    }
    return it->second.backing_id;
  }
  void Released(uint64_t id) {
    auto it = mirrored_.find(id);
    if (it == mirrored_.end() || --it->second.opens > 0) return;
    EXPECT_THAT(EndRegistration(it->second), ::absl_testing::IsOk());
  }

  // Node `id`'s attributes: a mirrored object's are its own now.
  const struct stat &AttrOf(uint64_t id) {
    struct stat &st = nodes_[id].st;
    if (auto it = mirrored_.find(id); it != mirrored_.end()) {
      absl::StatusOr<struct stat> now = BackingFstat(it->second.path);
      EXPECT_THAT(now, ::absl_testing::IsOk());
      if (now.ok()) st = *now;
      st.st_ino = id;
    }
    return st;
  }

  EntryReply EntryOf(uint64_t id) {
    return {.nodeid = id,
            .generation = nodes_[id].generation,
            .attr = AttrOf(id),
            .entry_timeout = options_.entries_expire ? absl::ZeroDuration()
                                                     : absl::InfiniteDuration(),
            .attr_timeout = options_.dcfs_policy ? absl::InfiniteDuration()
                                                 : absl::ZeroDuration()};
  }

  void Answer(const std::string &message) {
    absl::StatusOr<DecodedRequest> decoded =
        DecodeDeviceMessage(std::span<const char>(message), state_);
    auto header = Load<fuse_in_header>(std::span<const char>(message));
    if (!decoded.ok()) {
      ADD_FAILURE() << "undecodable request: " << decoded.status();
      Fail(header.unique, ReplyError::Of<EIO>());
      return;
    }
    state_ = SessionState::kInitialized;
    if (on_next_.act &&
        std::ranges::count(on_next_.opcodes, header.opcode) != 0) {
      if (std::exchange(on_next_, {}).act(decoded->header)) return;
    }
    std::visit(Answerer{.s = *this, .h = decoded->header}, decoded->body);
  }

  // The node whose name leads to `id` (the root's own parent is the root).
  uint64_t ParentOf(uint64_t id) const {
    for (const auto &[key, node] : names_) {
      if (node == id) return key.first;
    }
    return kRoot;
  }

  // A LOOKUP of "." or "..": the node itself or its parent, as an export
  // server answers (FUSE_EXPORT_SUPPORT), unless AnswerDotWith says else.
  void AnswerDot(const RequestHeader &h, std::string_view name) {
    uint64_t id = name == "." ? h.nodeid : ParentOf(h.nodeid);
    if (!nodes_.contains(id)) {
      Fail(h.unique, ReplyError::Of<ENOENT>());
      return;
    }
    auto how = dot_.find(h.nodeid);
    if (name == "." && how != dot_.end()) {
      if (how->second == DotAnswer::kNotFound) {
        Fail(h.unique, ReplyError::Of<ENOENT>());
        return;
      }
      // Another node has the generation the node has, so that the node id
      // alone tells the reply from the one asked for.
      EntryReply entry =
          EntryOf(how->second == DotAnswer::kAnotherNode ? kOtherFile : id);
      if (how->second == DotAnswer::kAnotherNode) {
        entry.generation = nodes_[id].generation;
      }
      if (how->second == DotAnswer::kAnotherGeneration) ++entry.generation;
      Send(h.unique, EncodeEntry(entry));
      return;
    }
    Send(h.unique, EncodeEntry(EntryOf(id)));
  }

  struct Intercept {
    std::vector<uint32_t> opcodes = {};
    absl::AnyInvocable<bool(const RequestHeader &)> act = nullptr;
  };

  struct Answerer {
    RawFuse &s;
    const RequestHeader &h;

    void operator()(const InitRequest &r) {
      InitGrants grants(r.offer);
      if (s.options_.readdirplus || s.options_.dcfs_policy) {
        grants.Grant(InitFlag::kDoReaddirplus);
      }
      if (s.options_.dcfs_policy) grants.Grant(InitFlag::kReaddirplusAuto);
      if (s.options_.posix_acl) grants.Grant(InitFlag::kPosixAcl);
      if (s.options_.handle_killpriv_v2) {
        grants.Grant(InitFlag::kHandleKillprivV2);
      }
      if (s.options_.export_support) grants.Grant(InitFlag::kExportSupport);
      if (s.options_.passthrough) {
        // The upper half of the flags counts only with INIT_EXT.
        grants.Grant(InitFlag::kInitExt);
        grants.Grant(InitFlag::kPassthrough);
      }
      if (s.options_.async_read) grants.Grant(InitFlag::kAsyncRead);
      if (s.options_.cache_symlinks) grants.Grant(InitFlag::kCacheSymlinks);
      InitRepliesSent &sent = ObservedInitReplies();
      sent.lowest_minor = std::min(sent.lowest_minor, kFuseProtocolMinor);
      sent.granted_flags |= grants.flags();
      s.Send(h.unique,
             EncodeInit(grants,
                        {.max_readahead = r.offer.max_readahead,
                         .max_write = kMaxWrite,
                         .time_gran = 1,
                         .max_stack_depth = s.options_.passthrough
                                                ? s.options_.max_stack_depth
                                                : 0u}));
    }
    void operator()(const DestroyRequest &) { s.Send(h.unique, ""); }
    void operator()(const LookupRequest &r) {
      if (r.name == "." || r.name == "..") {
        s.AnswerDot(h, r.name);
        return;
      }
      auto it = s.names_.find({h.nodeid, std::string(r.name)});
      // A name the server does not have is a negative entry, which the
      // kernel keeps.
      EntryReply entry = {.entry_timeout = absl::InfiniteDuration(),
                          .attr_timeout = absl::ZeroDuration()};
      if (it != s.names_.end()) entry = s.EntryOf(it->second);
      s.Send(h.unique, EncodeEntry(entry));
    }
    // No reply is read for these (fs/fuse/dev.c:fuse_dev_do_write).
    void operator()(const ForgetRequest &) {}
    void operator()(const BatchForgetRequest &) {}
    void operator()(const InterruptRequest &) {}
    void operator()(const GetattrRequest &) {
      auto it = s.nodes_.find(h.nodeid);
      if (it == s.nodes_.end()) {
        s.Fail(h.unique, ReplyError::Of<ENOENT>());
        return;
      }
      s.Send(h.unique,
             EncodeAttr(s.AttrOf(h.nodeid), s.options_.getattr_lasts
                                                ? absl::InfiniteDuration()
                                                : absl::ZeroDuration()));
    }
    void operator()(const SetattrRequest &r) {
      auto it = s.nodes_.find(h.nodeid);
      if (it == s.nodes_.end()) {
        s.Fail(h.unique, ReplyError::Of<ENOENT>());
        return;
      }
      struct stat &st = it->second.st;
      if (r.changes.mode) {
        st.st_mode = (st.st_mode & S_IFMT) | (r.mode & kPermissionBits);
      }
      if (r.changes.uid) st.st_uid = r.uid;
      if (r.changes.gid) st.st_gid = r.gid;
      if (r.changes.size) st.st_size = static_cast<off_t>(r.size);
      s.capable_.erase(h.nodeid);
      s.Send(h.unique, EncodeAttr(st, absl::ZeroDuration()));
    }
    void operator()(const ReadlinkRequest &) {
      s.Send(h.unique, s.nodes_[h.nodeid].target);
    }
    void operator()(const SymlinkRequest &r) {
      uint64_t id = s.MakeNode(S_IFLNK | kLinkMode, std::string(r.target));
      s.names_[{h.nodeid, std::string(r.name)}] = id;
      s.Send(h.unique, EncodeEntry(s.EntryOf(id)));
    }
    void operator()(const MknodRequest &r) {
      if (s.names_.contains({h.nodeid, std::string(r.name)})) {
        s.Fail(h.unique, ReplyError::Of<EEXIST>());
        return;
      }
      uint64_t id = s.MakeNode(r.mode);
      s.names_[{h.nodeid, std::string(r.name)}] = id;
      s.Send(h.unique, EncodeEntry(s.EntryOf(id)));
    }
    void operator()(const MkdirRequest &r) {
      uint64_t id = s.MakeNode(S_IFDIR | (r.mode & kPermissionBits));
      s.names_[{h.nodeid, std::string(r.name)}] = id;
      s.Send(h.unique, EncodeEntry(s.EntryOf(id)));
    }
    void operator()(const UnlinkRequest &r) {
      s.names_.erase({h.nodeid, std::string(r.name)});
      s.Send(h.unique, "");
    }
    void operator()(const RmdirRequest &r) {
      s.names_.erase({h.nodeid, std::string(r.name)});
      s.Send(h.unique, "");
    }
    void operator()(const RenameRequest &r) {
      auto it = s.names_.find({h.nodeid, std::string(r.oldname)});
      if (it == s.names_.end()) {
        s.Fail(h.unique, ReplyError::Of<ENOENT>());
        return;
      }
      uint64_t id = it->second;
      if ((r.flags & RENAME_WHITEOUT) != 0) {
        it->second = s.MakeNode(S_IFCHR);
      } else {
        s.names_.erase(it);
      }
      s.names_[{r.newdir, std::string(r.newname)}] = id;
      if ((r.flags & RENAME_WHITEOUT) != 0) {
        // A character device of number 0 is a whiteout. An overlayfs mounts
        // with a FUSE upper only if it can make one so
        // (fs/overlayfs/super.c:ovl_make_workdir).
        s.names_[{h.nodeid, std::string(r.oldname)}] = s.MakeNode(S_IFCHR);
      }
      s.Send(h.unique, "");
    }
    void operator()(const LinkRequest &r) {
      s.names_[{h.nodeid, std::string(r.newname)}] = r.oldnodeid;
      s.Send(h.unique, EncodeEntry(s.EntryOf(r.oldnodeid)));
    }
    void operator()(const OpenRequest &) {
      s.Send(h.unique, EncodeOpen({.fh = kFileHandle + h.nodeid,
                                   .backing_id = s.OpenedBy(h.nodeid)}));
    }
    void operator()(const OpendirRequest &) {
      s.Send(h.unique, EncodeOpen({.fh = kDirHandle + h.nodeid,
                                   .backing_id = std::nullopt}));
    }
    void operator()(const ReadRequest &r) {
      uint64_t end = std::min<uint64_t>(r.offset + r.size, kFileSize);
      s.Send(h.unique, std::string(end > r.offset ? end - r.offset : 0, 'r'));
    }
    void operator()(const ReaddirRequest &r) {
      Dirents(r.offset, r.size, false);
    }
    void operator()(const ReaddirplusRequest &r) {
      Dirents(r.offset, r.size, true);
    }
    void operator()(const WriteRequest &r) {
      s.Send(h.unique, EncodeWritten(static_cast<uint32_t>(r.data.size())));
    }
    void operator()(const StatfsRequest &) { s.SendStatfs(h.unique); }
    void operator()(const ReleaseRequest &) {
      s.Released(h.nodeid);
      s.Send(h.unique, "");
    }
    void operator()(const ReleasedirRequest &) { s.Send(h.unique, ""); }
    void operator()(const FsyncRequest &) { s.Send(h.unique, ""); }
    void operator()(const FsyncdirRequest &) { s.Send(h.unique, ""); }
    void operator()(const SetxattrRequest &r) {
      if (r.name == kCapabilityName) s.capable_.insert(h.nodeid);
      s.Send(h.unique, "");
    }
    void operator()(const GetxattrRequest &r) {
      if (s.invalidate_during_getxattr_) {
        // (A negative offset: no page is dropped.)
        WireBytes<kFuseInvalInodeSize> inval =
            EncodeInvalInode(h.nodeid, /*offset=*/-1, /*length=*/0);
        s.Write(std::string(inval.data(), inval.size()));
      }
      std::string_view value = kXattrValue;
      auto acl = s.acls_.find(h.nodeid);
      if (r.name == "system.posix_acl_access" && acl != s.acls_.end() &&
          !acl->second.empty()) {
        value = acl->second;
      } else if (r.name == kCapabilityName && s.HasCapability(h.nodeid)) {
        value = kCapabilityValue;
      } else if (r.name != "user.k") {
        // The kernel asks for a file's capability before a change of it.
        s.Fail(h.unique, ReplyError::Of<ENODATA>());
        return;
      }
      if (r.size == 0) {
        s.Send(h.unique, EncodeXattrSize(static_cast<uint32_t>(value.size())));
      } else {
        s.Send(h.unique, value);
      }
    }
    void operator()(const ListxattrRequest &r) {
      if (r.size == 0) {
        s.Send(h.unique, EncodeXattrSize(kXattrList.size()));
      } else {
        s.Send(h.unique, kXattrList);
      }
    }
    void operator()(const RemovexattrRequest &r) {
      if (r.name == kCapabilityName && s.HasCapability(h.nodeid)) {
        s.Fail(h.unique, ReplyError::Of<EOPNOTSUPP>());
        return;
      }
      s.Send(h.unique, "");
    }
    void operator()(const FlushRequest &) { s.Send(h.unique, ""); }
    void operator()(const AccessRequest &) { s.Send(h.unique, ""); }
    void operator()(const CreateRequest &r) {
      auto [name, absent] =
          s.names_.try_emplace({h.nodeid, std::string(r.name)});
      if (!absent && (r.flags & O_EXCL) != 0) {
        s.Fail(h.unique, ReplyError::Of<EEXIST>());
        return;
      }
      if (absent) {
        name->second = s.MakeNode(S_IFREG | (r.mode & kPermissionBits));
      }
      uint64_t id = name->second;
      s.Send(h.unique,
             EncodeCreate(s.EntryOf(id), {.fh = kCreatedHandle + id,
                                          .backing_id = std::nullopt}));
    }
    void operator()(const TmpfileRequest &r) {
      uint64_t id = s.MakeNode(S_IFREG | (r.mode & kPermissionBits));
      s.Send(h.unique,
             EncodeCreate(s.EntryOf(id), {.fh = kCreatedHandle + id,
                                          .backing_id = std::nullopt}));
    }
    void operator()(const FuseIoctlRequest &r) {
      s.Send(h.unique, EncodeIoctl(0, std::string(r.out_size, '\0')));
    }
    void operator()(const FallocateRequest &) { s.Send(h.unique, ""); }
    void operator()(const LseekRequest &) { s.Send(h.unique, EncodeLseek(0)); }
    void operator()(const CopyFileRangeRequest &r) {
      if (r.width == CopyWidth::kWide && s.refuse_wide_copy_) {
        s.refuse_wide_copy_ = false;
        s.Fail(h.unique, ReplyError::Of<ENOSYS>());
      } else if (s.decline_copies_) {
        s.Fail(h.unique, ReplyError::Of<EOPNOTSUPP>());
      } else {
        s.Send(h.unique, EncodeCopied(r.width, r.length));
      }
    }
    void operator()(const UnsupportedRequest &) {
      s.Fail(h.unique, ReplyError::Of<ENOSYS>());
    }

    // An export server lists a directory's real names with their node ids as
    // inode numbers, which is how the kernel finds the name of a directory it
    // reconnects (fs/exportfs/expfs.c:get_name).
    void ExportedNames(uint64_t offset, bool plus, DirentWriter &writer) {
      uint64_t at = 0;
      for (const auto &[key, id] : s.names_) {
        if (key.first != h.nodeid || at++ < offset) continue;
        bool fits =
            plus ? writer.AddPlus(key.second, s.EntryOf(id), at)
                 : writer.Add(key.second, id, s.nodes_[id].st.st_mode, at);
        if (!fits) break;
      }
    }

    // The entries "a" and "b" of any directory, from `offset`.
    void Dirents(uint64_t offset, uint32_t size, bool plus) {
      std::string buffer(size, '\0');
      DirentWriter writer{std::span<char>(buffer)};
      if (s.options_.export_support) {
        ExportedNames(offset, plus, writer);
        s.Send(h.unique, std::string_view(buffer.data(), writer.size()));
        return;
      }
      constexpr std::array<std::string_view, 2> kNames = {"a", "b"};
      for (uint64_t i = offset; i < kNames.size(); ++i) {
        uint64_t ino = kFirstEntryIno + i;
        mode_t mode = S_IFREG | kFileMode;
        bool fits = false;
        if (plus) {
          // No node id: the kernel then takes the entry as a name only
          // (fs/fuse/readdir.c:fuse_direntplus_link).
          EntryReply entry = {.attr = StatOf(ino, mode, 0),
                              .entry_timeout = absl::ZeroDuration(),
                              .attr_timeout = absl::ZeroDuration()};
          fits = writer.AddPlus(kNames[i], entry, i + 1);
        } else {
          fits = writer.Add(kNames[i], ino, mode, i + 1);
        }
        if (!fits) break;
      }
      s.Send(h.unique, std::string_view(buffer.data(), writer.size()));
    }
  };

  const std::string mountpoint_;
  FileDescriptor device_;
  FuseReadBuffer buffer_;
  const Options options_;
  bool unmounted_ = false;
  bool refuse_wide_copy_ = false;
  Intercept on_next_;
  bool decline_copies_ = false;
  bool invalidate_during_getxattr_ = false;
  pid_t caller_thread_ = 0;
  SessionState state_ = SessionState::kAwaitingInit;
  absl::btree_map<uint64_t, Node> nodes_;
  absl::btree_map<std::pair<uint64_t, std::string>, uint64_t> names_;
  absl::btree_map<uint64_t, DotAnswer> dot_;
  absl::btree_map<uint64_t, Mirrored> mirrored_;
  absl::btree_map<uint64_t, std::string> acls_;
  absl::btree_set<uint64_t> capable_;
  uint64_t next_node_ = kFirstMade;
  // Every message read; a deque, so that a decoded request's names stay put.
  std::deque<std::string> log_;
};

// The opcode of a message that Next read.
inline uint32_t OpcodeOf(const std::string &message) {
  return Load<fuse_in_header>(std::span<const char>(message)).opcode;
}

// The first request of type `T` that `matches`, with its header; a test
// failure, and an empty request, if there is none.
template <typename T, typename Matches>
std::pair<RequestHeader, T> Find(const std::vector<DecodedRequest> &all,
                                 std::string_view what, Matches matches) {
  for (const DecodedRequest &request : all) {
    const T *body = std::get_if<T>(&request.body);
    if (body != nullptr && matches(request.header, *body)) {
      return {request.header, *body};
    }
  }
  ADD_FAILURE() << "no " << what << " was sent";
  return {};
}

template <typename T>
std::pair<RequestHeader, T> Find(const std::vector<DecodedRequest> &all,
                                 std::string_view what) {
  return Find<T>(all, what,
                 [](const RequestHeader &, const T &) { return true; });
}

template <typename T>
std::vector<std::pair<RequestHeader, T>> FindAll(
    const std::vector<DecodedRequest> &all) {
  std::vector<std::pair<RequestHeader, T>> found;
  for (const DecodedRequest &request : all) {
    if (const T *body = std::get_if<T>(&request.body)) {
      found.emplace_back(request.header, *body);
    }
  }
  return found;
}

// A STATFS of the root, queued after every request the caller made before
// it and never cached by the kernel: when it returns, the server has read
// each of them (fs/fuse/dev.c reads the pending requests in order).
inline absl::Status Barrier(const RawFuse &fuse) {
  ASSIGN_OR_RETURN(
      FileDescriptor root,
      BackingOpenat(DirFd::Cwd(), fuse.mountpoint(), O_PATH | O_DIRECTORY));
  return BackingFstatfs(root).status();
}

// An overlayfs at `merged`, which this makes, with its upper on `fuse`: the
// file "f" is in the upper and not in the lower. The caller unmounts it, in a
// Serve.
inline absl::Status MountOverlayOn(RawFuse &fuse, const std::string &merged) {
  std::string lower = absl::StrCat(merged, "-lower");
  RETURN_IF_ERROR(syscalls::mkdir(lower, kDirMode));
  RETURN_IF_ERROR(syscalls::mkdir(merged, kDirMode));
  return fuse.Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(syscalls::mkdir(fuse.In("upper"), kDirMode));
    RETURN_IF_ERROR(syscalls::mkdir(fuse.In("work"), kDirMode));
    RETURN_IF_ERROR(BackingLinkat(DirFd::Cwd(), fuse.In("f"), DirFd::Cwd(),
                                  fuse.In("upper/f"), 0));
    std::string options =
        absl::StrCat("lowerdir=", lower, ",upperdir=", fuse.In("upper"),
                     ",workdir=", fuse.In("work"));
    return BackingMount("overlay", merged, "overlay", 0, options.c_str());
  });
}

// A mount of the directory `source` at TEST_TMPDIR's `name`, served by the test
// alone as dcfs serves one: its files by passthrough (RawFuse::Mirror), with
// `options` besides. Its connection is initialized.
inline absl::StatusOr<std::unique_ptr<RawFuse>> MountMirror(
    std::string_view name, std::string_view source,
    RawFuse::Options options = {}) {
  options.dcfs_policy = true;
  options.passthrough = true;
  options.default_permissions = true;
  options.posix_acl = true;
  options.handle_killpriv_v2 = true;
  options.getattr_lasts = true;
  ASSIGN_OR_RETURN(std::unique_ptr<RawFuse> fuse,
                   RawFuse::Mount(name, options));
  RETURN_IF_ERROR(fuse->Mirror(source));
  RETURN_IF_ERROR(fuse->Serve([&fuse] { return Barrier(*fuse); }));
  return fuse;
}

}  // namespace dcfs

#endif  // FUSEWIRE_TESTONLY_RAW_FUSE_H_
