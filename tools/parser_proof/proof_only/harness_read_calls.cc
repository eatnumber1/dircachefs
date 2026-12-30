// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions of dcfs/backing.cc, as they are, that read a symlink, an
// object's attributes or the filesystem's size, ask whether a kind of xattr has
// a handler, or sync a directory, with FileHandle::CoOpenQuietly
// (dcfs/file_handle.cc), for crux-llvm, over the stubs of the opens and of the
// calls (read_calls_stubs.cc). One proof for each, by CALL.
//
// Proved, for every answer of the calls:
// - the errno told is that of the call that failed, and none is made after it;
// - FsyncDir and FsyncDirFd: one fsync(2) or fdatasync(2), as it was asked for,
//   of the directory that was asked for;
// - AskSymlink and ReadSymlinkFd: the target, whole, or ERANGE where it became
//   longer since its size was read; and where the object was asked for by its
//   nodeid, it is read on the mount that moves no access time, or not at all;
// - AskAttrs: every attribute that the cache stores, of the descriptor that
//   dcfs holds, or of what the handle reaches or of the root, on that mount
//   too;
// - CoStatFd: every such attribute, of the descriptor that is given;
// - ErrnoWithoutXattrHandler: EOPNOTSUPP exactly where the source's root has no
//   handler for the name, of a kind that the start did not ask for;
// - these five make each call as a coroutine waits, though others are served
//   meanwhile: Context::request is this request's own at the end.
//
// Not covered: how a nodeid is opened, and that a symlink's target or
// attributes are told only if they are those of the row's object
// (harness_open_node.cc); the read of a generation (CoReadGeneration), as the
// row here has none; what CoStatFd takes out of the answer over NFS
// (SettleStat); a symlink that reports no size, as procfs's do; targets of
// other lengths than these.

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/inline_io.h"
#include "dcfs/metadata_cache.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/read_calls_ghost.h"
#include "tools/parser_proof/xattr_context.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {
namespace {

// What CALL says.
enum class Call : uint8_t {
  kSync,
  kSyncFd,
  kAskSymlink,
  kReadSymlinkFd,
  kAskAttrs,
  kStatFd,
  kNoHandler
};
constexpr Call kCall = Call::CALL;

// The descriptor that is given; it is never closed.
union Given {
  Given() : number(static_cast<int>(ReadFd::kGiven)) {}
  Given(const Given &) = delete;
  Given &operator=(const Given &) = delete;
  Given(Given &&) = delete;
  Given &operator=(Given &&) = delete;
  ~Given() {}
  int number;
  FileDescriptor value;
};

void CheckTold(const absl::Status &told, int calls) {
  Check(StatusToErrno(told) == g_calls.error, "another-errno");
  if (told.ok()) Check(g_calls.calls == calls, "not-each-call");
#ifdef VACUITY_ACCEPT
  if (told.ok()) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!told.ok()) Check(false, "vacuity-refuse");
#endif
}

// What `request` answers, whose calls each answer at once here.
template <typename Answer>
Answer AnswerOf(Context &ctx, co::Request<Answer> &request) {
  Request &state = ctx.request;
  g_calls.request = &state;
  g_xattr.request = &state;
  state.unique = kReadUnique;
  request.Start();
  Check(state.unique == kReadUnique, "state-of-another");
  // Whoever begins the read has noted it, but for those of a removed object.
  Check(state.backing_calls ==
            (kCall == Call::kReadSymlinkFd || kCall == Call::kStatFd ? 1 : 0),
        "state-of-another");
  Check(request.result().has_value(), "no-end");
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access): checked right above
  return *std::move(request.result());
}

void ProveSync(Context &ctx, const FileDescriptor &fd) {
  g_calls.datasync = Either("datasync");
  // (An open and a sync.)
  CheckTold(g_calls.by_nodeid
                ? FsyncDir(ctx, ctx.request, kReadInode, g_calls.datasync)
                : FsyncDirFd(fd, g_calls.datasync),
            /*calls=*/2);
}

// What AskSymlink says of the object that is asked for.
absl::StatusOr<std::string> AskedSymlink(Context &ctx) {
  SymlinkQuestion question;
  question.id = kReadInode;
  question.row.handle.handle_type = kReadHandleType;
  InlineIo io;
  co::Request<SymlinkAnswer> request(io, AskSymlink(ctx, question));
  SymlinkAnswer answer = AnswerOf(ctx, request);
  if (!answer.reached.ok()) return answer.reached.status();
  return std::move(answer.target);
}

absl::StatusOr<std::string> AskedByFd(Context &ctx, const FileDescriptor &fd) {
  InlineIo io;
  co::Request<absl::StatusOr<std::string>> request(
      io, ReadSymlinkFd(ctx, ctx.request, fd));
  return AnswerOf(ctx, request);
}

