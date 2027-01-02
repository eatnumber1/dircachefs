// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The dispatcher (dcfs/fuse_dispatch.cc: FuseDispatch::Serve, as it is, with
// fusewire's FuseRequest), for crux-llvm, over the stubs of DirCacheFS's
// methods (dispatch_stubs.cc). One run is of one PART of PARTS of the kinds of
// request.
//
// Proved, for each kind of request that the decoder makes, with any fields:
// - it reaches the method of its own opcode and no other, once, with the node
//   of its header and its own fields, each in its place;
// - it reaches none where an earlier make failed, where the owners could not be
//   followed or the row that an earlier request gave a removed object back
//   cannot be read (EIO), but for the requests that end an open, and where
//   ServeMountpoint answers itself; it then gets the errno of that, and else
//   the method's;
// - the kernel gets one reply to it, with its unique, and to a FORGET none;
// - an opcode that dcfs does not serve is answered ENOSYS and reaches no
//   method; INIT, DESTROY and INTERRUPT, which never come here, get an error;
// - DCFS_IOC_SYNC makes one sync point, for which the disks are looked at, and
//   is told what it said;
// - DCFS_IOC_STATS looks at the disks, then makes one report and is answered,
//   or gets the clock's errno, and makes no sync point;
// - what `dcfs stats` counts by is told that each request begins, and of all
//   but a FORGET once that it was answered, with its own fields and the errno
//   that was sent;
// - the invariant checks are told of its beginning and its end, once each and
//   with its own fields; so are the protocol events of its beginning, and the
//   interruption points of its unique and its caller's thread, but of a FORGET
//   these two are told nothing. The two ioctls and what reaches no method are
//   no request to any of the three. The events are also told once of the errno
//   that was sent;
// - around the method, of all but a FORGET: what earlier ones reinstated is
//   settled before it, but where it ends an open; what it reinstated is settled
//   and what it left unmarked reconciled, once each and before a failure's
//   reply; and the sides are looked at once exactly where the request is for no
//   mountpoint and first records are marked;
// - but a GETATTR for which nothing else is due, and whose answer the cache has,
//   takes none of these steps, and no interruption points: all else holds.
//
// Not covered: which body the decoder makes of an opcode (the proofs of
// fuse_wire.cc); that a reply's bytes are the kernel's (harness_reply.cc); the
// bytes of a Stats, the times that what it counts by is told, and whether a
// request is counted as one that reached the backing; the lines of the log, and
// with --v those of a request; the note of an idle filesystem, for which a
// request must reach the backing; a method that returns OK and has not replied;
// the status that the protocol events are told at a request's end; the order of
// the steps around a method, but for those two before a failure's reply. The
// body that a method is given whole is known by its address, and a name by its
// address and its size.

// include-cleaner attributes struct iovec to bits/types/struct_iovec.h.
#include <bits/types/struct_iovec.h>
#include <linux/fs.h>
#include <linux/fuse.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_dispatch.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interrupts.h"
#include "dcfs/lifetime.h"
#include "dcfs/mount_fds.h"
#include "dcfs/open_files.h"
#include "dcfs/protocol_events.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/data_world.h"
#include "tools/parser_proof/dispatch_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
// Beside the friend that finds it, which is in no unnamed namespace.
// NOLINTNEXTLINE(misc-use-internal-linkage)
struct IdMapTag {};
constexpr auto MemberOf(IdMapTag);
template struct Expose<IdMapTag, &MountFds::source_id_map_>;

