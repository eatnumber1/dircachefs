// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/trace_recorder.h"

#include <asm-generic/errno.h>
#include <fcntl.h>       // O_ACCMODE, O_APPEND
#include <linux/fs.h>    // FS_IOC_*, FS_*_FL
#include <linux/fuse.h>  // FATTR_*
#include <sys/types.h>   // mode_t, off_t

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sql_statements.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/life_lines.h"
#include "dcfs/testonly/trace_names.h"

namespace dcfs {
namespace {

// A name as the traces spell it: EscapeBytes (names are bytes), as a JSON
// string.
std::string Name(std::string_view name) { return JsonStr(EscapeBytes(name)); }

std::string_view Bool(bool b) { return JsonBool(b); }

// The identity of a backing object, as both a probe (statx) and a cached
// row (its backing_ino and birth time) spell it. The birth time is spelled
// from its known flag (P2's decision), not from the raw fields alone: an
// unreported one reads "u.u" whatever the fields hold, so it never reads
// as the known epoch (0.0) and a dummy the reply filled in is never
// recorded (C8, the btime note's case).
std::string Key(uint64_t ino, bool btime_known, int64_t btime_sec,
                int64_t btime_nsec) {
  if (!btime_known) return absl::StrCat("k:", ino, ".u.u");
  return absl::StrCat("k:", ino, ".", btime_sec, ".", btime_nsec);
}

constexpr int kAttrColumnCount =
    static_cast<int>(absl::c_count(std::string_view(kAttrColumns), ',') + 1);

// The attribute columns (kAttrColumns, which inodes and held_inodes share) of
// `row`, from column `first` on, as text to compare.
std::string AttrText(sqlite3::Statement &row, int first) {
  std::string text;
  for (int i = first; i < first + kAttrColumnCount; ++i) {
    if (!row.ColumnIsNull(i)) absl::StrAppend(&text, row.Column<int64_t>(i));
    absl::StrAppend(&text, ",");
  }
  return text;
}

// The held_inodes rows: each inode, and its copy (AttrText), nullopt if none.
std::vector<std::pair<Ino, std::optional<std::string>>> HeldCopies(
    Context &ctx) {
  std::vector<std::pair<Ino, std::optional<std::string>>> holds;
  absl::StatusOr<sqlite3::Statement *absl_nonnull> stmt = ctx.db.Prepared(
      absl::StrCat("SELECT inode, copied, ", std::string_view(kAttrColumns),
                   " FROM held_inodes"));
  CHECK_OK(stmt.status());
  absl::StatusOr<bool> row = (*stmt)->Step();
  for (; row.ok() && *row; row = (*stmt)->Step()) {
    std::optional<std::string> copy;
    if ((*stmt)->Column<int64_t>(1) == 1) copy = AttrText(**stmt, 2);
    holds.emplace_back((*stmt)->Column<int64_t>(0), std::move(copy));
  }
  CHECK_OK(row.status());
  CHECK_OK((*stmt)->Reset());
  return holds;
}

// The attributes (AttrText) of `id`, whose hold the last run left, if the
// start's late close read them: a held file's are unknown (HoldInode), so
// ones that are known with the hold gone are what it read. nullopt if the
// hold stays, or if its close read nothing and left them unknown (a written
// hold's, one after a reboot).
std::optional<std::string> AttrsOnceUnheld(Context &ctx, Ino id) {
  absl::StatusOr<sqlite3::Statement *absl_nonnull> stmt =
      ctx.db.Prepared(absl::StrCat(
          "SELECT ", std::string_view(kAttrColumns),
          " FROM inodes WHERE id = ? AND attrs_valid = 1 AND id NOT IN "
          "(SELECT inode FROM held_inodes)"));
  CHECK_OK(stmt.status());
  CHECK_OK((*stmt)->Bind(1, id));
  absl::StatusOr<bool> known = (*stmt)->Step();
  CHECK_OK(known.status());
  std::optional<std::string> attrs;
  if (*known) attrs = AttrText(**stmt, 0);
  CHECK_OK((*stmt)->Reset());
  return attrs;
}

std::string ProbeValue(const NameProbe &probe) {
  switch (probe.kind) {
    case NameProbe::Kind::kPresent:
      return JsonStr(
          Key(probe.ino, probe.btime_known, probe.btime_sec, probe.btime_nsec));
    case NameProbe::Kind::kAbsent:
      return JsonStr("absent");
    case NameProbe::Kind::kRefused:
      return JsonStr("refused");
    case NameProbe::Kind::kUnprobed:
      return JsonStr("unprobed");
  }
  return JsonStr("?");
}

int ErrnoOf(const absl::Status &status) {
  if (status.ok()) return 0;
  return GetErrnoFromStatus(status).value_or(-1);
}

// A create, or a link of an unnamed O_TMPFILE file, which to its new
// parent is a create without a probe (the model's "linkcreate").
bool IsCreate(const std::string &kind) {
  return kind == "create" || kind == "linkcreate";
}

bool IsMutation(const std::string &kind) {
  return IsCreate(kind) || kind == "unlink" || kind == "rename" ||
         kind == "attrchange";
}

// Distinct ids, in order of first appearance.
std::vector<Ino> Distinct(IdsFn ids) {
  std::vector<Ino> out;
  ids([&](Ino id) {
    for (Ino seen : out) {
      if (seen == id) return;
    }
    out.push_back(id);
  });
  return out;
}

}  // namespace

TraceRecorder::TraceRecorder(const FileDescriptor &fd, std::string trace,
                             bool files, bool lifetimes, bool identities,
                             bool directories,
                             std::optional<DaemonProcess> daemon)
    : fd_(fd),
      // A daemon process's name is fixed at its first RunStarting.
      trace_(daemon.has_value() ? "" : trace),
      base_trace_(std::move(trace)),
      daemon_(std::move(daemon)),
      files_enabled_(files),
      lifetimes_enabled_(lifetimes),
      identities_enabled_(identities),
      directories_enabled_(directories) {}

void TraceRecorder::Enter(const char *cause) {
  cause_ = cause;
  ++callbacks_;
}

void TraceRecorder::BeginAll(Context &ctx) {
  Enter("BeginAll");
  After(ctx);
}

// --- Helpers ---------------------------------------------------------------

TraceRecorder::Mapping TraceRecorder::Map(const Frame &r, Ino dir) {
  Mapping m;
  auto request = [&](std::string kind, std::string n = "",
                     std::string mm = "") {
    m.kind = Mapping::Kind::kRequest;
    m.req_kind = std::move(kind);
    m.n = std::move(n);
    m.m = std::move(mm);
  };
  auto unmodelled = [&](std::string why) {
    m.kind = Mapping::Kind::kUnmodelled;
    m.why = std::move(why);
  };
  switch (r.op) {
    case Op::kLookup:
      if (r.ino != dir || r.name == "..") break;
      if (r.name == ".") {
        request("getattr");
      } else {
        request("lookup", EscapeBytes(r.name));
      }
      break;
    case Op::kGetattr:
    case Op::kOpendir:
      if (r.ino == dir) request("getattr");
      break;
    case Op::kReaddir:
      if (r.ino == dir) request("readdir");
      break;
    case Op::kReaddirplus:
      // A continuation (offset >= 1) has no "." entry, so it never
      // refreshes the directory's attributes: to the model, a readdir.
      if (r.ino == dir) request(r.offset < 1 ? "readdirplus" : "readdir");
      break;
    case Op::kMknod:
    case Op::kMkdir:
    case Op::kSymlink:
    case Op::kCreate:
      if (r.ino == dir) request("create", EscapeBytes(r.name));
      break;
    case Op::kUnlink:
    case Op::kRmdir:
      if (r.ino == dir) request("unlink", EscapeBytes(r.name));
      break;
    case Op::kRename:
      if (r.ino != dir && r.newparent != dir) break;
      if (r.ino != r.newparent) {
        unmodelled("cross-directory-rename: a rename across directories");
      } else if (r.flags != 0 && r.flags != RENAME_NOREPLACE &&
                 r.flags != RENAME_EXCHANGE) {
        // RENAME_WHITEOUT: in the model (MC_rename_whiteout.cfg)
        // but not in Trace.tla's replay.
        unmodelled("rename-flags: a rename with a flag the model lacks");
      } else if (r.name == r.newname) {
        unmodelled("rename-flags: a rename of a name onto itself");
      } else {
        request("rename", EscapeBytes(r.name), EscapeBytes(r.newname));
        // The model's `fl` (RenameFlags); flags 0 is its "none", left out.
        if (r.flags == RENAME_NOREPLACE) m.fl = "noreplace";
        if (r.flags == RENAME_EXCHANGE) m.fl = "exchange";
      }
      break;
    case Op::kLink:
      if (r.newparent == dir) unmodelled("link: a link into the directory");
      break;
    case Op::kLinkTmpfile:
      if (r.newparent == dir) request("linkcreate", EscapeBytes(r.newname));
      break;
    case Op::kIoctl:
      // Only a set changes D (its flags and ctime): an attribute change; a
      // read (lsattr's FS_IOC_GETFLAGS) is nothing to D, and its getattr a
      // getattr.
      if (r.ino == dir &&
          (r.flags == FS_IOC_SETFLAGS || r.flags == FS_IOC_FSSETXATTR)) {
        request("attrchange");
      }
      break;
    case Op::kSetattr:
    case Op::kSetxattr:
    case Op::kRemovexattr:
      // A change of D's attributes (an xattr change changes its ctime).
      if (r.ino == dir) request("attrchange");
      break;
    case Op::kOther:
    case Op::kReadlink:
    case Op::kOpen:
    case Op::kRead:
    case Op::kWrite:
    case Op::kFlush:
    case Op::kRelease:
    case Op::kFsync:
    case Op::kReleasedir:
    case Op::kFsyncdir:
    case Op::kStatfs:
    case Op::kGetxattr:
    case Op::kListxattr:
    case Op::kAccess:
    case Op::kFallocate:
    case Op::kCopyFileRange:
    case Op::kLseek:
    case Op::kTmpfile:
    case Op::kForget:
    case Op::kBatchForget:
    case Op::kCount:
      break;
  }
  return m;
}

TraceRecorder::Frame *TraceRecorder::InnermostRequest() {
  for (auto &frame : std::views::reverse(frames_)) {
    if (frame.kind == Frame::Kind::kRequest) return &frame;
  }
  return nullptr;
}

TraceRecorder::Req *TraceRecorder::Find(Ino dir, Frame **owner) {
  for (auto &frame : std::views::reverse(frames_)) {
    auto found = frame.reqs.find(dir);
    if (found != frame.reqs.end()) {
      if (owner != nullptr) *owner = &frame;
      return &found->second;
    }
    if (frame.kind == Frame::Kind::kRequest) break;
  }
  return nullptr;
}

TraceRecorder::Frame *TraceRecorder::SyncPastSnapshot() {
  for (auto &frame : std::views::reverse(frames_)) {
    if (frame.kind == Frame::Kind::kSync) {
      return frame.snapshot_at >= 0 ? &frame : nullptr;
    }
  }
  return nullptr;
}

TraceRecorder::Req *TraceRecorder::RequestReq(Ino dir) {
  Frame *rf = InnermostRequest();
  if (rf == nullptr) return nullptr;
  auto it = rf->reqs.find(dir);
  return it == rf->reqs.end() ? nullptr : &it->second;
}

TraceRecorder::Req &TraceRecorder::Open(Frame &frame, Ino dir, std::string kind,
                                        std::string n, std::string m,
                                        std::string fl) {
  absl::btree_set<int> &slots = dirs_.at(dir).slots;
  int slot = 1;
  while (slots.contains(slot)) ++slot;
  slots.insert(slot);
  Req &req = frame.reqs[dir];
  req = Req{.slot = slot,
            .kind = std::move(kind),
            .n = std::move(n),
            .m = std::move(m),
            .fl = std::move(fl)};
  return req;
}

void TraceRecorder::Defer(Ino dir, Req &req, std::string why) {
  // The trace ends here, as a cut if the request fails, or "unexplained"
  // if it replies OK (Close decides); nothing more is written for it.
  if (!req.pending.empty()) return;
  EndHeld(dir);
  req.pending = std::move(why);
  dirs_.at(dir).pending = true;
}

void TraceRecorder::EndReading(Context &ctx, Ino dir, const Req &req,
                               const absl::Status &status) {
  Dir &state = dirs_.at(dir);
  if (!state.reading || state.read_slot != req.slot) return;
  if (status.ok()) {
    Unexplained(ctx, dir,
                "a listing's reads ended without their line, and its "
                "request replied OK");
    return;
  }
  if (!req.interrupted || ErrnoOf(status) != EINTR) {
    Cut(ctx, dir,
        absl::StrCat("failed: a listing failed half-way: ", status.ToString()));
    return;
  }
  std::vector<std::string> held = std::move(state.held);
  EndHeld(dir);
  Write(dir, absl::StrCat("{\"i\":", ++line_, ",\"c\":", JsonStr(cause_),
                          R"(,"ev":"interrupt","p":"p)", req.slot, R"(","db":)",
                          state.read_db, "}"));
  for (const std::string &json : held) Write(dir, json);
  // The next line carries its state (the held lines changed it).
  state.last.clear();
  covered_.insert(dir);
}

void TraceRecorder::Close(
    Context &ctx, Frame &frame, const absl::Status &status,
    absl::FunctionRef<std::string(const Req &)> unmodelled_end) {
  constexpr std::string_view kUnexplainedPrefix = "unexplained: ";
  for (auto &[dir, req] : frame.reqs) {
    EndReading(ctx, dir, req, status);
    if (!req.pending.empty()) {
      dirs_.at(dir).pending = false;
      if (status.ok()) {
        Unexplained(ctx, dir,
                    absl::StrCat(req.pending, ", and its request replied OK"));
      } else {
        Cut(ctx, dir,
            absl::StrCat("failed: ", req.pending, ": ", status.ToString()));
      }
    } else if (Traced(dir) && req.arrived) {
      // An interrupted request's EINTR is the model's (its interrupt line
      // made the request idle); anything else is the frame's to judge.
      const std::string why =
          req.interrupted && ErrnoForProgram(req, ErrnoOf(status)) == EINTR
              ? ""
              : unmodelled_end(req);
      if (why.empty() && frame.sent_errno == kNotReplied) {
        // ~FuseRequest sends ECOMM, which no model request replies.
        Unexplained(ctx, dir, "its request returned OK without replying");
      } else if (why.empty()) {
        // What T_Reply compares with the model's reply (step 12.7b): the
        // errno the FUSE request sent (Replied), else the frame's status
        // (a frame inside one, or no reply sent through fuse_dispatch); and a
        // lookup's answer.
        const int err =
            ErrnoForProgram(req, frame.sent_errno.value_or(ErrnoOf(status)));
        Emit(ctx, dir, &req, "reply",
             absl::StrCat(",\"errno\":", err,
                          req.answer.empty()
                              ? ""
                              : absl::StrCat(",\"ans\":", req.answer)));
      } else if (why.starts_with(kUnexplainedPrefix)) {
        Unexplained(ctx, dir, why.substr(kUnexplainedPrefix.size()));
      } else {
        Cut(ctx, dir, why);
      }
    }
    dirs_.at(dir).slots.erase(req.slot);
  }
  frame.reqs.clear();
}

bool TraceRecorder::Traced(Ino dir) const {
  auto it = dirs_.find(dir);
  return it != dirs_.end() && !it->second.dead;
}

std::vector<Ino> TraceRecorder::AllDirs(Context &ctx) {
  std::vector<Ino> dirs;
  absl::StatusOr<sqlite3::Statement *> stmt =
      ctx.db.Prepared("SELECT inode FROM directories ORDER BY inode");
  CHECK_OK(stmt.status());
  CHECK_OK((*stmt)->ForEachRow([&](sqlite3::Statement &row) {
    dirs.push_back(row.Column<int64_t>(0));
    return absl::OkStatus();
  }));
  return dirs;
}

std::string TraceRecorder::State::Json() const {
  std::string out = "{\"dent\":[";
  bool first = true;
  for (const auto &[name, value] : dent) {
    absl::StrAppend(&out, first ? "" : ",", "[", Name(name), ",",
                    JsonStr(value), "]");
    first = false;
  }
  absl::StrAppend(&out, "]", rest, "}");
  return out;
}

std::string TraceRecorder::Snapshot(Context &ctx, Ino dir) {
  return SnapshotState(ctx, dir).Json();
}

TraceRecorder::State TraceRecorder::SnapshotState(Context &ctx, Ino dir) {
  State out;
  {
    absl::StatusOr<sqlite3::Statement *> stmt = ctx.db.Prepared(
        "SELECT d.name, d.state, i.backing_ino, i.btime_s, i.btime_ns "
        "FROM dentries d LEFT JOIN inodes i ON i.id = d.inode "
        "WHERE d.parent = ? ORDER BY d.name");
    CHECK_OK(stmt.status());
    CHECK_OK((*stmt)->Bind(1, dir));
    CHECK_OK((*stmt)->ForEachRow([&](sqlite3::Statement &row) {
      std::string name = row.Column<std::string>(0);
      const std::string state = row.Column<std::string>(1);
      // Columns 3 and 4 are the row's birth time (NULL when the row holds
      // none, or the join found no row); the key spells unknown, never a
      // plain read's 0,0.
      out.dent.emplace_back(
          std::move(name),
          state == "present"
              ? Key(row.Column<uint64_t>(2), !row.ColumnIsNull(3),
                    row.Column<int64_t>(3), row.Column<int64_t>(4))
              : state);
      return absl::OkStatus();
    }));
  }
  bool complete = false;
  int64_t epoch = 0;
  {
    absl::StatusOr<sqlite3::Statement *> stmt = ctx.db.Prepared(
        "SELECT children_complete, epoch FROM directories WHERE inode = ?");
    CHECK_OK(stmt.status());
    CHECK_OK((*stmt)->Bind(1, dir));
    CHECK_OK((*stmt)->ForEachRow([&](sqlite3::Statement &row) -> absl::Status {
      ASSIGN_OR_RETURN(complete, row.ColumnInRange<bool>(0));
      epoch = row.Column<int64_t>(1);
      return absl::OkStatus();
    }));
  }
  bool valid = false;
  {
    absl::StatusOr<sqlite3::Statement *> stmt =
        ctx.db.Prepared("SELECT attrs_valid FROM inodes WHERE id = ?");
    CHECK_OK(stmt.status());
    CHECK_OK((*stmt)->Bind(1, dir));
    CHECK_OK((*stmt)->ForEachRow([&](sqlite3::Statement &row) -> absl::Status {
      ASSIGN_OR_RETURN(valid, row.ColumnInRange<bool>(0));
      return absl::OkStatus();
    }));
  }
  bool dirty = false;
  {
    absl::StatusOr<sqlite3::Statement *> stmt =
        ctx.db.Prepared("SELECT 1 FROM dirty WHERE inode = ?");
    CHECK_OK(stmt.status());
    CHECK_OK((*stmt)->Bind(1, dir));
    CHECK_OK((*stmt)->ForEachRow([&](sqlite3::Statement &) {
      dirty = true;
      return absl::OkStatus();
    }));
  }
  absl::StatusOr<bool> clean = GetCleanShutdown(ctx.db);
  CHECK_OK(clean.status());
  auto inflight = ctx.fills.inflight.find(dir);
  out.rest = absl::StrCat(
      ",\"complete\":", Bool(complete), ",\"epoch\":", epoch,
      ",\"valid\":", Bool(valid), ",\"dirty\":", Bool(dirty),
      ",\"clean\":", Bool(*clean),
      ",\"durable\":", Bool(ctx.dirty.durable.contains(dir)), ",\"inflight\":",
      inflight == ctx.fills.inflight.end() ? 0 : inflight->second);
  if (resolving_ != dir) return out;
  for (auto &[name, value] : out.dent) {
    if (absl::c_any_of(resolves_waiting_, [&](const auto &waiting) {
          return waiting.first == name;
        })) {
      value = "unknown";
    }
  }
  return out;
}

void TraceRecorder::Write(Ino dir, const std::string &json) {
  if (!directories_enabled_) return;
  if (auto it = dirs_.find(dir); it != dirs_.end()) {
    if (it->second.pending) return;  // Its end is decided later (Defer).
    if (it->second.reading) {
      it->second.held.push_back(json);
      return;
    }
  }
  std::string name = absl::StrCat(dir);
  if (auto it = dirs_.find(dir);
      it != dirs_.end() && it->second.incarnation > 1) {
    absl::StrAppend(&name, ".", it->second.incarnation);
  }
  WriteLine(absl::StrCat("DCFS-TRACE ", trace_, " ", name, " ", json, "\n"));
}

void TraceRecorder::WriteLine(const std::string &line) {
  // A daemon process's traces are named at its first RunStarting, StartRun's
  // first step, which Startup (dcfs/backing.cc) takes before InitRoot and
  // before any request is served; a line before it would belong to no
  // database's traces.
  CHECK(!trace_.empty()) << "a trace line before the run's start: " << line;
  if (run_ != 0) {
    // A daemon process's run number, the JSON's first field (every line is
    // `<tag> <trace> <id> {...}`, and its JSON is an object).
    std::string stamped = line;
    size_t brace = stamped.find('{');
    CHECK_NE(brace, std::string::npos) << line;
    stamped.insert(brace + 1, absl::StrCat("\"run\":", run_, ","));
    WriteBytes(stamped);
    return;
  }
  WriteBytes(line);
}

void TraceRecorder::WriteBytes(const std::string &line) {
  std::string_view rest = line;
  while (!rest.empty()) {
    absl::StatusOr<size_t> n = BackingWrite(fd_, rest.data(), rest.size());
    if (!n.ok() && StatusToErrno(n.status()) == EINTR) continue;
    CHECK_OK(n) << "writing a trace line";
    CHECK_GT(*n, 0u) << "writing a trace line";
    rest.remove_prefix(*n);
  }
}

void TraceRecorder::Emit(Context &ctx, Ino dir, Req *req, std::string_view ev,
                         std::string_view fields) {
  if (!Traced(dir)) return;
  std::string json = absl::StrCat(
      "{\"i\":", ++line_, ",\"c\":", JsonStr(cause_), ",\"ev\":", JsonStr(ev));
  if (req != nullptr) {
    absl::StrAppend(&json, R"(,"p":"p)", req->slot, "\"");
    if (!req->arrived) {
      // The request's first line: its Arrive, if its slot is idle.
      absl::StrAppend(
          &json, R"(,"req":{"k":)", JsonStr(req->kind),
          ",\"n\":", JsonStr(req->n), ",\"m\":", JsonStr(req->m),
          req->fl.empty() ? "" : absl::StrCat(",\"fl\":", JsonStr(req->fl)),
          "}");
      req->arrived = true;
    }
  }
  State now = SnapshotState(ctx, dir);
  const std::string db = now.Json();
  Dir &state = dirs_.at(dir);
  // An unchanged state is left out (the serial console is slow, and slows
  // the guest): tools/trace_validate_main.cc puts the previous line's back.
  // Not while a population's lines are held, which are reordered.
  if (db == state.last && !state.reading) {
    absl::StrAppend(&json, fields, "}");
  } else {
    absl::StrAppend(&json, fields, ",\"db\":", db, "}");
  }
  Write(dir, json);
  state.last = db;
  state.last_state = std::move(now);
  covered_.insert(dir);
}