// A target of `length` bytes, of which its statx said `size`.
void ProveSymlink(Context &ctx, const FileDescriptor &fd, size_t length,
                  size_t size) {
  g_calls.target = AnyLongValue(length);
  g_calls.size = size;
  absl::StatusOr<std::string> target =
      g_calls.by_nodeid ? AskedSymlink(ctx) : AskedByFd(ctx, fd);
  if (g_calls.error == 0 && length > size) g_calls.error = ERANGE;
  // The mount, open, statx and readlink.
  constexpr int kByNodeid = 4;
  CheckTold(target.status(), g_calls.by_nodeid ? kByNodeid : 2);
  if (target.ok()) {
    Check(target->size() == length, "another-length");
    Check(*target == g_calls.target.view(), "another-target");
  }
}

void ProveSymlinks(Context &ctx, const FileDescriptor &fd) {
  if (Either("as-its-size")) {
    ProveSymlink(ctx, fd, kLong, kLong);
  } else if (Either("shorter")) {
    ProveSymlink(ctx, fd, kLong, kLonger);
  } else {
    ProveSymlink(ctx, fd, kLonger, kLong);
  }
}

void ProveAskAttrs(Context &ctx, const FileDescriptor &fd) {
  AttrsQuestion question;
  question.id = kReadInode;
  // The calls of one that is not held.
  constexpr int kMountOpenAndStatx = 3;
  int calls = kMountOpenAndStatx;
  if (Either("held")) {
    question.held = &fd;
    calls = 1;
  } else {
    g_calls.by_nodeid = true;
    if (Either("root")) {
      question.id = kRootInode;
    } else {
      question.row.handle.handle_type = kReadHandleType;
    }
  }
  g_calls.every_attribute = true;
  g_calls.size = Any64("size");
  InlineIo io;
  co::Request<absl::StatusOr<ReachedObject>> request(io,
                                                     AskAttrs(ctx, question));
  absl::StatusOr<ReachedObject> answer = AnswerOf(ctx, request);
  CheckTold(answer.status(), calls);
  if (answer.ok()) Check(answer->stx.stx_size == g_calls.size, "another-size");
}

void ProveStatFd(Context &ctx, const FileDescriptor &fd) {
  g_calls.every_attribute = true;
  g_calls.size = Any64("size");
  InlineIo io;
  co::Request<absl::StatusOr<struct statx>> request(
      io, CoStatFd(ctx, ctx.request, fd));
  absl::StatusOr<struct statx> answer = AnswerOf(ctx, request);
  CheckTold(answer.status(), /*calls=*/1);
  if (answer.ok()) Check(answer->stx_size == g_calls.size, "another-size");
}

// Of `name`, which is of no kind in common use, `asked` is asked of the
// source's mount: the prefix alone, if it has one. (Not proved: that the name
// itself is asked for after a prefix that has no handler.)
void ProveNoHandler(Context &ctx, std::string_view name,
                    std::string_view asked) {
  g_xattr = {};
  g_xattr.fd = static_cast<int>(ReadFd::kMount);
  g_xattr.count = 1;
  g_xattr.xattrs[0] = {.name = KnownName(asked), .value = AnyLongValue(kLong)};
  g_xattr.error = AnyError();
  bool by_kind = asked.ends_with('.');
  if (Either("refused")) g_xattr.failing = 0;
  bool none = g_xattr.failing == 0 && g_xattr.error == EOPNOTSUPP;
  Assume(!none || !by_kind);
  InlineIo io;
  co::Request<absl::StatusOr<int>> request(io,
                                           ErrnoWithoutXattrHandler(ctx, name));
  absl::StatusOr<int> told = AnswerOf(ctx, request);
  if (!told.ok()) {
    Check(StatusToErrno(told.status()) == g_calls.error, "another-errno");
    return;
  }
  bool bare = name == asked && by_kind && g_xattr.failing == 0 &&
              g_xattr.error == EINVAL;
  int right = none ? EOPNOTSUPP : 0;
  if (bare) right = EINVAL;
  Check(*told == right, "another-answer");
  Check(g_xattr.calls == 1, "not-each-call");
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (*told != 0) Check(false, "vacuity-refuse");
#endif
}

void ProveNoHandlers(Context &ctx) {
  if (Either("no-kind")) {
    ProveNoHandler(ctx, "ab", "ab");
  } else if (Either("bare")) {
    ProveNoHandler(ctx, "a.", "a.");
  } else {
    ProveNoHandler(ctx, "a.b", "a.");
  }
}

void Prove() {
  XattrContext context;
  Given fd;
  g_calls.by_nodeid = kCall == Call::kSync || kCall == Call::kAskSymlink;
  switch (kCall) {
    case Call::kSync:
    case Call::kSyncFd:
      ProveSync(context.get(), fd.value);
      break;
    case Call::kAskSymlink:
    case Call::kReadSymlinkFd:
      ProveSymlinks(context.get(), fd.value);
      break;
    case Call::kAskAttrs:
      ProveAskAttrs(context.get(), fd.value);
      break;
    case Call::kStatFd:
      ProveStatFd(context.get(), fd.value);
      break;
    case Call::kNoHandler:
      ProveNoHandlers(context.get());
      break;
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