namespace {

bool SameView(std::string_view one, std::string_view other) {
  return one.size() == other.size() &&
         (one.empty() || one.data() == other.data());
}

void CheckTold(const ProtocolRequest &told, const ProtocolRequest &expected) {
  Check(told.op == expected.op, "told-another-op");
  Check(told.ino == expected.ino, "told-another-node");
  Check(SameView(told.name, expected.name), "told-another-name");
  Check(told.newparent == expected.newparent, "told-another-parent");
  Check(SameView(told.newname, expected.newname), "told-another-new-name");
  Check(told.flags == expected.flags, "told-other-flags");
  Check(told.offset == expected.offset, "told-another-offset");
  Check(told.ioctl_arg == expected.ioctl_arg, "told-another-argument");
  Check(told.unique == expected.unique, "told-another-unique");
}

// What the kernel is told.
class Kernel final : public ReplySink {
 public:
  absl::Status Write(std::span<const struct iovec> parts) override {
    ++replies;
    header = Load<struct fuse_out_header>(
        SpanOf(static_cast<const char *>(parts[0].iov_base), sizeof(header)));
    settled = g_dispatch.settled;
    reconciled = g_dispatch.reconciled;
    if (Either("read")) return absl::OkStatus();
    return AnyErrno();
  }
  int replies = 0;
  struct fuse_out_header header = {};
  // How often SettleReinstated and ReconcileUnmarked had run at the last reply.
  int settled = 0;
  int reconciled = 0;
};

// What the protocol events and the interruption points are told.
class Events final : public ProtocolEvents {
 public:
  void CheckRequestBegin(Context &, const Bookkeeping &,
                         const ProtocolRequest &request) override {
    ++begun;
    told = request;
  }
  void CheckRequestEnd(Context &, const Bookkeeping &,
                       const ProtocolRequest &request) override {
    ++ended;
    CheckTold(request, told);
    Check(ended == begun, "ended-before-it-began");
  }
  void RequestBegin(Context &, const ProtocolRequest &request) override {
    ++frames;
    CheckTold(request, told);
  }
  void Replied(Context &, int errnum) override {
    ++replied;
    sent = errnum;
  }
  void RequestEnd(Context &, const absl::Status &) override { ++frames_ended; }
  void CheckForgetting(Context &, const Bookkeeping &, uint64_t ino,
                       uint64_t nlookup) override {
    if (forgotten < forgets.size()) {
      forgets[forgotten] = {.nodeid = ino, .nlookup = nlookup};
    }
    ++forgotten;
  }
  int begun = 0;
  int ended = 0;
  int frames = 0;
  int frames_ended = 0;
  int replied = 0;
  int sent = 0;
  ProtocolRequest told;
  static constexpr size_t kForgets = 2;
  std::array<ForgetOne, kForgets> forgets = {};
  size_t forgotten = 0;
};

class Points final : public Interrupts {
 public:
  void Begin(uint64_t its_unique, uint32_t its_caller) override {
    ++begun;
    unique = its_unique;
    caller = its_caller;
  }
  void End() override { ++ended; }
  int begun = 0;
  int ended = 0;
  uint64_t unique = 0;
  uint32_t caller = 0;
};

// The texts of a request, each at its own place and of its own size.
constexpr std::string_view kName = "name";
constexpr std::string_view kOther = "another";

// What a request should come to.
struct Expected {
  Call call;
  ProtocolRequest told;
};

uint32_t Any() { return Any32("field"); }
uint64_t AnyLong() { return Any64("field"); }

// Each fills in the body's fields and says what is expected of it beyond the
// node of the header and the opcode. A method that is given the body whole is
// given that one, whatever is in it.
template <typename Body>
void Fill(Body &body, Expected &expected) {
  expected.call.request = &body;
}
template <typename Body>
void FillName(Body &body, Expected &expected) {
  body.name = kName;
  expected.call.texts = {kName};
}
template <typename Body>
void FillToldName(Body &body, Expected &expected) {
  FillName(body, expected);
  expected.told.name = kName;
}
void Fill(LookupRequest &body, Expected &expected) {
  FillToldName(body, expected);
}
void Fill(UnlinkRequest &body, Expected &expected) {
  FillToldName(body, expected);
}
void Fill(RmdirRequest &body, Expected &expected) {
  FillToldName(body, expected);
}
void Fill(RemovexattrRequest &body, Expected &expected) {
  FillName(body, expected);
}
void Fill(GetattrRequest &, Expected &) {}
void Fill(ReadlinkRequest &, Expected &) {}
void Fill(StatfsRequest &, Expected &) {}
void Fill(SetattrRequest &body, Expected &expected) {
  body.changes.mode = Either("mode");
  body.changes.size = Either("size");
  expected.call.request = &body;
  expected.told.flags = NamedValidBits(body.changes);
}
void Fill(CreateRequest &body, Expected &expected) {
  body.name = kName;
  expected.call.request = &body;
  expected.told.name = kName;
}
void Fill(CopyFileRangeRequest &body, Expected &expected) {
  body.nodeid_out = AnyLong();
  expected.call.request = &body;
  expected.told.ino = static_cast<Ino>(body.nodeid_out);
}
void Fill(SymlinkRequest &body, Expected &expected) {
  FillToldName(body, expected);
  body.target = kOther;
  expected.call.texts = {kName, kOther};
}
void Fill(MknodRequest &body, Expected &expected) {
  FillToldName(body, expected);
  body.mode = Any();
  body.rdev = Any();
  body.umask = Any();
  expected.call.numbers = {body.mode, body.rdev};
}
void Fill(MkdirRequest &body, Expected &expected) {
  FillToldName(body, expected);
  body.mode = Any();
  body.umask = Any();
  expected.call.numbers = {body.mode};
}
void Fill(RenameRequest &body, Expected &expected) {
  body = {
      .newdir = AnyLong(), .flags = Any(), .oldname = kName, .newname = kOther};
  expected.call.numbers = {body.newdir, body.flags};
  expected.call.texts = {kName, kOther};
  expected.told.name = kName;
  expected.told.newname = kOther;
  expected.told.newparent = static_cast<Ino>(body.newdir);
  expected.told.flags = body.flags;
}
void Fill(LinkRequest &body, Expected &expected) {
  body = {.oldnodeid = AnyLong(), .newname = kName};
  // The header's node is the new parent.
  expected.call.numbers = {static_cast<uint64_t>(expected.call.node)};
  expected.call.node = static_cast<int64_t>(body.oldnodeid);
  expected.call.texts = {kName};
  expected.told.newparent = expected.told.ino;
  expected.told.ino = static_cast<Ino>(body.oldnodeid);
  expected.told.newname = kName;
}
template <typename Body>
void FillListing(Body &body, Expected &expected) {
  body = {.fh = AnyLong(), .offset = AnyLong(), .size = Any()};
  expected.call.numbers = {body.fh, body.size, body.offset};
  expected.told.offset = static_cast<int64_t>(body.offset);
}
void Fill(ReaddirRequest &body, Expected &expected) {
  FillListing(body, expected);
}
void Fill(ReaddirplusRequest &body, Expected &expected) {
  FillListing(body, expected);
}
void Fill(SetxattrRequest &body, Expected &expected) {
  FillName(body, expected);
  body.value = kOther;
  body.flags = Any();
  expected.call.numbers = {body.flags};
  expected.call.texts = {kName, kOther};
}
void Fill(GetxattrRequest &body, Expected &expected) {
  FillName(body, expected);
  body.size = Any();
  expected.call.numbers = {body.size};
}
void Fill(ListxattrRequest &body, Expected &expected) {
  body.size = Any();
  expected.call.numbers = {body.size};
}
void Fill(AccessRequest &body, Expected &expected) {
  body.mask = Any();
  expected.call.numbers = {body.mask};
}
void Fill(FuseIoctlRequest &body, Expected &expected) {
  static std::array<char, sizeof(int)> argument;
  int flags = static_cast<int>(Any());
  argument = std::bit_cast<std::array<char, sizeof(int)>>(flags);
  body = {.fh = AnyLong(),
          .flags = Any(),
          .cmd = Any(),
          .arg = AnyLong(),
          .in = argument,
          .out_size = Any()};
  Assume(body.cmd != kDcfsIocSync && body.cmd != kDcfsIocStats);
  if (Either("no-input")) body.in = {};
  // An input too short for an int, which the kernel never sends.
  if (Either("short-input")) body.in = body.in.first(body.in.size() / 2);
  expected.call.numbers = {body.cmd, body.arg, body.flags, body.out_size};
  expected.call.texts = {std::string_view(body.in.data(), body.in.size())};
  expected.told.flags = body.cmd;
  if (body.cmd == FS_IOC_SETFLAGS && body.in.size() == sizeof(flags)) {
    expected.told.ioctl_arg = flags;
  }
}
void Fill(ForgetRequest &body, Expected &expected) {
  body.nlookup = AnyLong();
  expected.call.numbers = {body.nlookup};
}
void Fill(BatchForgetRequest &body, Expected &expected) {
  body.forgets.reserve(Events::kForgets);
  while (body.forgets.size() < Events::kForgets && Either("one-more")) {
    body.forgets.push_back({.nodeid = AnyLong(), .nlookup = AnyLong()});
  }
  expected.call.node = 0;
  expected.call.request = body.forgets.data();
  expected.call.numbers = {body.forgets.size()};
  expected.told.ino =
      body.forgets.empty() ? 0 : static_cast<Ino>(body.forgets[0].nodeid);
}

// The opcode's own method, by the event that names it.
template <typename Body, Op kItsOp>
struct Kind {
  using Request = Body;
  static constexpr Op kOp = kItsOp;
};
using Kinds = std::tuple<
    Kind<LookupRequest, Op::kLookup>, Kind<ForgetRequest, Op::kForget>,
    Kind<BatchForgetRequest, Op::kBatchForget>,
    Kind<GetattrRequest, Op::kGetattr>, Kind<SetattrRequest, Op::kSetattr>,
    Kind<ReadlinkRequest, Op::kReadlink>, Kind<SymlinkRequest, Op::kSymlink>,
    Kind<MknodRequest, Op::kMknod>, Kind<MkdirRequest, Op::kMkdir>,
    Kind<UnlinkRequest, Op::kUnlink>, Kind<RmdirRequest, Op::kRmdir>,
    Kind<RenameRequest, Op::kRename>, Kind<LinkRequest, Op::kLink>,
    Kind<OpenRequest, Op::kOpen>, Kind<OpendirRequest, Op::kOpendir>,
    Kind<ReadRequest, Op::kRead>, Kind<ReaddirRequest, Op::kReaddir>,
    Kind<ReaddirplusRequest, Op::kReaddirplus>, Kind<WriteRequest, Op::kWrite>,
    Kind<StatfsRequest, Op::kStatfs>, Kind<ReleaseRequest, Op::kRelease>,
    Kind<ReleasedirRequest, Op::kReleasedir>, Kind<FsyncRequest, Op::kFsync>,
    Kind<FsyncdirRequest, Op::kFsyncdir>, Kind<SetxattrRequest, Op::kSetxattr>,
    Kind<GetxattrRequest, Op::kGetxattr>,
    Kind<ListxattrRequest, Op::kListxattr>,
    Kind<RemovexattrRequest, Op::kRemovexattr>, Kind<FlushRequest, Op::kFlush>,
    Kind<AccessRequest, Op::kAccess>, Kind<CreateRequest, Op::kCreate>,
    Kind<TmpfileRequest, Op::kTmpfile>, Kind<FuseIoctlRequest, Op::kIoctl>,
    Kind<FallocateRequest, Op::kFallocate>, Kind<LseekRequest, Op::kLseek>,
    Kind<CopyFileRangeRequest, Op::kCopyFileRange>,
    // Those that reach no method. An ioctl of kOther is one of dcfs.
    Kind<FuseIoctlRequest, Op::kOther>, Kind<UnsupportedRequest, Op::kOther>,
    Kind<InitRequest, Op::kOther>, Kind<DestroyRequest, Op::kOther>,
    Kind<InterruptRequest, Op::kOther>,
    // Decoded, and answered as what dcfs does not know.
    Kind<StatxRequest, Op::kOther>, Kind<SyncfsRequest, Op::kOther>,
    Kind<GetlkRequest, Op::kOther>, Kind<SetlkRequest, Op::kOther>,
    Kind<PollRequest, Op::kOther>>;
// Every body that the decoder makes, and the ioctl twice.
static_assert(std::tuple_size_v<Kinds> == std::variant_size_v<RequestBody> + 1);

void CheckCall(const Call &expected) {
  const Call &call = g_dispatch.call;
  Check(call.op == expected.op, "another-method");
  Check(call.node == expected.node, "another-node");
  Check(call.request == expected.request, "another-request");
  for (size_t i = 0; i < call.numbers.size(); ++i) {
    Check(call.numbers[i] == expected.numbers[i], "another-number");
  }
  for (size_t i = 0; i < call.texts.size(); ++i) {
    Check(SameView(call.texts[i], expected.texts[i]), "another-text");
  }
}

int AnyError() { return StatusToErrno(AnyErrno()); }

class Dispatched {
 public:
  Dispatched() {
    new (&(mounts_.value.*MemberOf(IdMapTag()))) SourceIdMap();
    if (Either("no-clock")) g_dispatch.clock_failed = AnyError();
    if (Either("made-before")) g_dispatch.failed_make = AnyError();
    g_dispatch.reinstated = Either("reinstated");
    g_dispatch.unsettled = g_dispatch.reinstated && Either("unsettled");
    g_dispatch.mountpoint = Either("mountpoint");
    if (Either("idmapped")) {
      if (Either("not-followed")) g_dispatch.not_followed = AnyError();
      (mounts_.value.*MemberOf(IdMapTag())).push_back('m');
    }
    bool owes = g_dispatch.failed_make != 0 || g_dispatch.reinstated ||
                g_dispatch.mountpoint || g_dispatch.not_followed != 0;
    g_dispatch.owes_nothing = !owes && Either("owes-nothing");
    new (&ctx_.value) Context{
        .db = db_.value, .mounts = mounts_.value, .rng = numbers_.value};
    Context &ctx = ctx_.value;
    ctx.events = &events;
    ctx.interrupts = &points;
    ctx.mountpoints.taken_out = Either("taken-out");
    new (&options_.value) DirCacheFS::Options();
    options_.value.max_held_fds = 1;
    new (&fs_.value) DirCacheFS(ctx, options_.value, absl::UnixEpoch());
    request.header.opcode = Any32("opcode");
    request.header.unique = Any64("unique");
    request.header.pid = Any32("pid");
    request.header.nodeid = Any64("node");
  }