std::string TraceRecorder::FrameEnd(std::string_view what,
                                    const absl::Status &status) {
  // A frame that failed ends the trace (its request did not finish, which
  // the model's requests always do). One that succeeded replies, and the
  // model checks that its request had (T_Reply): one that skipped a step
  // it must take is rejected there.
  if (status.ok()) return "";
  return absl::StrCat("failed: ", what, " failed: ", status.ToString());
}

void TraceRecorder::EndHeld(Ino dir) {
  // A trace that ends while a listing's lines are held ends where the
  // listing began: the held lines (after that point) are dropped, and the
  // end line is written at once (the listing's own line would have come
  // first, and never will).
  Dir &state = dirs_.at(dir);
  state.reading = false;
  state.held.clear();
}

void TraceRecorder::Unexplained(Context &ctx, Ino dir, std::string_view why) {
  if (!Traced(dir)) return;
  EndHeld(dir);
  Write(dir, absl::StrCat("{\"i\":", ++line_, ",\"c\":", JsonStr(cause_),
                          R"(,"ev":"unexplained","why":)", JsonStr(why),
                          ",\"db\":", Snapshot(ctx, dir), "}"));
  dirs_.at(dir).dead = true;
  covered_.insert(dir);
}

void TraceRecorder::Cut(Context & /*ctx*/, Ino dir, std::string_view why) {
  if (!Traced(dir)) return;
  EndHeld(dir);
  Write(dir, CutJson(dir, why));
  dirs_.at(dir).dead = true;
  covered_.insert(dir);
}

std::string TraceRecorder::CutJson(Ino dir, std::string_view why) {
  return absl::StrCat("{\"i\":", ++line_, ",\"c\":", JsonStr(cause_),
                      R"(,"ev":"cut","why":)", JsonStr(why),
                      ",\"path\":", JsonStr(dirs_.at(dir).path), "}");
}

std::string_view TraceRecorder::Origin() {
  // What made a directory row appear, from the callback that saw it first:
  // the trace's start, a mkdir's phase 3 (RecordNewChild, whose End
  // follows at once), a listing's or resolve's commit (RecordChild),
  // ParentOf. Trace.tla checks the row's first state against it.
  const std::string_view cause = cause_;
  if (cause == "BeginAll" || cause == "RunStarted") return "existing";
  if (cause == "MutationEnded") {
    const Frame *rf = InnermostRequest();
    if (rf != nullptr && rf->op == Op::kMkdir) return "mkdir";
  }
  if (cause == "PopulateCommitted" || cause == "ResolveCommitted") {
    return "listing";
  }
  if (cause == "ParentRecorded") return "parent";
  return "other";
}

