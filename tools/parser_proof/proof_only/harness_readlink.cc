// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The part of a READLINK that waits (dcfs/dir_cache_fs.cc: the coroutine
// ReadTarget), for crux-llvm, over the stubs of the cache and of the backing
// filesystem (readlink_stubs.cc). harness_read_request.cc has the whole
// request, as it is served while none waits. With ATTRIBUTES, the same of a
// read of attributes (the coroutine ReadAttr), over attrs_wait_stubs.cc too,
// and with FILESYSTEM of a STATFS (StatFilesystem), over
// statfs_wait_stubs.cc too.

#ifdef FILESYSTEM
#include <sys/statvfs.h>
#endif

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>

#include "absl/base/nullability.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/protocol_events.h"
#include "dcfs/removed_files.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "ringwork/co.h"
#include "ringwork/io.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/readlink_ghost.h"
#ifdef FILESYSTEM
#include "bedrock/status.h"
#endif

namespace dcfs {

// Private members of DirCacheFS: an explicit instantiation may name them
// ([temp.spec.general]).
// NOLINTBEGIN(misc-use-internal-linkage): the friend is found by the tag, which
// must not be local to have it declared here and defined by the instantiation.
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};
struct RemovedTag {};
constexpr auto MemberOf(RemovedTag);
template struct Expose<RemovedTag, &DirCacheFS::removed_>;
#ifdef ATTRIBUTES
struct ReadAttrTag {};
constexpr auto MemberOf(ReadAttrTag);
template struct Expose<ReadAttrTag, &DirCacheFS::ReadAttr>;
#endif
// NOLINTEND(misc-use-internal-linkage)

namespace {

// A descriptor's number is its one member.
FileDescriptor Numbered(int number) {
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = number;
  return fd;
}

RemovedFiles &Removed(DirCacheFS &fs) { return fs.*MemberOf(RemovedTag()); }

template <typename T>
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  T value;
};

// ReadTarget, whatever fails, whether it is cancelled as it waits, and whatever
// other requests do to the link meanwhile, also one that began before. And each
// part of the read is given this request ("state-of-another"), whose backing
// calls are noted before the wait ("noted-after-the-wait"). What the system
// calls answered goes to the third part of the read, also where they failed, as
// that part takes the row of an object that is gone. With ATTRIBUTES, also:
// what is answered is what was read, by the descriptor that dcfs holds of the
// object if it does; and nothing is recorded where the kernel may change it
// unseen. With FILESYSTEM: the system call is made in the wait and nowhere
// else, and what it said is answered, though the size changes meanwhile, or its
// errno, or that of the look for the mount. Not covered:
// - its other members, which are kept with these, as one value
// - without FILESYSTEM: which errno is told (harness_read_request.cc), and an
//   EndReadSymlink that fails otherwise than a statement does
// - that others do no more than Others says
// - a link that is removed during the wait: its row goes, EndReadSymlink fails
//   though dcfs has a descriptor of it, and StampAtime meets no row
// - a table of removed objects that changes during the wait: a reference into
//   it is kept, which holds while one request is served at a time
// - with ATTRIBUTES: an object that is opened, or whose held descriptor is
//   closed, during the wait; times, and the other attributes than the size
// - others during the system call itself, and not before or after it
// - a change of the source that no request made
// - a cancellation later than the first wait, or in the wait for a link's
//   attributes that are not known (readlink_attrs_stub.cc)

// Leaves the one operation of a request waiting.
class OneWaits final : public co::Io {
 public:
  std::optional<int> Submit(co::Operation &operation) override {
    Check(waiting_ == nullptr, "two-at-a-time");
    waiting_ = &operation;
    return std::nullopt;
  }
  void Cancel(co::Operation & /*operation*/) override {}
  co::Inbox &inbox() override { __builtin_trap(); }

  bool waits() const { return waiting_ != nullptr; }
  // The request's backing calls, when it began to wait. It makes none after.
  uint64_t calls() const { return calls_; }
  // The operation is carried out while others run.
  void Finish(Context &ctx, const Request &state) {
    co::Operation *const operation = waiting_;
    waiting_ = nullptr;
    calls_ = state.backing_calls;
    Others(ctx);
    g_link.in_wait = true;
    int result = operation->Call();
    g_link.in_wait = false;
    Others(ctx);
    operation->Finish(result);
  }

 private:
  co::Operation *absl_nullable waiting_ = nullptr;
  uint64_t calls_ = 0;
};

// Serves `request`, which waits once at most and whose own state is `state`.
template <typename Answer>
void Finish(Context &ctx, const Request &state, OneWaits &io,
            co::Request<Answer> &request) {
  request.Start();
  if (Either("cancelled")) request.Cancel();
  if (io.waits()) {
    io.Finish(ctx, state);
    Check(state.backing_calls == io.calls(), "noted-after-the-wait");
  }
  Check(!io.waits(), "waits-again");
  Check(request.result().has_value(), "no-end");
  Check(!g_link.half_read, "half-read");
}