  void Serve() { FuseDispatch(fs_.value).Serve(request, kernel); }

  DirCacheFS &fs() { return fs_.value; }
  // No name of mountpoints= is given, so only `taken_out` marks first records.
  bool LooksAtSides() const {
    return !g_dispatch.mountpoint && ctx_.value.mountpoints.taken_out;
  }

  Kernel kernel;
  Events events;
  Points points;
  DecodedRequest request;

 private:
  Storage<sqlite3::Connection> db_;
  Storage<MountFds> mounts_;
  Storage<absl::BitGen> numbers_;
  Storage<Context> ctx_;
  Storage<DirCacheFS::Options> options_;
  Storage<DirCacheFS> fs_;
};

void CheckReply(const Dispatched &run, int error) {
  Check(run.kernel.replies == 1, "not-one-reply");
  Check(run.kernel.header.unique == run.request.header.unique,
        "a-reply-to-another");
  Check(run.kernel.header.error == -error, "another-errno");
#ifdef VACUITY_ACCEPT
  if (error == 0) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (error != 0) Check(false, "vacuity-refuse");
#endif
}

void CheckNoRequest(const Dispatched &run) {
  Check(g_dispatch.calls == 0, "reached-a-method");
  Check(run.events.begun == 0 && run.points.begun == 0, "told-as-a-request");
}

// The errno that the kernel gets for `error`: it takes 1 to 511 only, and
// would never ask again after an ENOSYS (ReplyError::IfError).
int ToldAs(int error) {
  constexpr int kLastErrno = 511;
  if (error == ENOSYS) return EOPNOTSUPP;
  return error < 0 || error > kLastErrno ? ERANGE : error;
}

void CheckStats(const Dispatched &run) {
  Check(g_dispatch.syncs == 0, "a-sync-for-stats");
  CheckReply(run, ToldAs(g_dispatch.clock_failed));
  if (g_dispatch.clock_failed != 0) return;
  Check(g_dispatch.reports == 1, "not-one-report");
}

template <typename Body>
void ProveNoMethod() {
  Dispatched run;
  Body &body = run.request.body.emplace<Body>();
  if constexpr (std::is_same_v<Body, FuseIoctlRequest>) {
    body.cmd = Either("stats") ? kDcfsIocStats : kDcfsIocSync;
  }
  run.Serve();
  CheckNoRequest(run);
  if constexpr (std::is_same_v<Body, FuseIoctlRequest>) {
    Check(g_dispatch.spinups_answered == 0, "told-as-a-request");
    if (body.cmd == kDcfsIocStats) {
      CheckStats(run);
    } else {
      Check(g_dispatch.syncs == 1, "not-one-sync");
      Check(g_dispatch.spinups_begun == 1, "disks-not-looked-at");
      CheckReply(run, ToldAs(g_dispatch.answer));
    }
  } else if constexpr (std::is_same_v<Body, UnsupportedRequest> ||
                       std::is_same_v<Body, StatxRequest> ||
                       std::is_same_v<Body, SyncfsRequest> ||
                       std::is_same_v<Body, GetlkRequest> ||
                       std::is_same_v<Body, SetlkRequest> ||
                       std::is_same_v<Body, PollRequest>) {
    CheckReply(run, ENOSYS);
  } else {
    Check(run.kernel.header.error < 0, "no-error");
    CheckReply(run, -run.kernel.header.error);
  }
}

// The one that answers a request which goes through the steps before a method:
// the errno, whether the method is reached, and how often what was reinstated
// is settled: before the method, and at the end.
struct Outcome {
  int error = 0;
  bool reached = false;
  int settled = 1;
};
Outcome OutcomeOf(Op op) {
  if (g_dispatch.failed_make != 0) {
    return {.error = g_dispatch.failed_make, .reached = false};
  }
  bool ends = op == Op::kFlush || op == Op::kRelease || op == Op::kReleasedir;
  if (g_dispatch.not_followed != 0 && !ends) {
    return {.error = g_dispatch.not_followed, .reached = false};
  }
  int before = g_dispatch.reinstated && !ends ? 1 : 0;
  if (g_dispatch.unsettled && !ends) {
    return {.error = EIO, .reached = false, .settled = before + 1};
  }
  Check(g_dispatch.served_there == (g_dispatch.mountpoint ? 1 : 0),
        "past-the-mountpoint");
  return {.error = g_dispatch.answer,
          .reached = !g_dispatch.answered_there,
          .settled = before + 1};
}

// A FORGET, or many: told one by one, and never answered.
void CheckForgets(const Dispatched &run, const Call &expected,
                  std::span<const ForgetOne> forgets) {
  Check(g_dispatch.calls == 1, "not-one-method");
  CheckCall(expected);
  Check(run.kernel.replies == 0, "a-reply-to-a-forget");
  Check(g_dispatch.spinups_answered == 0, "an-answer-to-a-forget");
  Check(run.events.frames == 0 && run.points.begun == 0, "a-frame-of-a-forget");
  Check(run.events.forgotten == forgets.size(), "told-other-forgets");
  for (size_t i = 0; i < forgets.size(); ++i) {
    Check(run.events.forgets[i].nodeid == forgets[i].nodeid &&
              run.events.forgets[i].nlookup == forgets[i].nlookup,
          "told-other-forgets");
  }
}

// What observers are told of any other request.
void CheckAnswerTold(const Dispatched &run) {
  Check(run.events.frames == 1 && run.events.frames_ended == 1,
        "not-one-frame");
  Check(run.events.replied == 1 && run.events.sent == -run.kernel.header.error,
        "told-another-errno");
  Check(g_dispatch.spinups_answered == 1, "not-one-answer-counted");
  CheckTold(g_dispatch.spinups_request, run.events.told);
  Check(g_dispatch.spinups_errnum == run.events.sent, "counted-another-errno");
}

// One that the cache alone answered.
void CheckFromCache(const Dispatched &run, const Call &expected) {
  Check(g_dispatch.calls == 1, "not-one-method");
  CheckCall(expected);
  CheckReply(run, ToldAs(g_dispatch.answer));
  CheckAnswerTold(run);
  Check(run.points.begun == 0 && g_dispatch.looks == 0 &&
            g_dispatch.settled == 0 && g_dispatch.reconciled == 0,
        "more-than-an-answer");
}

// One that went through the steps around a method.
void CheckAnswered(const Dispatched &run, Op op, const Call &expected) {
  Outcome outcome = OutcomeOf(op);
  Check(g_dispatch.calls == (outcome.reached ? 1 : 0), "not-one-method");
  if (outcome.reached) CheckCall(expected);
  Check(!outcome.reached || g_dispatch.settled_before == outcome.settled - 1,
        "earlier-ones-not-settled");
  CheckReply(run, ToldAs(outcome.error));
  CheckAnswerTold(run);
  Check(run.points.begun == 1 && run.points.ended == 1, "not-one-frame");
  Check(run.points.unique == run.request.header.unique,
        "interrupts-of-another");
  Check(run.points.caller == run.request.header.pid, "caller-of-another");
  Check(g_dispatch.settled == outcome.settled, "not-settled-once");
  Check(g_dispatch.reconciled == 1, "not-reconciled-once");
  Check(run.kernel.header.error == 0 ||
            (run.kernel.settled == g_dispatch.settled &&
             run.kernel.reconciled == g_dispatch.reconciled),
        "a-failure-before-it-settled");
  Check(g_dispatch.looks == (run.LooksAtSides() ? 1 : 0), "not-one-look");
}

template <typename Body, Op kOp>
void ProveMethod() {
  Dispatched run;
  Body &body = run.request.body.emplace<Body>();
  auto node = static_cast<int64_t>(run.request.header.nodeid);
  Expected expected{.call = {.op = kOp, .node = node},
                    .told = {.op = kOp, .ino = static_cast<Ino>(node)}};
  Fill(body, expected);
  if constexpr (kOp == Op::kLink) {
    g_dispatch.unnamed = Either("unnamed");
    if (g_dispatch.unnamed) expected.told.op = Op::kLinkTmpfile;
    if (Either("removed")) {
      ChangeClock answers;
      (run.fs().*MemberOf(RemovedObjectsTag()))
          .Keep(AnswerMark(answers, expected.call.node), expected.call.node,
                {.row = {}, .fd = HeldFd(FileDescriptor())});
      expected.told.op = Op::kLinkTmpfile;
    }
  }
  expected.told.unique = run.request.header.unique;

  run.Serve();

  CheckTold(run.events.told, expected.told);
  Check(run.events.begun == 1 && run.events.ended == 1, "not-one-frame");
  Check(g_dispatch.spinups_begun == 1, "disks-not-looked-at");
  if constexpr (kOp == Op::kForget) {
    std::array<ForgetOne, 1> forget = {
        {{.nodeid = run.request.header.nodeid, .nlookup = body.nlookup}}};
    CheckForgets(run, expected.call, forget);
  } else if constexpr (kOp == Op::kBatchForget) {
    CheckForgets(run, expected.call, body.forgets);
  } else if (g_dispatch.from_cache) {
    CheckFromCache(run, expected.call);
  } else {
    CheckAnswered(run, kOp, expected.call);
  }
}

template <typename Kind>
bool ProveKind(size_t index) {
  if (index % PARTS != PART || !Either("this-kind")) return false;
  if constexpr (Kind::kOp == Op::kOther) {
    ProveNoMethod<typename Kind::Request>();
  } else {
    ProveMethod<typename Kind::Request, Kind::kOp>();
  }
  return true;
}

template <size_t... kIndex>
void ProveAll(std::index_sequence<kIndex...>) {
  static_cast<void>(
      (ProveKind<std::tuple_element_t<kIndex, Kinds>>(kIndex) || ...));
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ProveAll(std::make_index_sequence<std::tuple_size_v<dcfs::Kinds>>());
  return 0;
}