void TraceRecorder::EndTheGone(const absl::btree_set<Ino> &present) {
  for (auto &[dir, state] : dirs_) {
    if (present.contains(dir)) continue;
    state.gone = true;
    if (state.dead) continue;
    EndHeld(dir);
    Write(dir, absl::StrCat("{\"i\":", ++line_, ",\"c\":", JsonStr(cause_),
                            R"(,"ev":"gone"})"));
    state.dead = true;
  }
}

void TraceRecorder::After(Context &ctx) {
  // Nothing is looked at inside a transaction (an invalidation inside an
  // upsert, say): the state there is half-written. The next callback
  // outside one checks what the transaction did.
  if (ctx.db.InTransaction()) return;
  const std::vector<Ino> all = AllDirs(ctx);
  EndTheGone(absl::btree_set<Ino>(all.begin(), all.end()));
  for (Ino dir : all) {
    int incarnation = 1;
    if (auto it = dirs_.find(dir); it != dirs_.end()) {
      if (!it->second.gone) continue;
      incarnation = it->second.incarnation + 1;
    }
    // A new directory row (or the first look at an existing one): its
    // trace begins in the state it is in now.
    dirs_[dir] = Dir{.path = PathOf(ctx, dir), .incarnation = incarnation};
    State now = SnapshotState(ctx, dir);
    const std::string db = now.Json();
    const std::string_view origin = Origin();
    // A row a listing or resolve inserted is born dirty iff its parent has
    // a mutation's mark (step 23.11, RecordChild): whether it has, read
    // from the parent's own row (the mark cannot have changed since the
    // fill's transaction), for Trace.tla's OriginOK to compare with the
    // row's.
    std::string marked;
    if (origin == "listing") {
      absl::StatusOr<bool> parent_marked = HasMutationMark(ctx, filling_dir_);
      CHECK_OK(parent_marked.status());
      marked = absl::StrCat(",\"parent_marked\":", Bool(*parent_marked));
    }
    // A row that appears while a sync point is between its snapshot and its
    // clear (a mkdir during its syncfs): that sync point's clear empties
    // Context::dirty.durable, which a born-dirty row is in (step 23.11), and
    // keeps the row's mark (it is not in the snapshot). Its trace begins
    // with that sync point in flight, past its snapshot ("sync_p": its
    // slot; Trace.tla's TraceInit), and gets its syncfs and clear lines.
    std::string in_sync;
    if (Frame *sync = SyncPastSnapshot(); sync != nullptr) {
      Req &req = Open(*sync, dir, "sync");
      req.arrived = true;
      in_sync = absl::StrCat(R"(,"sync_p":"p)", req.slot, "\"");
    }
    Write(dir, absl::StrCat("{\"i\":", ++line_, ",\"c\":", JsonStr(cause_),
                            R"(,"ev":"begin","origin":)", JsonStr(origin),
                            marked, in_sync, ",\"db\":", db, "}"));
    dirs_.at(dir).last = db;
    dirs_.at(dir).last_state = std::move(now);
    covered_.insert(dir);
    if (absl::StrContains(db, "\"refused\"")) {
      Cut(ctx, dir, "boundary: a refused boundary");
    } else if (origin == "other") {
      Unexplained(ctx, dir,
                  "a directory row appeared at a step that does "
                  "not create one");
    }
  }
  for (auto &[dir, state] : dirs_) {
    if (state.dead || state.pending || covered_.contains(dir)) continue;
    const std::string db = Snapshot(ctx, dir);
    if (db == state.last) continue;
    // A forgotten inode (InodeForgetting) made the names that pointed at
    // it unknown, which no model step does: a cut, if that is the whole
    // change.
    if (auto it = forgotten_.find(dir); it != forgotten_.end()) {
      State expected = state.last_state;
      for (auto &[name, value] : expected.dent) {
        if (it->second.contains(name) && value.starts_with("k:")) {
          value = "unknown";
        }
      }
      if (expected.Json() == db) {
        Cut(ctx, dir,
            "invalidated: a forgotten inode's dentries became unknown");
        continue;
      }
    }
    // Changed by something that is not one of its events: no model action
    // matches this line, so validation stops here.
    EndHeld(dir);
    Write(dir, absl::StrCat("{\"i\":", ++line_, ",\"c\":", JsonStr(cause_),
                            R"(,"ev":"unexplained","db":)", db, "}"));
    state.dead = true;
  }
  forgotten_.clear();
  // Child rows whose transaction never reported its commit rolled back.
  child_rows_.clear();
  covered_.clear();
}

// --- Frames ----------------------------------------------------------------

void TraceRecorder::RequestBegin(Context &ctx, const ProtocolRequest &r) {
  Enter("RequestBegin");
  Frame frame;
  frame.kind = Frame::Kind::kRequest;
  frame.op = r.op;
  frame.ino = r.ino;
  frame.newparent = r.newparent;
  frame.name = std::string(r.name);
  frame.newname = std::string(r.newname);
  frame.flags = r.flags;
  frame.offset = r.offset;
  frame.ioctl_arg = r.ioctl_arg;
  frames_.push_back(std::move(frame));
  After(ctx);
}

void TraceRecorder::RequestEnd(Context &ctx, const absl::Status &status) {
  Enter("RequestEnd");
  resolving_.reset();
  resolves_waiting_.clear();
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kRequest);
  Frame frame = std::move(frames_.back());
  frames_.pop_back();
  const int err = ErrnoOf(status);
  FileRequestEnd(frame, err);
  Close(ctx, frame, status, [&](const Req &req) -> std::string {
    if (err == 0) return "";
    // A create whose syscall succeeded and whose object could not be
    // recorded replies EEXIST too (CreatedButNotCompleted, step 11.4), but
    // a failed cache write is not modelled: that ends the trace. A create
    // whose new name was gone before its probe replies ENOENT after its
    // syscall succeeded, which the model's guards make unreachable
    // (ReplyObservable rejects it): only an out-of-band change can.
    if (IsCreate(req.kind) && err == EEXIST && req.syscall_ok) {
      return "failed: a create whose object could not be recorded (a "
             "cache write failure, which the model does not have)";
    }
    if (IsCreate(req.kind) && err == ENOENT && req.probe_absent) {
      return "out-of-band: the new name vanished before its probe";
    }
    if (ModelReplies(req, err)) return "";
    return absl::StrCat("failed: the request failed: ", status.ToString());
  });
  After(ctx);
}

// A make that was interrupted is answered ESTALE, on which the LOOKUP of the
// kernel's repeat gets the EINTR (DirCacheFS::AskedAgain), as the program does.
int TraceRecorder::ErrnoForProgram(const Req &req, int err) {
  return req.interrupted && IsCreate(req.kind) && err == ESTALE ? EINTR : err;
}

// The errors the model has: a create's EEXIST from its syscall, an
// unlink's ENOENT from its syscall, a rename's errno from its syscall (the
// reply has the syscall's) or its ENOENT before phase 1 (no source, or no
// destination for an exchange), and the EAGAIN of a readdir that kept
// finding changes. An unlink's or rename's EAGAIN goes to the model, which
// has none since P6-S1 (its phase 1 waits and resolves again) and rejects
// the reply.
bool TraceRecorder::ModelReplies(const Req &req, int err) {
  if (IsCreate(req.kind)) return err == EEXIST;
  if (req.kind == "unlink") {
    return (err == ENOENT && req.syscall_seen && !req.syscall_ok) ||
           err == EAGAIN;
  }
  if (req.kind == "rename") {
    return (req.syscall_seen && !req.syscall_ok && err == req.syscall_errno) ||
           (err == ENOENT && !req.begun) || err == EAGAIN;
  }
  return (req.kind == "readdir" || req.kind == "readdirplus") && err == EAGAIN;
}

void TraceRecorder::Replied(Context & /*ctx*/, int errnum) {
  // Only noted: no line, and no check of the directories (After), which
  // RequestEnd, right after it, makes.
  if (Frame *rf = InnermostRequest(); rf != nullptr) rf->sent_errno = errnum;
}

void TraceRecorder::GetattrBegin(Context &ctx, Ino id, bool valid) {
  Enter("GetattrBegin");
  frames_.push_back(Frame{.kind = Frame::Kind::kGetattr, .id = id});
  if (Traced(id)) {
    Frame *rf = InnermostRequest();
    const Mapping m = rf != nullptr ? Map(*rf, id) : Mapping{};
    const std::string fields = absl::StrCat(",\"valid\":", Bool(valid));
    if (m.kind == Mapping::Kind::kUnmodelled) {
      Cut(ctx, id, m.why);
    } else if (m.kind == Mapping::Kind::kRequest &&
               m.req_kind == "readdirplus" && rf->reqs.contains(id)) {
      // "."'s attributes, part of the readdirplus's first step (RDFrom).
      Req &req = rf->reqs[id];
      Emit(ctx, id, &req, "rdp_attr_check", fields);
      if (valid) {
        req.terminal = true;
      } else {
        req.expects_refresh = true;
      }
    } else {
      // A getattr request of its own: the FUSE request's (GETATTR,
      // LOOKUP of ".", OPENDIR), or one inside another request.
      Frame &owner = (m.kind == Mapping::Kind::kRequest &&
                      m.req_kind == "getattr" && !rf->reqs.contains(id))
                         ? *rf
                         : frames_.back();
      Req &req = Open(owner, id, "getattr");
      Emit(ctx, id, &req, "attr_check", fields);
      if (valid) {
        req.terminal = true;
      } else {
        req.expects_refresh = true;
      }
    }
  }
  After(ctx);
}

void TraceRecorder::GetattrEnd(Context &ctx, const absl::Status &status) {
  Enter("GetattrEnd");
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kGetattr);
  Frame frame = std::move(frames_.back());
  frames_.pop_back();
  Close(ctx, frame, status,
        [&](const Req &) { return FrameEnd("a getattr", status); });
  After(ctx);
}

void TraceRecorder::LookupBegin(Context &ctx, Ino parent,
                                std::string_view name) {
  Enter("LookupBegin");
  frames_.push_back(Frame{.kind = Frame::Kind::kLookup,
                          .id = parent,
                          .lookup_name = std::string(name)});
  After(ctx);
}

void TraceRecorder::LookupEnd(Context &ctx, const absl::Status &status) {
  Enter("LookupEnd");
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kLookup);
  Frame frame = std::move(frames_.back());
  frames_.pop_back();
  Close(ctx, frame, status,
        [&](const Req &) { return FrameEnd("a lookup", status); });
  After(ctx);
}

void TraceRecorder::LookupAnswered(Context &ctx, Ino parent,
                                   std::string_view /*name*/,
                                   LookupAnswer answer, Ino child) {
  // A lookup request's answer, for its reply line (T_Reply compares it with
  // the model's). An unlink's or rename's resolve answers nothing they
  // reply but its ENOENT, which their errno says. Only noted, as Replied:
  // LookupEnd follows at once and checks.
  if (Req *req = Traced(parent) ? Find(parent) : nullptr;
      req != nullptr && req->kind == "lookup") {
    switch (answer) {
      case LookupAnswer::kFound:
        req->answer = JsonStr(KeyOf(ctx, child));
        break;
      case LookupAnswer::kNegative:
        req->answer = JsonStr("neg");
        break;
      case LookupAnswer::kRefused:
        req->answer = JsonStr("refused");
        break;
    }
  }
}

void TraceRecorder::RefreshBegin(Context &ctx, Ino id) {
  Enter("RefreshBegin");
  frames_.push_back(Frame{.kind = Frame::Kind::kRefresh, .id = id});
  if (Traced(id)) {
    // A refresh a request of the directory expects (a getattr's, a
    // readdirplus's or a mutation's last steps) is that request's.
    bool expected = false;
    for (size_t i = frames_.size() - 1; i-- > 0;) {
      auto it = frames_[i].reqs.find(id);
      if (it != frames_[i].reqs.end() && it->second.expects_refresh) {
        expected = true;
        break;
      }
      if (frames_[i].kind == Frame::Kind::kRequest) break;
    }
    if (!expected) {
      absl::StatusOr<CachedAttr> attr = GetAttr(ctx, id);
      if (attr.ok() && attr->valid) {
        // Of valid attributes: the model would serve them, and refreshing
        // a correct value changes nothing it can see. Its fill must record
        // nothing if a mutation of the directory begins or ends meanwhile
        // (checked in AttrsFilled).
        frames_.back().silent = true;
        frames_.back().mark = dirs_.at(id).mutation_lines;
      } else {
        // A getattr of its own, whose check found them unknown.
        Req &req = Open(frames_.back(), id, "getattr");
        Emit(ctx, id, &req, "attr_check", ",\"valid\":false");
        req.expects_refresh = true;
      }
    }
  }
  After(ctx);
}

