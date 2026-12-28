// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The part of a READLINK that waits (dcfs/dir_cache_fs.cc: the coroutine
// ReadTarget), for crux-llvm, over the stubs of the cache and of the backing
// filesystem (readlink_stubs.cc). harness_read_request.cc has the whole
// request, as it is served while none waits.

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
#include "ringwork/co.h"
#include "ringwork/io.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/readlink_ghost.h"

namespace dcfs {

// DirCacheFS's removed objects, which are private: an explicit instantiation
// may name them ([temp.spec.general]).
// NOLINTBEGIN(misc-use-internal-linkage): the friend is found by the tag, which
// must not be local to have it declared here and defined by the instantiation.
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};
struct RemovedTag {};
constexpr auto MemberOf(RemovedTag);
template struct Expose<RemovedTag, &DirCacheFS::removed_>;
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
// other requests do to the link meanwhile, also one that began before. And
// after the wait Context::request is this request's own again, by its `unique`
// and its count of backing calls ("state-of-another"). Not covered:
// - its other members, which OffThread keeps with these, as one value
// - which errno is told (harness_read_request.cc), and an EndReadSymlink that
//   fails otherwise than a statement does
// - that others do no more than Others says
// - a link that is removed during the wait: its row goes, EndReadSymlink fails
//   though dcfs has a descriptor of it, and StampAtime meets no row
// - a table of removed objects that changes during the wait: a reference into
//   it is kept, which holds while one request is served at a time
// - others during the system call itself, and not before or after it
// - a change of the source that no request made
// - a cancellation later than the first wait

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
  void Finish(Context &ctx) {
    co::Operation *const operation = waiting_;
    waiting_ = nullptr;
    calls_ = ctx.request.backing_calls;
    Others(ctx);
    int result = operation->Call();
    Others(ctx);
    operation->Finish(result);
  }

 private:
  co::Operation *absl_nullable waiting_ = nullptr;
  uint64_t calls_ = 0;
};

void Serve(Context &ctx, DirCacheFS &fs, bool removed) {
  OneWaits io;
  co::Request<absl::StatusOr<std::string>> request(io, fs.ReadTarget(kLink));
  request.Start();
  if (Either("cancelled")) request.Cancel();
  if (io.waits()) {
    io.Finish(ctx);
    Check(ctx.request.backing_calls == io.calls(), "state-of-another");
  }
  Check(!io.waits(), "waits-again");
  Check(ctx.request.unique == kUnique, "state-of-another");
  const std::optional<absl::StatusOr<std::string>> &result = request.result();
  Check(result.has_value(), "no-end");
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
  ctx.value.request.unique = kUnique;
  ctx.value.fills.seq = Any32("seq");
  g_link.touched = Any32("touched");
  Assume(g_link.touched <= ctx.value.fills.seq);
  Storage<DirCacheFS> fs;
  Storage<DirCacheFS::Options> options;
  new (&options.value) DirCacheFS::Options();
  options.value.max_held_fds = 1;
  new (&fs.value) DirCacheFS(ctx.value, options.value, absl::UnixEpoch());

  bool removed = Either("removed");
  if (removed) {
    // dcfs keeps a descriptor of a symlink that is removed.
    g_link.exists = true;
    g_link.is_link = true;
    Removed(fs.value).Keep(kLink, {.row = {}, .fd = Numbered(kLinkFd)});
  }
  Serve(ctx.value, fs.value, removed);
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