#ifdef ATTRIBUTES
void Serve(Context &ctx, DirCacheFS &fs, bool) {
  Request state{.unique = kUnique};
  OneWaits io;
  co::Request<absl::StatusOr<ReplyAttr>> request(
      io, (fs.*MemberOf(ReadAttrTag()))(state, kLink, {}));
  Finish(ctx, state, io, request);
  const std::optional<absl::StatusOr<ReplyAttr>> &result = request.result();
  if (!result.has_value()) return;
  const absl::StatusOr<ReplyAttr> &answer = *result;

  CheckTheRowIsTrue();
  if (answer.ok()) {
    Check(g_link.told && answer->attr.st.st_size == g_link.answer, "answer");
  } else {
    Check(g_link.failed || !g_link.exists, "refused");
  }
  Check(g_link.reads <= 1, "reads");
  // What could be recorded was.
  Check(!answer.ok() || g_link.held || g_link.unseen || g_link.recorded ||
            g_link.overlapped || g_link.not_recorded,
        "not-recorded");
#ifdef VACUITY_ACCEPT
  if (answer.ok() && g_link.overlapped) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok()) Check(false, "vacuity-refuse");
#endif
}
#elif defined(FILESYSTEM)
void Serve(Context &ctx, DirCacheFS &, bool) {
  AssertMayWaitForDisk();
  Request state{.unique = kUnique};
  OneWaits io;
  co::Request<absl::StatusOr<struct statvfs>> request(
      io, StatFilesystem(ctx, state));
  Finish(ctx, state, io, request);
  const std::optional<absl::StatusOr<struct statvfs>> &result =
      request.result();
  if (!result.has_value()) return;
  const absl::StatusOr<struct statvfs> &answer = *result;

  if (answer.ok()) {
    Check(g_link.told &&
              answer->f_blocks == static_cast<unsigned char>(g_link.answer),
          "answer");
  } else {
    Check(g_link.failed, "refused");
    Check(StatusToErrno(answer.status()) == g_link.error, "another-errno");
  }
  Check(g_link.reads <= 1, "reads");
#ifdef VACUITY_ACCEPT
  if (answer.ok() && g_link.overlapped) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok()) Check(false, "vacuity-refuse");
#endif
}
#else
void Serve(Context &ctx, DirCacheFS &fs, bool removed) {
  AssertMayWaitForDisk();
  Request state{.unique = kUnique};
  OneWaits io;
  co::Request<absl::StatusOr<std::string>> request(io,
                                                   fs.ReadTarget(state, kLink));
  Finish(ctx, state, io, request);
  const std::optional<absl::StatusOr<std::string>> &result = request.result();
  if (!result.has_value()) return;
  const absl::StatusOr<std::string> &answer = *result;

  CheckTheRowIsTrue();
  if (answer.ok()) {
    Check(g_link.told && answer->size() == 1 && (*answer)[0] == g_link.answer,
          "answer");
  } else {
    Check(g_link.failed || !g_link.exists || !g_link.is_link, "refused");
  }
  Check(g_link.stamps == (answer.ok() && !removed ? 1 : 0), "stamps");
  Check(g_link.reads <= 1, "reads");
  // What could be recorded was.
  Check(removed || !answer.ok() || g_link.recorded || g_link.overlapped ||
            g_link.not_recorded,
        "not-recorded");
#ifdef VACUITY_ACCEPT
  if (answer.ok() && g_link.overlapped) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok()) Check(false, "vacuity-refuse");
#endif
}
#endif

void Prove() {
  g_link.recorded = Either("recorded");
  // Bits, and no ||, which would double the paths.
  // NOLINTBEGIN(readability-implicit-bool-conversion): bools as bits
  g_link.exists = g_link.recorded | Either("exists");
  g_link.is_link = g_link.recorded | Either("is-a-link");
  g_link.changing = !g_link.recorded & Either("changing");
  // NOLINTEND(readability-implicit-bool-conversion)
  g_link.overlapped = g_link.changing;
  g_link.target = AnyLetter("target");
  g_link.row = g_link.target;
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  ProtocolEvents events;
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.events = &events;
  ctx.value.now = [] { return absl::UnixEpoch(); };
  ctx.value.fills.seq = Any32("seq");
  g_link.touched = Any32("touched");
  Assume(g_link.touched <= ctx.value.fills.seq);
  Storage<DirCacheFS> fs;
  Storage<DirCacheFS::Options> options;
  new (&options.value) DirCacheFS::Options();
  options.value.max_held_fds = 1;
  new (&fs.value) DirCacheFS(ctx.value, options.value, absl::UnixEpoch());

#ifdef ATTRIBUTES
  // (Of a removed object they are not asked so.)
  constexpr bool removed = false;
  g_link.held = Either("held");
  g_link.unseen = Either("unseen");
#elif defined(FILESYSTEM)
  constexpr bool removed = false;
#else
  bool removed = Either("removed");
#endif
  if (removed) {
    // dcfs keeps a descriptor of a symlink that is removed.
    g_link.exists = true;
    g_link.is_link = true;
    Removed(fs.value).Keep(AnswerMark(ctx.value.answers, kLink), kLink,
                           {.row = {}, .fd = Numbered(kLinkFd)});
  }
  Serve(ctx.value, fs.value, removed);
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