void TraceRecorder::RefreshEnd(Context &ctx, const absl::Status &status) {
  Enter("RefreshEnd");
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kRefresh);
  Frame frame = std::move(frames_.back());
  frames_.pop_back();
  Close(ctx, frame, status,
        [&](const Req &) { return FrameEnd("a refresh", status); });
  After(ctx);
}

void TraceRecorder::SyncBegin(Context &ctx) {
  Enter("SyncBegin");
  frames_.push_back(Frame{.kind = Frame::Kind::kSync});
  After(ctx);
}

void TraceRecorder::SyncEnd(Context &ctx, const absl::Status &status) {
  Enter("SyncEnd");
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kSync);
  Frame frame = std::move(frames_.back());
  frames_.pop_back();
  Close(ctx, frame, status,
        [&](const Req &) { return FrameEnd("a sync point", status); });
  After(ctx);
}

// A recovering start's re-read of `dir`'s listing: to the model a readdir
// of it that arrives after the probe (mode "up") and is answered, so its
// frame is a READDIR's (offset 0: no continuation), with no FUSE reply: its
// reply line carries the frame's status, as a frame inside a request does.
// Its list checks, population and reply are then the readdir's own lines.
void TraceRecorder::RereadBegin(Context &ctx, Ino dir) {
  Enter("RereadBegin");
  frames_.push_back(
      Frame{.kind = Frame::Kind::kRequest, .op = Op::kReaddir, .ino = dir});
  After(ctx);
}

void TraceRecorder::RereadEnd(Context &ctx, const absl::Status &status) {
  RequestEnd(ctx, status);
}

// --- Reading -----------------------------------------------------------------

void TraceRecorder::LookupDecided(Context &ctx, Ino parent,
                                  std::string_view name, LookupOutcome outcome,
                                  Ino child) {
  Enter("LookupDecided");
  if (outcome == LookupOutcome::kFound) {
    Resolved(ctx, parent, name, KeyOf(ctx, child));
  }
  // ResolveName takes its fill snapshot after this (with nothing that
  // emits a line between): marking here is the earlier, stricter point.
  if (outcome == LookupOutcome::kResolve) {
    listing_marks_[parent] = mutation_seq_;
  }
  if (Traced(parent)) {
    CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kLookup);
    Req *req = Find(parent);
    if (req == nullptr) {
      Frame *rf = InnermostRequest();
      const Mapping m = rf != nullptr ? Map(*rf, parent) : Mapping{};
      if (m.kind == Mapping::Kind::kUnmodelled) {
        Cut(ctx, parent, m.why);
      } else if (m.kind == Mapping::Kind::kRequest) {
        if (m.req_kind == "lookup" || m.req_kind == "unlink" ||
            m.req_kind == "rename") {
          req = &Open(*rf, parent, m.req_kind, m.n, m.m, m.fl);
        } else {
          // Not a step of this kind of request: the model rejects it.
          req = &Open(*rf, parent, m.req_kind, m.n, m.m, m.fl);
        }
      } else {
        // A lookup of its own (LookupOrPopulate outside any request of
        // this directory, e.g. a test resolving a name directly).
        req = &Open(frames_.back(), parent, "lookup", EscapeBytes(name));
      }
    }
    if (req != nullptr) {
      std::string fields = absl::StrCat(",\"n\":", Name(name));
      switch (outcome) {
        case LookupOutcome::kFound: {
          absl::StatusOr<CachedAttr> attr = GetAttr(ctx, child);
          CHECK_OK(attr.status());
          struct timespec bt = BtimeOrZero(*attr);
          absl::StrAppend(
              &fields, R"(,"out":"found","key":)",
              JsonStr(Key(attr->backing_ino, attr->btime.has_value(), bt.tv_sec,
                          bt.tv_nsec)));
          break;
        }
        case LookupOutcome::kNegative:
          absl::StrAppend(&fields, R"(,"out":"neg")");
          break;
        case LookupOutcome::kResolve:
          absl::StrAppend(&fields, R"(,"out":"resolve")");
          break;
        case LookupOutcome::kPopulate:
          absl::StrAppend(&fields, R"(,"out":"populate")");
          break;
        case LookupOutcome::kRefused:
          break;
      }
      if (outcome == LookupOutcome::kRefused) {
        Cut(ctx, parent, "boundary: a refused boundary");
      } else {
        Emit(ctx, parent, req, "lookup", fields);
        // A lookup request's answer; a mutation's resolve goes on.
        if (req->kind == "lookup" && (outcome == LookupOutcome::kFound ||
                                      outcome == LookupOutcome::kNegative)) {
          req->terminal = true;
        }
      }
    }
  }
  After(ctx);
}

void TraceRecorder::ResolveProbed(Context &ctx, Ino parent,
                                  std::string_view name,
                                  const NameProbe &probe) {
  Enter("ResolveProbed");
  if (!resolves_waiting_.empty()) {
    resolves_waiting_.back().second = probe;
    return;
  }
  ProbeLine(ctx, parent, name, probe);
  After(ctx);
}

void TraceRecorder::ProbeLine(Context &ctx, Ino parent, std::string_view name,
                              const NameProbe &probe) {
  if (probe.kind == NameProbe::Kind::kPresent) {
    Resolved(
        ctx, parent, name,
        Key(probe.ino, probe.btime_known, probe.btime_sec, probe.btime_nsec));
  }
  if (Traced(parent)) {
    Req *req = Find(parent);
    if (req == nullptr) {
      Unexplained(ctx, parent, "a resolve outside a request");
    } else if (probe.kind == NameProbe::Kind::kRefused) {
      Cut(ctx, parent, "boundary: a refused boundary");
    } else {
      Emit(
          ctx, parent, req, "probe",
          absl::StrCat(",\"n\":", Name(name), ",\"what\":", ProbeValue(probe)));
    }
  }
}

void TraceRecorder::AnsweredUnrecorded(Context &ctx, Ino id,
                                       const absl::Status &recorded) {
  Enter("AnsweredUnrecorded");
  Cut(ctx, id, FrameEnd("a record of what a request read", recorded));
  After(ctx);
}

void TraceRecorder::ResolveCommitted(Context &ctx, Ino parent,
                                     std::string_view name,
                                     uint64_t /*snapshot*/, bool recorded) {
  Enter("ResolveCommitted");
  if (!resolves_waiting_.empty() && resolves_waiting_.front().first == name) {
    ResolveLine(ctx, parent, name);
    ProbeLine(ctx, parent, name, resolves_waiting_.front().second);
    resolves_waiting_.erase(resolves_waiting_.begin());
  }
  if (Traced(parent)) {
    Req *req = Find(parent);
    if (req == nullptr) {
      Unexplained(ctx, parent, "a resolve outside a request");
    } else {
      Emit(ctx, parent, req, "resolve_commit",
           absl::StrCat(",\"recorded\":", Bool(recorded)));
      if (req->kind == "lookup") req->terminal = true;
    }
  }
  ChildFills(ctx, parent);
  filling_dir_ = parent;
  After(ctx);
  filling_dir_ = 0;
  // Unrecorded, the listing goes no further.
  if (!recorded) resolves_waiting_.clear();
  if (resolves_waiting_.empty()) resolving_.reset();
}

void TraceRecorder::ChildRowRecorded(Context & /*ctx*/, Ino dir, Ino child,
                                     bool filled, bool /*created*/) {
  Enter("ChildRowRecorded");
  // Inside the caller's transaction: its line once that committed.
  child_rows_[dir].emplace_back(child, filled);
}

void TraceRecorder::ResolvesUndone(Context & /*ctx*/, Ino dir) {
  Enter("ResolvesUndone");
  child_rows_.erase(dir);
}

void TraceRecorder::ChildFills(Context &ctx, Ino dir) {
  auto it = child_rows_.find(dir);
  if (it == child_rows_.end()) return;
  // Out of the table first: a fill's lines may add to it, which moves its
  // elements.
  std::vector<std::pair<Ino, bool>> rows = std::move(it->second);
  child_rows_.erase(it);
  auto found = listing_marks_.find(dir);
  int64_t mark = found == listing_marks_.end() ? -1 : found->second;
  for (const auto &[child, filled] : rows) {
    if (child == dir || !Traced(child)) continue;
    Fill(ctx, child, mark, filled);
  }
}

void TraceRecorder::MutationLine(Ino dir, bool begun) {
  Dir &state = dirs_.at(dir);
  ++state.mutation_lines;
  state.last_mutation = ++mutation_seq_;
  // A trace that began with a mutation of the directory in flight sees
  // its end without its phase 1: never below zero.
  if (begun) {
    ++state.open_mutations;
  } else if (state.open_mutations > 0) {
    --state.open_mutations;
  }
}

void TraceRecorder::Fill(Context &ctx, Ino dir, int64_t mark, bool filled) {
  // The code's own decision, checked against what the trace saw: recording
  // although a mutation of the directory began or ended since the fill's
  // snapshot event, or is in flight, is unexplained (the model's whole
  // getattr would not record, and over valid attributes it would not even
  // run). The recorder's own record, not CanFill, so that a fault in
  // the guard or a snapshot taken late is not judged by itself.
  const Dir &state = dirs_.at(dir);
  if (filled && mark < 0) {
    Unexplained(ctx, dir,
                "attributes recorded by a fill whose snapshot event was not "
                "seen");
    return;
  }
  if (filled && (state.last_mutation > mark || state.open_mutations > 0)) {
    Unexplained(ctx, dir,
                "attributes recorded although a mutation of the directory "
                "began or ended since the fill's snapshot");
    return;
  }
  Emit(ctx, dir, nullptr, "child_fill",
       absl::StrCat(",\"filled\":", Bool(filled)));
}

void TraceRecorder::PopulateStarted(Context &ctx, Ino dir) {
  Enter("PopulateStarted");
  // PopulateDirectory took its fill snapshot just before.
  listing_marks_[dir] = mutation_seq_;
  if (Traced(dir)) {
    Req *req = Find(dir);
    Dir &state = dirs_.at(dir);
    if (req == nullptr) {
      Unexplained(ctx, dir, "a listing outside a request");
    } else if (state.reading) {
      Cut(ctx, dir,
          "overlapping-listings: a listing during another listing's reads");
    } else {
      state.read_db = Snapshot(ctx, dir);
      state.read_slot = req->slot;
      state.reading = true;
    }
  }
  After(ctx);
}

void TraceRecorder::PopulateRead(Context &ctx, Ino dir, ListingFn listing) {
  Enter("PopulateRead");
  if (Traced(dir)) {
    Dir &state = dirs_.at(dir);
    std::string list;
    bool refused = false;
    listing([&](std::string_view name, const NameProbe &probe) {
      if (probe.kind == NameProbe::Kind::kRefused) refused = true;
      if (probe.kind == NameProbe::Kind::kPresent) {
        Resolved(ctx, dir, name,
                 Key(probe.ino, probe.btime_known, probe.btime_sec,
                     probe.btime_nsec));
      }
      absl::StrAppend(&list, list.empty() ? "" : ",", "[", Name(name), ",",
                      ProbeValue(probe), "]");
    });
    if (!state.reading) {
      Unexplained(ctx, dir, "a listing read without its start");
    } else {
      // The line goes where the population started, before the lines
      // held since: the model's PopulateRead is one step at that point.
      // (If a request that ran during the reads changed a name the reads
      // saw, no behavior matches and validation fails: README.)
      std::vector<std::string> held = std::move(state.held);
      state.held.clear();
      state.reading = false;
      if (refused) {
        Write(dir, CutJson(dir, "boundary: a refused boundary"));
        state.dead = true;
      } else {
        Write(dir, absl::StrCat("{\"i\":", ++line_, ",\"c\":", JsonStr(cause_),
                                R"(,"ev":"populate_read","p":"p)",
                                state.read_slot, R"(","listing":[)", list,
                                "],\"db\":", state.read_db, "}"));
        for (const std::string &json : held) Write(dir, json);
      }
      covered_.insert(dir);
    }
  }
  After(ctx);
}

void TraceRecorder::PopulateCommitted(Context &ctx, Ino dir,
                                      uint64_t /*snapshot*/, bool recorded) {
  Enter("PopulateCommitted");
  if (Traced(dir)) {
    Req *req = Find(dir);
    if (req == nullptr) {
      Unexplained(ctx, dir, "a listing outside a request");
    } else {
      // An interrupted population's commit and the act on its interrupt are
      // one step of the model (Interrupted).
      Emit(ctx, dir, req, req->interrupted ? "interrupt" : "populate_commit",
           absl::StrCat(",\"recorded\":", Bool(recorded)));
      // A lookup request's answer; a readdir checks its listing again, a
      // mutation's resolve goes on.
      if (req->kind == "lookup") req->terminal = true;
    }
  }
  ChildFills(ctx, dir);
  filling_dir_ = dir;
  After(ctx);
  filling_dir_ = 0;
}

void TraceRecorder::ListingStep(Context &ctx, Ino dir, std::string_view ev,
                                std::string_view fields, bool served) {
  if (!Traced(dir)) return;
  Frame *rf = InnermostRequest();
  Mapping m = rf != nullptr ? Map(*rf, dir) : Mapping{};
  if (m.kind != Mapping::Kind::kRequest ||
      (m.req_kind != "readdir" && m.req_kind != "readdirplus")) {
    Unexplained(ctx, dir, "a listing's step outside a readdir");
    return;
  }
  Req &req =
      rf->reqs.contains(dir) ? rf->reqs[dir] : Open(*rf, dir, m.req_kind);
  Emit(ctx, dir, &req, ev, fields);
  if (served && req.kind == "readdir") req.terminal = true;
}

void TraceRecorder::ListChecked(Context &ctx, Ino dir, bool complete) {
  Enter("ListChecked");
  resolving_.reset();
  resolves_waiting_.clear();
  ListingStep(ctx, dir, "list_check",
              absl::StrCat(",\"complete\":", Bool(complete)), complete);
  After(ctx);
}

void TraceRecorder::NamesReadAlone(Context &ctx, Ino dir) {
  Enter("NamesReadAlone");
  resolving_.reset();
  resolves_waiting_.clear();
  Cut(ctx, dir, "failed: a read for a listing failed");
  After(ctx);
}

void TraceRecorder::ListResolves(Context &ctx, Ino dir, std::string_view name) {
  Enter("ListResolves");
  if (resolving_.has_value()) {
    resolves_waiting_.emplace_back(name, NameProbe{});
    return;
  }
  // The model's fill snapshot is taken after this, as after LookupDecided. (Of
  // the names that wait, too: they are of one fill.)
  listing_marks_[dir] = mutation_seq_;
  ResolveLine(ctx, dir, name);
  After(ctx);
}

void TraceRecorder::ResolveLine(Context &ctx, Ino dir, std::string_view name) {
  resolving_ = dir;
  ListingStep(ctx, dir, "list_resolve", absl::StrCat(",\"n\":", Name(name)),
              /*served=*/false);
}

void TraceRecorder::AttrsStatted(Context &ctx, Ino id, bool bad) {
  Enter("AttrsStatted");
  if (frames_.empty() || frames_.back().kind != Frame::Kind::kRefresh ||
      frames_.back().id != id) {
    MutationStatted(ctx, id, bad);
    After(ctx);
    return;
  }
  if (Traced(id) && !frames_.back().silent) {
    Req *req = Find(id);
    if (req == nullptr) {
      Unexplained(ctx, id, "a refresh outside a request");
    } else {
      Emit(ctx, id, req, "stat", bad ? ",\"bad\":true" : ",\"bad\":false");
    }
  }
  After(ctx);
}

// Row F1513: a mutation's phase-3 statx (ReadPhase3Attrs), with
// the mutation in flight, after its syscall: its "stat" line, before its
// end line (the model's CreateDirStat, UnlinkDirStat, RenameDirStat,
// AttrChangeDirStat).
void TraceRecorder::MutationStatted(Context &ctx, Ino id, bool bad) {
  if (!Traced(id)) return;
  Req *req = RequestReq(id);
  if (req == nullptr || !IsMutation(req->kind) || !req->syscall_ok) {
    Unexplained(ctx, id, "a phase-3 statx outside its mutation");
    return;
  }
  Emit(ctx, id, req, "stat", bad ? ",\"bad\":true" : ",\"bad\":false");
}

void TraceRecorder::AttrsFilled(Context &ctx, Ino id, bool recorded) {
  Enter("AttrsFilled");
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kRefresh &&
        frames_.back().id == id);
  if (recorded && IdentWritten(id)) {
    // A committed WriteAttrs of `id` (RefreshAttrs or RefreshAttrsFromFd): the
    // identity model's Refresh (or RefreshRoot). The line is recorded when the
    // event fires: on the listing and resolve paths (RecordChild's
    // ReconcileAttrs) that is inside the outer populate or ResolveName
    // transaction, before it commits. The early line cannot hide a lost birth
    // time; if that transaction rolls back, a later refresh line can at worst
    // be falsely rejected, only when the backing stops reporting a birth time
    // it reported before (the btime note's section 3.5). A skipped write or a
    // nodeid without an identity trace yet has no line.
    IdentLine(ctx, id, "AttrsFilled", "refresh");
  }
  if (Traced(id) && frames_.back().silent) {
    auto inflight = ctx.fills.inflight.find(id);
    if (recorded && (dirs_.at(id).mutation_lines != frames_.back().mark ||
                     inflight != ctx.fills.inflight.end())) {
      Unexplained(ctx, id,
                  "a refresh of valid attributes recorded although a "
                  "mutation of the directory began or ended since it began");
    }
  } else if (Traced(id)) {
    Req *req = Find(id);
    if (req == nullptr) {
      Unexplained(ctx, id, "a refresh outside a request");
    } else {
      Emit(ctx, id, req, "fill",
           absl::StrCat(",\"recorded\":", Bool(recorded)));
      req->expects_refresh = false;
      req->terminal = true;
    }
  }
  After(ctx);
}

// A mutation's phase 3 wrote the attributes (RecordPhase3Attrs,
// inside its transaction): the same "refresh" line AttrsFilled writes for
// the fills. Like MutationEnding, no check of the directories here: the
// caller's phase 3 has not committed yet, and its line is MutationEnded's.
void TraceRecorder::AttrsWritten(Context &ctx, Ino id) {
  Enter("AttrsWritten");
  if (IdentWritten(id)) IdentLine(ctx, id, "AttrsWritten", "refresh");
}

void TraceRecorder::ParentLookupStarted(Context &ctx, Ino dir) {
  Enter("ParentLookupStarted");
  parent_marks_[dir] = mutation_seq_;
  After(ctx);
}

void TraceRecorder::ParentRecorded(Context &ctx, Ino dir, Ino parent,
                                   uint64_t /*snapshot*/, bool filled) {
  Enter("ParentRecorded");
  auto found = parent_marks_.find(dir);
  int64_t mark = found == parent_marks_.end() ? -1 : found->second;
  parent_marks_.erase(dir);
  if (Traced(parent)) Fill(ctx, parent, mark, filled);
  After(ctx);
}

void TraceRecorder::RootRecorded(Context &ctx, bool filled) {
  Enter("RootRecorded");
  // UpsertRoot records the root's attributes at startup, with nothing in
  // flight, unless its statx had a time that is no time.
  if (Traced(kRootInode)) {
    Emit(ctx, kRootInode, nullptr, "child_fill",
         filled ? ",\"filled\":true" : ",\"filled\":false");
  }
  After(ctx);
}

// --- Mutations ---------------------------------------------------------------

std::string TraceRecorder::KeyOf(Context &ctx, Ino id) {
  absl::StatusOr<CachedAttr> attr = GetAttr(ctx, id);
  if (!attr.ok()) return "";
  struct timespec bt = BtimeOrZero(*attr);
  return Key(attr->backing_ino, attr->btime.has_value(), bt.tv_sec, bt.tv_nsec);
}

void TraceRecorder::Resolved(Context & /*ctx*/, Ino dir, std::string_view name,
                             std::string key) {
  if (Frame *rf = InnermostRequest(); rf != nullptr) {
    rf->resolved[{dir, std::string(name)}] = std::move(key);
  }
}

void TraceRecorder::ItselfOrUnexplained(Context &ctx, const Frame &rf,
                                        Ino dir) {
  // The directory as an object (removed, moved): the model has no mutation
  // of D itself, so its trace ends -- if this request resolved one of its
  // names to D. A request naming D otherwise (a wrong id, say) is
  // unexplained.
  const std::string key = KeyOf(ctx, dir);
  auto resolved_to = [&](Ino parent, const std::string &name) {
    auto it = rf.resolved.find({parent, name});
    return it != rf.resolved.end() && !key.empty() && it->second == key;
  };
  if (resolved_to(rf.ino, rf.name) ||
      (rf.newparent != 0 && resolved_to(rf.newparent, rf.newname))) {
    Cut(ctx, dir, "dir-itself: a mutation of the directory itself");
  } else {
    Unexplained(ctx, dir,
                "a mutation names the directory in a request that did not "
                "resolve it");
  }
}

void TraceRecorder::MutationBegun(Context &ctx, IdsFn ids, bool synced) {
  Enter("MutationBegun");
  Frame *rf = InnermostRequest();
  for (Ino dir : Distinct(ids)) {
    if (!Traced(dir)) continue;
    if (rf == nullptr) {
      Unexplained(ctx, dir, "a mutation outside a request");
      continue;
    }
    const Mapping m = Map(*rf, dir);
    if (m.kind == Mapping::Kind::kUnmodelled) {
      Cut(ctx, dir, m.why);
      continue;
    }
    if (m.kind == Mapping::Kind::kNone) {
      ItselfOrUnexplained(ctx, *rf, dir);
      continue;
    }
    // Any other phase 1 is the request's line, for the model to judge: a
    // second phase 1 in one create, one in a request that is no mutation,
    // or an unlink's or rename's before its resolve all are rejected.
    Req *req = rf->reqs.contains(dir)
                   ? &rf->reqs[dir]
                   : &Open(*rf, dir, m.req_kind, m.n, m.m, m.fl);
    req->begun = true;
    Emit(ctx, dir, req, "phase1",
         absl::StrCat(R"(,"outcome":"begun","synced":)", Bool(synced)));
    MutationLine(dir, /*begun=*/true);
  }
  After(ctx);
}

std::vector<TraceRecorder::Ino> TraceRecorder::MutatedDirs(const Frame &rf) {
  std::vector<Ino> dirs = {rf.ino};
  if (rf.newparent != 0 && rf.newparent != rf.ino) dirs.push_back(rf.newparent);
  std::vector<Ino> out;
  for (Ino dir : dirs) {
    if (!Traced(dir)) continue;
    const Mapping m = Map(rf, dir);
    if (m.kind == Mapping::Kind::kRequest && IsMutation(m.req_kind)) {
      out.push_back(dir);
    }
  }
  return out;
}

void TraceRecorder::MutationSyscallStarting(Context &ctx) {
  Enter("MutationSyscallStarting");
  if (Frame *rf = InnermostRequest(); rf != nullptr) {
    rf->syscall_announced = true;
    for (Ino dir : MutatedDirs(*rf)) {
      auto it = rf->reqs.find(dir);
      if (it == rf->reqs.end() || !it->second.begun) {
        Unexplained(ctx, dir,
                    "a mutation's syscall started before its phase 1");
      }
    }
  }
  After(ctx);
}

void TraceRecorder::MutationSyscall(Context &ctx, const absl::Status &status) {
  Enter("MutationSyscall");
  Frame *rf = InnermostRequest();
  if (rf != nullptr) {
    const int err = ErrnoOf(status);
    // The call site announces its syscall first (MutationSyscallStarting,
    // the check that phase 1 came before it): one that skips it escapes that
    // check.
    if (!rf->syscall_announced) {
      for (Ino dir : MutatedDirs(*rf)) {
        Unexplained(ctx, dir,
                    "a mutation's syscall with no start event before it");
      }
    }
    // The syscall's line goes to every directory the request mutates as a
    // modelled request, whether or not its phase 1 has begun (or its
    // syscall has run before): where the model has no syscall step for it,
    // it rejects the line.
    for (Ino dir : MutatedDirs(*rf)) {
      const Mapping m = Map(*rf, dir);
      Req &req = rf->reqs.contains(dir)
                     ? rf->reqs[dir]
                     : Open(*rf, dir, m.req_kind, m.n, m.m, m.fl);
      // A rename's every errno is the model's: ENOENT, a NOREPLACE's
      // EEXIST, and any other its refusal ("EREFUSED", which Trace.tla's
      // T_RenameSyscall tells apart).
      const bool modelled = err == 0 || (IsCreate(req.kind) && err == EEXIST) ||
                            (req.kind == "unlink" && err == ENOENT) ||
                            req.kind == "rename";
      if (!modelled) {
        // Whether the request then failed (the model's requests always
        // finish: a cut) or replied OK regardless (unexplained), its
        // RequestEnd says.
        Defer(dir, req,
              absl::StrCat("a syscall error the model does not "
                           "have: ",
                           status.ToString()));
        continue;
      }
      req.syscall_seen = true;
      req.syscall_ok = err == 0;
      req.syscall_errno = err;
      // The names whose backing state the syscall may have changed (none
      // for an attribute change).
      std::string names = req.n.empty() ? "" : JsonStr(req.n);
      if (!req.m.empty()) absl::StrAppend(&names, ",", JsonStr(req.m));
      Emit(ctx, dir, &req, "syscall",
           absl::StrCat(",\"errno\":", err, ",\"names\":[", names, "]"));
    }
  }
  After(ctx);
}

void TraceRecorder::NewChildProbed(Context &ctx, Ino parent,
                                   std::string_view name,
                                   const NameProbe &probe) {
  Enter("NewChildProbed");
  if (Traced(parent)) {
    Req *req = RequestReq(parent);
    if (req == nullptr || req->kind != "create") {
      Unexplained(ctx, parent, "a create's probe outside its request");
    } else {
      req->probe_absent = probe.kind == NameProbe::Kind::kAbsent;
      Emit(
          ctx, parent, req, "probe",
          absl::StrCat(",\"n\":", Name(name), ",\"what\":", ProbeValue(probe)));
    }
  }
  After(ctx);
}

void TraceRecorder::MutationEnding(Context & /*ctx*/, IdsFn ids,
                                   absl::FunctionRef<bool(Ino)> owns) {
  Enter("MutationEnding");
  for (Ino dir : Distinct(ids)) {
    if (Req *req = RequestReq(dir); req != nullptr) req->owned = owns(dir);
  }
  // No check of the other directories here: the caller's phase 3 has just
  // committed, and its line is MutationEnded's (one model step).
}

void TraceRecorder::MutationEnded(Context &ctx, IdsFn ids) {
  Enter("MutationEnded");
  for (Ino dir : Distinct(ids)) {
    if (!Traced(dir)) continue;
    Req *found = RequestReq(dir);
    if (found == nullptr || !IsMutation(found->kind)) {
      Unexplained(ctx, dir, "a mutation's end outside its request");
      continue;
    }
    Req &req = *found;
    if (!req.syscall_seen && req.interrupted) {
      // Interrupted between its phase 1 and its syscall: the model's
      // Interrupt, which Ends it (Interrupted left its line to here).
      Emit(ctx, dir, &req, "interrupt");
      MutationLine(dir, /*begun=*/false);
      continue;
    }
    if (!req.syscall_seen) {
      // Before its syscall: the end of a request that failed before its
      // syscall (an OpenNode error, say), or a forbidden step. Which one,
      // its RequestEnd says (Defer).
      Defer(dir, req, "a mutation ended before its syscall");
      MutationLine(dir, /*begun=*/false);
      continue;
    }
    Emit(ctx, dir, &req, "end", absl::StrCat(",\"owned\":", Bool(req.owned)));
    MutationLine(dir, /*begun=*/false);
    // Row F1513: its phase 3 read and recorded before the end; the reply
    // is next, and nothing of the model's request remains.
    if (req.syscall_ok && !req.probe_absent) req.terminal = true;
  }
  After(ctx);
}

void TraceRecorder::NameResolved(Context &ctx, Ino parent,
                                 std::string_view name, bool found) {
  Enter("NameResolved");
  if (Traced(parent)) {
    Req *req = RequestReq(parent);
    if (req == nullptr || (req->kind != "unlink" && req->kind != "rename")) {
      Unexplained(ctx, parent, "a resolve outside an unlink or rename");
    } else {
      Emit(ctx, parent, req, "resolved",
           absl::StrCat(",\"n\":", Name(name), ",\"found\":", Bool(found)));
    }
  }
  After(ctx);
}

void TraceRecorder::Reresolve(Context &ctx, Ino parent, std::string_view name) {
  Enter("Reresolve");
  if (Traced(parent)) {
    Req *req = RequestReq(parent);
    if (req == nullptr || !IsMutation(req->kind)) {
      Unexplained(ctx, parent, "a re-resolve outside its mutation");
    } else {
      Emit(ctx, parent, req, "reresolve", absl::StrCat(",\"n\":", Name(name)));
    }
  }
  After(ctx);
}

void TraceRecorder::WritesEnded(Context &ctx, Ino id) {
  Enter("WritesEnded");
  // A file's: the model has no writable opens (and so no file).
  if (Traced(id)) Unexplained(ctx, id, "writes ended on a directory");
  After(ctx);
}

// --- Sync points -------------------------------------------------------------

void TraceRecorder::SyncSnapshotTaken(Context &ctx) {
  Enter("SyncSnapshotTaken");
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kSync);
  frames_.back().snapshot_at = callbacks_;
  // Only a running daemon makes a sync point (the stop makes none:
  // FinishRun).
  for (auto &[dir, state] : dirs_) {
    if (state.dead) continue;
    Req &req = Open(frames_.back(), dir, "sync");
    Emit(ctx, dir, &req, "sync_begin");
  }
  After(ctx);
}

void TraceRecorder::ObjectSyncing(Context &ctx, Ino id) {
  Enter("ObjectSyncing");
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kSync);
  if (auto it = dirs_.find(id); it != dirs_.end() && !it->second.dead) {
    Req &req = Open(frames_.back(), id, "sync");
    Emit(ctx, id, &req, "sync_begin", R"(,"object":true)");
  }
  After(ctx);
}

void TraceRecorder::ObjectSynced(Context &ctx, Ino /*id*/) {
  Enter("ObjectSynced");
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kSync);
  for (auto &[dir, req] : frames_.back().reqs) {
    if (Traced(dir)) Emit(ctx, dir, &req, "fsync");
  }
  After(ctx);
}

// To each directory's trace an fsync of its own: nothing of it has changed
// since what made it durable.
void TraceRecorder::ObjectsCovered(Context &ctx, std::span<const int64_t> ids) {
  Enter("ObjectsCovered");
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kSync);
  for (int64_t covered : ids) {
    Ino id = static_cast<Ino>(covered);
    auto it = dirs_.find(id);
    if (it == dirs_.end() || it->second.dead) continue;
    Req &req = Open(frames_.back(), id, "sync");
    Emit(ctx, id, &req, "sync_begin", R"(,"object":true)");
    Emit(ctx, id, &req, "fsync");
  }
  After(ctx);
}

void TraceRecorder::SyncfsStarting(Context &ctx) {
  Enter("SyncfsStarting");
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kSync);
  // The syncfs calls must follow the snapshot with nothing in between (the
  // model's S1 is both): a snapshot taken later, or anything run between,
  // is unexplained.
  if (frames_.back().snapshot_at != callbacks_ - 1) {
    for (auto &[dir, state] : dirs_) {
      if (!state.dead) {
        Unexplained(ctx, dir,
                    "a sync point's syncfs started without its snapshot "
                    "right before");
      }
    }
  }
  After(ctx);
}

void TraceRecorder::SyncfsDone(Context &ctx) {
  Enter("SyncfsDone");
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kSync);
  for (auto &[dir, req] : frames_.back().reqs) {
    if (Traced(dir)) Emit(ctx, dir, &req, "syncfs");
  }
  After(ctx);
}

void TraceRecorder::SyncCleared(Context &ctx) {
  Enter("SyncCleared");
  CHECK(!frames_.empty() && frames_.back().kind == Frame::Kind::kSync);
  // Only the directories traced when the sync point began: a directory
  // created since is not in its snapshot of the dirty set, and its row
  // stays.
  for (auto &[dir, req] : frames_.back().reqs) {
    if (!Traced(dir)) continue;
    Emit(ctx, dir, &req, "sync_clear");
    req.terminal = true;
  }
  After(ctx);
}

void TraceRecorder::CacheMadeDurable(Context &ctx) {
  Enter("CacheMadeDurable");
  // Every directory: the durable point makes the whole cache durable
  // (dcfs.tla's CacheDurable).
  for (auto &[dir, state] : dirs_) {
    if (!state.dead) Emit(ctx, dir, nullptr, "cache_durable");
  }
  After(ctx);
}

// --- Startup and shutdown ----------------------------------------------------

void TraceRecorder::RunLineWritten(Context &ctx, Ino dir) {
  auto it = dirs_.find(dir);
  if (it == dirs_.end() || it->second.dead) return;
  it->second.last_state = SnapshotState(ctx, dir);
  it->second.last = it->second.last_state.Json();
  covered_.insert(dir);
}

void TraceRecorder::RunStarting(Context &ctx) {
  Enter("RunStarting");
  absl::StatusOr<bool> clean = GetCleanShutdown(ctx.db);
  CHECK_OK(clean.status());
  if (daemon_.has_value()) {
    if (trace_.empty()) StartDaemonProcess(ctx, *daemon_);
    // An earlier process of the boot may have begun the trace of any nodeid
    // that has a row (a nodeid is never handed out again: AUTOINCREMENT,
    // ident.tla's Target = FALSE); one whose row is gone has no step left
    // that a trace could take.
    absl::StatusOr<sqlite3::Statement *> rows =
        ctx.db.Prepared("SELECT id FROM inodes");
    CHECK_OK(rows.status());
    CHECK_OK((*rows)->ForEachRow([&](sqlite3::Statement &row) {
      Ino id = row.Column<int64_t>(0);
      if (!IsStub(id)) carried_.insert(id);
      return absl::OkStatus();
    }));
  }
  dirty_keys_.clear();
  {
    absl::StatusOr<sqlite3::Statement *> stmt = ctx.db.Prepared(
        "SELECT i.backing_ino, i.btime_s, i.btime_ns FROM dirty d "
        "JOIN inodes i ON i.id = d.inode");
    CHECK_OK(stmt.status());
    CHECK_OK((*stmt)->ForEachRow([&](sqlite3::Statement &row) {
      // Columns 1 and 2 are the row's birth time (NULL when unknown); the
      // key spells unknown, as SnapshotState spells the same row.
      dirty_keys_.push_back(Key(row.Column<uint64_t>(0), !row.ColumnIsNull(1),
                                row.Column<int64_t>(1),
                                row.Column<int64_t>(2)));
      return absl::OkStatus();
    }));
  }
  holds_ = HeldCopies(ctx);
  // A new process knows nothing of the traces of the last one: every
  // directory gets these lines, and the traces that have begun take them.
  for (Ino dir : AllDirs(ctx)) {
    const std::string db = Snapshot(ctx, dir);
    if (!*clean) {
      Write(dir, absl::StrCat("{\"i\":", ++line_, ",\"c\":", JsonStr(cause_),
                              R"(,"ev":"crash","db":)", db, "}"));
    }
    Write(dir, absl::StrCat("{\"i\":", ++line_, ",\"c\":", JsonStr(cause_),
                            R"(,"ev":"restart","db":)", db, "}"));
    RunLineWritten(ctx, dir);
  }
  // The nodeids' traces: a new mount holds no nodeid (lifetime.tla's Crash,
  // or the Restart after a DESTROY).
  LifeRunLines(ctx, "RunStarting", *clean ? "restart" : "crash");
  IdentRunLines(ctx, "RunStarting", *clean ? "restart" : "crash");
}

std::string TraceRecorder::LateCloseField(Context &ctx) const {
  bool read_one = false;
  bool moved = false;
  for (const auto &[id, copy] : holds_) {
    std::optional<std::string> found = AttrsOnceUnheld(ctx, id);
    if (!found.has_value()) continue;
    read_one = true;
    moved = moved || copy != found;
  }
  if (!read_one) return "";
  return absl::StrCat(",\"late_close\":", JsonStr(moved ? "moved" : "same"));
}

std::string TraceRecorder::DeadOpenField(Context &ctx) {
  absl::StatusOr<sqlite3::Statement *absl_nonnull> stmt = ctx.db.Prepared(
      "SELECT i.backing_ino, i.btime_s, i.btime_ns FROM held_inodes h "
      "JOIN inodes i ON i.id = h.inode");
  CHECK_OK(stmt.status());
  std::string_view field;
  absl::StatusOr<bool> row = (*stmt)->Step();
  for (; row.ok() && *row; row = (*stmt)->Step()) {
    field = ",\"dead_open\":true";
    dirty_keys_.push_back(
        Key((*stmt)->Column<uint64_t>(0), !(*stmt)->ColumnIsNull(1),
            (*stmt)->Column<int64_t>(1), (*stmt)->Column<int64_t>(2)));
  }
  CHECK_OK(row.status());
  CHECK_OK((*stmt)->Reset());
  return std::string(field);
}

void TraceRecorder::Recovered(Context &ctx) {
  Enter("Recovered");
  std::string dead_open = DeadOpenField(ctx);
  // The keys of the inodes that were dirty (RunStarting read them): only a
  // dentry pointing at one of them may recovery make unknown in a clean
  // directory (Trace.tla's T_Recover).
  std::string keys;
  for (const std::string &key : dirty_keys_) {
    absl::StrAppend(&keys, keys.empty() ? "" : ",", JsonStr(key));
  }
  std::string late_close = LateCloseField(ctx);
  for (Ino dir : AllDirs(ctx)) {
    Write(dir, absl::StrCat("{\"i\":", ++line_, ",\"c\":", JsonStr(cause_),
                            R"(,"ev":"recover","dirty_keys":[)", keys, "]",
                            late_close, dead_open,
                            ",\"db\":", Snapshot(ctx, dir), "}"));
    RunLineWritten(ctx, dir);
  }
  dirty_keys_.clear();
  holds_.clear();
}

void TraceRecorder::RunStarted(Context &ctx) {
  Enter("RunStarted");
  for (Ino dir : AllDirs(ctx)) {
    Write(dir,
          absl::StrCat("{\"i\":", ++line_, ",\"c\":", JsonStr(cause_),
                       R"(,"ev":"start_run","db":)", Snapshot(ctx, dir), "}"));
    RunLineWritten(ctx, dir);
  }
  // After the sweep of unnamed rows (lifetime.tla's Restart).
  LifeRunLines(ctx, "RunStarted", "start");
  IdentRunLines(ctx, "RunStarted", "start");
  // The directories whose traces begin now (the others began in an earlier
  // run, and ignore this second "begin").
  After(ctx);
}

void TraceRecorder::RecoveryDone(Context &ctx) {
  Enter("RecoveryDone");
  // Every directory, as the start's other lines: the probe ended
  // (dcfs.tla's ProbesDone).
  for (Ino dir : AllDirs(ctx)) {
    Write(dir, absl::StrCat("{\"i\":", ++line_, ",\"c\":", JsonStr(cause_),
                            R"(,"ev":"recovery_done","db":)",
                            Snapshot(ctx, dir), "}"));
    RunLineWritten(ctx, dir);
  }
}

void TraceRecorder::ShutdownBegin(Context &ctx) {
  Enter("ShutdownBegin");
  for (auto &[dir, state] : dirs_) {
    if (!state.dead) Emit(ctx, dir, nullptr, "shutdown");
  }
  After(ctx);
}

void TraceRecorder::Checkpointed(Context &ctx) {
  Enter("Checkpointed");
  for (auto &[dir, state] : dirs_) {
    if (!state.dead) Emit(ctx, dir, nullptr, "checkpoint");
  }
  After(ctx);
}

void TraceRecorder::CleanShutdownRecorded(Context &ctx) {
  Enter("CleanShutdownRecorded");
  for (auto &[dir, state] : dirs_) {
    if (!state.dead) Emit(ctx, dir, nullptr, "clean");
  }
  After(ctx);
}

void TraceRecorder::BackingStopped(Context &ctx, uint32_t flag) {
  Enter("BackingStopped");
  // The flag by its name in Trace.tla's T_BackingStop (BackingStop(flag));
  // a stop succeeds with no other (the backing filesystem refuses one).
  std::string_view name = "nologflush";
  if (flag == kShutdownDefault) name = "default";
  if (flag == kShutdownLogflush) name = "logflush";
  for (auto &[dir, state] : dirs_) {
    if (!state.dead) {
      Emit(ctx, dir, nullptr, "backing_stop",
           absl::StrCat(",\"flag\":", JsonStr(name)));
    }
  }
  After(ctx);
}

// --- Steps the model does not have -------------------------------------------

void TraceRecorder::OutOfBandChange(Context &ctx, Ino id) {
  Enter("OutOfBandChange");
  // ReconcileAttrs committed its WriteAttrs of `id` just before this: the
  // identity model's Refresh, like a fill's (the btime note's section
  // 3.5); only for a nodeid whose identity trace has begun.
  if (IdentWritten(id)) IdentLine(ctx, id, "OutOfBandChange", "refresh");
  if (Traced(id)) Cut(ctx, id, "out-of-band: an out-of-band change");
  After(ctx);
}

void TraceRecorder::InodeForgetting(Context &ctx, Ino id) {
  Enter("InodeForgetting");
  // The present rows pointing at it, which its deletion makes unknown
  // (schema.sql's inodes_delete_unknowns).
  absl::StatusOr<sqlite3::Statement *> stmt = ctx.db.Prepared(
      "SELECT parent, name FROM dentries WHERE inode = ? AND state = "
      "'present'");
  CHECK_OK(stmt.status());
  CHECK_OK((*stmt)->Bind(1, id));
  CHECK_OK((*stmt)->ForEachRow([&](sqlite3::Statement &row) {
    forgotten_[row.Column<int64_t>(0)].insert(row.Column<std::string>(1));
    return absl::OkStatus();
  }));
}

void TraceRecorder::InodeForgotten(Context &ctx, Ino id) {
  // Its identity trace's row is gone (ident.tla: an unlink's phase 3, an
  // invalidation by a probe of a recycled inode number, ForgetStale).
  if (IdentWritten(id)) IdentLine(ctx, id, "InodeForgotten", "gone");
  Enter("InodeForgotten");
  // Its own trace ends ("gone"), and the directories that named it are cut
  // if that is all that changed (After), once its transaction committed.
  After(ctx);
}

// --- Files (formal/reval.tla) ---------------------------------------------

namespace {

// An open's access mode, as reval.tla's Modes spell it.
const char *ModeOf(int flags) {
  if ((flags & O_ACCMODE) == O_RDONLY) return "r";
  return (flags & O_APPEND) != 0 ? "wa" : "w";
}

std::string FdJson(const SharedFd &fd) {
  using WriteFd = SharedFd::WriteFd;
  const char *sfd = fd.held ? "ro" : "none";
  const char *wfd = fd.write_fd == WriteFd::kNone    ? "none"
                    : fd.write_fd == WriteFd::kPlain ? "plain"
                                                     : "append";
  return absl::StrCat("{\"sfd\":", JsonStr(sfd), ",\"wfd\":", JsonStr(wfd),
                      ",\"refs\":", fd.refs, ",\"wrefs\":", fd.writable_refs,
                      "}");
}

}  // namespace

bool TraceRecorder::FileTraced(Ino id) const {
  auto it = files_.find(id);
  return it != files_.end() && !it->second.dead;
}

void TraceRecorder::FileLine(Ino id, std::string_view ev,
                             std::string_view fields) {
  WriteLine(absl::StrCat("DCFS-REVAL ", trace_, " ", id,
                         " {\"i\":", ++file_line_, ",\"c\":", JsonStr(cause_),
                         ",\"ev\":", JsonStr(ev), fields, "}\n"));
}

void TraceRecorder::FileCut(Ino id, std::string_view why) {
  FileLine(id, "cut",
           absl::StrCat(",\"why\":", JsonStr(why),
                        ",\"path\":", JsonStr(files_[id].path)));
  files_[id].dead = true;
}

void TraceRecorder::FileOpened(Context &ctx, Ino id, int flags, bool shared,
                               const absl::Status &status,
                               const SharedFd &after) {
  Enter("FileOpened");
  // An open stopped at its interruption point (EINTR) opened nothing.
  if (ErrnoOf(status) == EINTR) {
    After(ctx);
    return;
  }
  if (files_enabled_ && !files_.contains(id) && !shared) {
    // A file's trace begins with no open of it outstanding (the model's
    // Init: no shared fd, no handle); one first seen shared is not traced.
    files_.emplace(id, FileTrace{.path = PathOf(ctx, id)});
    FileLine(id, "begin");
  }
  if (FileTraced(id)) {
    const int err = ErrnoOf(status);
    // The model's opens fail only with the backing file's flags (EPERM);
    // the kernel's own refusal (EACCES, default_permissions) never reaches
    // dcfs.
    if (err != 0 && err != EPERM) {
      FileCut(id, absl::StrCat("failed: the open failed: ", status.ToString()));
    } else {
      FileLine(id, "open",
               absl::StrCat(",\"mode\":", JsonStr(ModeOf(flags)),
                            ",\"shared\":", Bool(shared), ",\"errno\":", err,
                            ",\"fd\":", FdJson(after)));
    }
  }
  After(ctx);
}

void TraceRecorder::FileReleased(Context &ctx, Ino id, bool writable,
                                 const SharedFd &after) {
  Enter("FileReleased");
  if (FileTraced(id)) {
    FileLine(id, "release",
             absl::StrCat(",\"writable\":", Bool(writable),
                          ",\"fd\":", FdJson(after)));
  }
  After(ctx);
}

// --- Interrupts -------------------------------------------------------------

void TraceRecorder::Interrupted(Context &ctx) {
  Enter("Interrupted");
  // Every directory request the innermost FUSE request (and the frames
  // inside it) is: the model's Interrupt of each. Not one whose model
  // request has replied already (a READDIR's ".." or a READDIRPLUS entry's
  // refresh, after its listing was served): the code then replies the
  // entries built so far, a shorter listing of the model's reply.
  for (auto &frame : std::views::reverse(frames_)) {
    for (auto &[dir, req] : frame.reqs) {
      if (!Traced(dir) || !req.arrived || req.interrupted || req.terminal) {
        continue;
      }
      req.interrupted = true;
      if (const Dir &state = dirs_.at(dir);
          state.reading && state.read_slot == req.slot) {
        // Amid a population. Before a batch of probes: it commits what it
        // has, and its line is written then (PopulateCommitted). Amid its
        // reads: nothing follows but the reply (Close).
      } else if (req.begun && !req.syscall_seen) {
        // Between its phase 1 and its syscall: the interrupt is visible
        // from here on (step 22.5: the model's InterruptArrives, after
        // which the interruption point's only step is Interrupt, so a
        // syscall line instead is rejected), and the act's line comes with
        // its End (MutationEnded).
        Emit(ctx, dir, &req, "interrupt_arrives");
      } else {
        Emit(ctx, dir, &req, "interrupt");
      }
    }
    if (frame.kind == Frame::Kind::kRequest) break;
  }
  After(ctx);
}

void TraceRecorder::NoteOutOfBand(Ino id) {
  cause_ = "NoteOutOfBand";
  if (FileTraced(id)) FileLine(id, "oob");
}

void TraceRecorder::FileRequestEnd(const Frame &request, int err) {
  if (!FileTraced(request.ino)) return;
  const Ino id = request.ino;
  const std::string errno_field = absl::StrCat(",\"errno\":", err);
  switch (request.op) {
    case Op::kIoctl:
      if (request.flags == FS_IOC_SETFLAGS) {
        FileLine(
            id, "setflags",
            absl::StrCat(
                errno_field,
                ",\"imm\":", Bool((request.ioctl_arg & FS_IMMUTABLE_FL) != 0),
                ",\"app\":", Bool((request.ioctl_arg & FS_APPEND_FL) != 0)));
      } else if (request.flags == FS_IOC_FSSETXATTR) {
        // Its xflags can set the immutable and append-only flags too; the
        // values are left free.
        FileLine(id, "setflags", errno_field);
      } else if (request.flags == FS_IOC_GETFLAGS) {
        FileLine(id, "getflags", errno_field);
      }
      break;
    case Op::kSetattr:
      // A change of the mode or owner: what the kernel's permission check
      // reads (the model's "mode", left free: the trace does not know the
      // caller).
      if ((request.flags & (FATTR_MODE | FATTR_UID | FATTR_GID)) != 0) {
        FileLine(id, "chmod", errno_field);
      }
      break;
    case Op::kWrite:
    case Op::kFallocate:
    case Op::kCopyFileRange:
      // What dcfs writes itself, through the file's write fd (WriteFd):
      // EBADF if it has none that can write. Other errors are not the
      // model's.
      if (err != 0 && err != EBADF) {
        FileCut(id, absl::StrCat("failed: a write failed: errno ", err));
      } else {
        FileLine(id, "write", errno_field);
      }
      break;
    case Op::kOther:
    case Op::kLookup:
    case Op::kGetattr:
    case Op::kReadlink:
    case Op::kMknod:
    case Op::kMkdir:
    case Op::kUnlink:
    case Op::kRmdir:
    case Op::kSymlink:
    case Op::kRename:
    case Op::kLink:
    case Op::kOpen:
    case Op::kRead:
    case Op::kFlush:
    case Op::kRelease:
    case Op::kFsync:
    case Op::kOpendir:
    case Op::kReaddir:
    case Op::kReaddirplus:
    case Op::kReleasedir:
    case Op::kFsyncdir:
    case Op::kStatfs:
    case Op::kSetxattr:
    case Op::kGetxattr:
    case Op::kListxattr:
    case Op::kRemovexattr:
    case Op::kAccess:
    case Op::kCreate:
    case Op::kLseek:
    case Op::kTmpfile:
    case Op::kLinkTmpfile:
    case Op::kForget:
    case Op::kBatchForget:
    case Op::kCount:
      break;
  }
}

// --- Nodeids' lifetime traces (formal/lifetime.tla) -------------------------

std::string TraceRecorder::RowJson(Context &ctx, Ino id) {
  absl::StatusOr<CachedAttr> attr = GetAttr(ctx, id);
  if (!attr.ok()) {
    CHECK(absl::IsNotFound(attr.status())) << attr.status();
    return LifeRowJson(/*row=*/false, /*nl0=*/false);
  }
  return LifeRowJson(/*row=*/true, /*nl0=*/attr->st.st_nlink == 0);
}

void TraceRecorder::LifeLine(Ino id, std::string_view cause,
                             std::string_view ev, std::string_view fields) {
  WriteLine(LifeLineText(trace_, id, ++life_line_, cause, ev, fields));
}

void TraceRecorder::LifeRunLines(Context &ctx, std::string_view cause,
                                 std::string_view ev) {
  if (!lifetimes_enabled_) return;
  absl::btree_set<Ino> ids = lives_;
  ids.insert(carried_.begin(), carried_.end());
  for (Ino id : ids) {
    LifeLine(id, cause, ev, absl::StrCat(",\"st\":{", RowJson(ctx, id), "}"));
  }
}

std::string TraceRecorder::DatabasePath(Context &ctx) {
  absl::StatusOr<sqlite3::Statement *> list = ctx.db.Prepared(
      "SELECT file FROM pragma_database_list WHERE name = 'main'");
  CHECK_OK(list.status());
  absl::StatusOr<bool> row = (*list)->Step();
  CHECK_OK(row.status());
  CHECK(*row) << "no main database";  // SQLite lists "main" always.
  std::string file = (*list)->Column<std::string>(0);
  CHECK_OK((*list)->Reset());
  // The daemon's cache database is a file ("" names an in-memory one).
  CHECK(!file.empty()) << "a daemon's cache database has no file name";
  return file;
}

std::string TraceRecorder::DatabaseTraceName(std::string_view base,
                                             std::string_view path) {
  return absl::StrCat(base, ":", SafeTraceName(path, "/"));
}

std::string TraceRecorder::RunCounterName(std::string_view path) {
  return SafeTraceName(path);
}

void TraceRecorder::StartDaemonProcess(Context &ctx,
                                       const DaemonProcess &daemon) {
  std::string path = DatabasePath(ctx);
  trace_ = DatabaseTraceName(base_trace_, path);
  // The run number: one more than the last daemon process's of this
  // database, kept in a file of run_dir named by the database. Two
  // processes of one database never start at once: the instance lock
  // (dcfs/instance_lock.h) is taken before the recorder sees a step.
  // chosen: 0700 and 0600, owner-only: test files the root daemon keeps.
  constexpr mode_t kDirMode = 0700;
  constexpr mode_t kFileMode = 0600;
  absl::Status made = BackingMkdirat(DirFd::kCwd, daemon.run_dir, kDirMode);
  CHECK(made.ok() || ErrnoOf(made) == EEXIST) << made;
  absl::StatusOr<FileDescriptor> counter = BackingOpenat(
      DirFd::kCwd, absl::StrCat(daemon.run_dir, "/", RunCounterName(path)),
      O_RDWR | O_CREAT, kFileMode);
  CHECK_OK(counter.status());
  // chosen: room for any int64_t in decimal (at most 20 digits).
  constexpr size_t kCounterBytes = 32;
  char text[kCounterBytes] = {};
  absl::StatusOr<size_t> got = BackingPread(*counter, text, sizeof(text), 0);
  CHECK_OK(got.status());
  int64_t last = 0;
  CHECK(*got == 0 || absl::SimpleAtoi(std::string_view(text, *got), &last))
      << "the run counter of " << path << " holds no number";
  run_ = last + 1;
  std::string next = absl::StrCat(run_);
  absl::StatusOr<size_t> put =
      BackingPwrite(*counter, next.data(), next.size(), 0);
  CHECK_OK(put.status());
  CHECK_EQ(*put, next.size());
  CHECK_OK(BackingFtruncate(*counter, static_cast<off_t>(next.size())));
}

std::string TraceRecorder::PathOf(Context &ctx, Ino id) {
  absl::StatusOr<sqlite3::Statement *> up = ctx.db.Prepared(
      "SELECT parent, name FROM dentries WHERE inode = ? AND state = "
      "'present' ORDER BY parent, name LIMIT 1");
  CHECK_OK(up.status());
  std::vector<std::string> names;
  // A present row's parent is a directory whose own row is further up;
  // the walk ends at the root, which no row names. Bounded by the rows: a
  // cycle cannot be (a directory has one present name, rename moves it).
  for (Ino at = id; at != kRootInode;) {
    CHECK_OK((*up)->Bind(1, at));
    absl::StatusOr<bool> row = (*up)->Step();
    CHECK_OK(row.status());
    if (!*row) {
      CHECK_OK((*up)->Reset());
      return "?";
    }
    at = (*up)->Column<int64_t>(0);
    names.push_back(EscapeBytes((*up)->Column<std::string>(1)));
    CHECK_OK((*up)->Reset());
  }
  if (names.empty()) return "/";
  std::string path;
  for (const std::string &name : std::views::reverse(names)) {
    absl::StrAppend(&path, "/", name);
  }
  return path;
}

bool TraceRecorder::LifeWritten(Ino id) const {
  return lifetimes_enabled_ && (lives_.contains(id) || carried_.contains(id));
}

bool TraceRecorder::IdentWritten(Ino id) const {
  return identities_enabled_ && (idents_.contains(id) || carried_.contains(id));
}

namespace {

// Which object a step that hands the nodeid out is for: an inode number comes
// back.
std::string GenerationJson(Context &ctx, Ino id, LifetimeStep step) {
  if (step != LifetimeStep::kLookup && step != LifetimeStep::kCreated &&
      step != LifetimeStep::kTmpfile) {
    return "";
  }
  absl::StatusOr<uint32_t> gen = GetGeneration(ctx, id);
  if (absl::IsNotFound(gen.status())) return "";
  CHECK_OK(gen.status());
  return absl::StrCat(R"(,"gen":")", *gen, "\"");
}

}  // namespace

void TraceRecorder::LifetimeChanged(Context &ctx, Ino id, LifetimeStep step,
                                    uint64_t arg, LifetimeFn after) {
  // Not Enter(): no directory's trace sees these, and the callback count
  // is the sync points' (SyncfsStarting).
  if (IsStub(id) || (!lifetimes_enabled_ && !identities_enabled_)) {
    return;
  }
  const Lifetime kept = after();
  if (identities_enabled_) IdentStep(ctx, id, step, kept);
  if (!lifetimes_enabled_) return;
  const bool creates =
      step == LifetimeStep::kCreated || step == LifetimeStep::kTmpfile;
  // A trace begins with no lookup of the nodeid counted (the model's
  // initial state); one first seen with lookups counted is not traced,
  // unless an earlier daemon process may have begun it (carried_).
  bool begins = (step == LifetimeStep::kLookup || creates) && kept.lookups == 1;
  if (!lives_.contains(id) && !begins && !LifeWritten(id)) return;
  if (!lives_.contains(id) && begins) {
    lives_.insert(id);
    // The state before the step: a created nodeid had nothing (and no
    // row); a looked-up one what it has now, less the lookup.
    Lifetime before;
    if (!creates) {
      before = kept;
      before.lookups = 0;
    }
    LifeLine(id, "LifetimeChanged", "begin",
             absl::StrCat(",\"st\":{", KeptJson(before), ",",
                          creates ? LifeRowJson(/*row=*/false, /*nl0=*/false)
                                  : RowJson(ctx, id),
                          "}"));
  }
  // Which request handed it out, for a kLookup: a LINK (the model's Link), a
  // LOOKUP of "." or ".." (by no name of the object), or by a name.
  std::string via = "lookup";
  if (const Frame *request = InnermostRequest(); request != nullptr) {
    if (request->op == Op::kLink || request->op == Op::kLinkTmpfile) {
      via = "link";
    } else if (request->op == Op::kLookup &&
               (request->name == "." || request->name == "..")) {
      via = "dot";
    }
  }
  LifeEvent event = LifeStepEvent(step, arg, via);
  LifeLine(
      id, "LifetimeChanged", event.ev,
      absl::StrCat(event.fields, GenerationJson(ctx, id, step), ",\"st\":{",
                   KeptJson(kept), ",", RowJson(ctx, id), "}"));
}

void TraceRecorder::Destroyed(Context &ctx) {
  LifeRunLines(ctx, "Destroyed", "destroy");
  IdentRunLines(ctx, "Destroyed", "destroy");
}

// --- Nodeids' identity traces (formal/ident.tla) ---------------------------

namespace {

// How a field of what a reopen reached compares with the row's: the same,
// another, or unknown (the field's known flag false on either side: not
// reported, or not read).
const char *Compare(bool known, bool equal) {
  if (!known) return "unknown";
  return equal ? "same" : "other";
}

}  // namespace

std::string TraceRecorder::IdentRowJson(Context &ctx, Ino id) {
  absl::StatusOr<CachedAttr> attr = GetAttr(ctx, id);
  CHECK(attr.ok() || absl::IsNotFound(attr.status())) << attr.status();
  if (!attr.ok()) return R"("row":false)";
  // The row's birth time as P2's decision spells it (S4: NULL unknown, a
  // stored 0,0 the epoch): the model's T_IdRefresh reads it.
  return absl::StrCat(R"("row":true,"bt":")",
                      attr->btime.has_value() ? "known" : "unknown", R"(")");
}

void TraceRecorder::IdentLine(Context &ctx, Ino id, std::string_view cause,
                              std::string_view ev, std::string_view fields,
                              std::string_view more) {
  WriteLine(absl::StrCat("DCFS-IDENT ", trace_, " ", id,
                         " {\"i\":", ++ident_line_, ",\"c\":", JsonStr(cause),
                         ",\"ev\":", JsonStr(ev), fields, ",\"st\":{",
                         IdentRowJson(ctx, id), more, "}}\n"));
}

void TraceRecorder::IdentRunLines(Context &ctx, std::string_view cause,
                                  std::string_view ev) {
  if (!identities_enabled_) return;
  absl::btree_set<Ino> ids = idents_;
  ids.insert(carried_.begin(), carried_.end());
  for (Ino id : ids) IdentLine(ctx, id, cause, ev);
}

namespace {

// Marks a nodeid that is made of an inode number, which may come back.
std::string_view DerivedJson(Ino id) {
  return IsDerivedNodeid(id) ? R"("derived":true,)" : "";
}

}  // namespace

void TraceRecorder::IdentStep(Context &ctx, Ino id, LifetimeStep step,
                              const Lifetime &kept) {
  const bool creates =
      step == LifetimeStep::kCreated || step == LifetimeStep::kTmpfile;
  const bool reply = step == LifetimeStep::kLookup || creates;
  const bool forget =
      step == LifetimeStep::kForgot || step == LifetimeStep::kForgotInBatch;
  if (!reply && !forget) return;
  // As the lifetime traces: at the reply dcfs counts first (the kernel held
  // no inode for it before), the row as it was (a created nodeid had none);
  // and on, for a nodeid an earlier daemon process may have begun.
  bool begins = reply && kept.lookups == 1;
  if (!idents_.contains(id) && !begins && !IdentWritten(id)) return;
  if (!idents_.contains(id) && begins) {
    idents_.insert(id);
    WriteLine(absl::StrCat(
        "DCFS-IDENT ", trace_, " ", id, " {\"i\":", ++ident_line_,
        R"(,"c":"LifetimeChanged","ev":"begin",)", DerivedJson(id), R"("st":{)",
        creates ? R"("row":false)" : IdentRowJson(ctx, id), "}}\n"));
  }
  const std::string lk = absl::StrCat(",\"lk\":", kept.lookups);
  if (forget) {
    IdentLine(ctx, id, "LifetimeChanged", "forget", "", lk);
    return;
  }
  // Which request handed it out (as the lifetime traces' "via").
  std::string via = step == LifetimeStep::kCreated   ? "create"
                    : step == LifetimeStep::kTmpfile ? "tmpfile"
                                                     : "lookup";
  if (const Frame *request = InnermostRequest();
      request != nullptr && step == LifetimeStep::kLookup) {
    if (request->op == Op::kLink || request->op == Op::kLinkTmpfile) {
      via = "link";
    } else if (request->op == Op::kLookup &&
               (request->name == "." || request->name == "..")) {
      via = "dot";
    }
  }
  // The generation the reply carried: the row's (EntryFor read it, and
  // nothing wrote it since). None if the row is gone (the model rejects a
  // reply without one).
  absl::StatusOr<uint32_t> gen = GetGeneration(ctx, id);
  CHECK(gen.ok() || absl::IsNotFound(gen.status())) << gen.status();
  IdentLine(ctx, id, "LifetimeChanged", "reply",
            absl::StrCat(",\"via\":", JsonStr(via), R"(,"fgen":")",
                         gen.ok() ? absl::StrCat(*gen) : "", "\""),
            lk);
}

void TraceRecorder::IdentityResolved(Context &ctx, Ino id,
                                     const IdentityCheck &check) {
  if (!IdentWritten(id)) return;
  using Outcome = IdentityCheck::Outcome;
  if (check.outcome == Outcome::kStaleHandle) {
    IdentLine(ctx, id, "IdentityResolved", "resolve",
              R"(,"outcome":"stale_handle")");
    return;
  }
  // The birth times as the flags say (P2's decision, both sides): a known
  // epoch is known, not unknown (C8), and the values are compared only
  // when both flags hold.
  bool same_btime = check.found_btime_sec == check.row_btime_sec &&
                    check.found_btime_nsec == check.row_btime_nsec;
  IdentLine(
      ctx, id, "IdentityResolved", "resolve",
      absl::StrCat(
          ",\"outcome\":",
          JsonStr(check.outcome == Outcome::kServed ? "served" : "mismatch"),
          ",\"ino\":", JsonStr(Compare(true, check.found_ino == check.row_ino)),
          ",\"gen\":",
          JsonStr(Compare(check.row_gen != 0 && check.found_gen != 0,
                          check.found_gen == check.row_gen)),
          ",\"bt\":",
          JsonStr(Compare(check.row_btime_known && check.found_btime_known,
                          same_btime))));
}

}  // namespace dcfs
