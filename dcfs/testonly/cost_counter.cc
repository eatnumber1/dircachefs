// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/cost_counter.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/types/optional_ref.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "dcfs/context.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/io_counts.h"

namespace dcfs {

namespace {

// FUSE_ROOT_ID: the mount root's nodeid (fuse(4)).
constexpr Ino kRootNodeId = 1;

int64_t RootLookupsOf(const Bookkeeping &fs) {
  return static_cast<int64_t>(LookupsHeld(fs, kRootNodeId));
}

}  // namespace

void CostCounter::SqliteStep(std::string_view sql) {
  if (sql.starts_with(InvariantChecker::kSqlMarker)) return;
  steps_.fetch_add(1);
}

void CostCounter::SqliteTransaction(bool durable) {
  transactions_.fetch_add(1);
  if (durable) durable_transactions_.fetch_add(1);
}

CostCounter::Counts CostCounter::counts() const {
  Counts counts = counts_;
  counts.steps = steps_.load();
  counts.transactions = transactions_.load();
  counts.durable_transactions = durable_transactions_.load();
  return counts;
}

void CostCounter::Reset() {
  counts_ = Counts();
  steps_.store(0);
  transactions_.store(0);
  durable_transactions_.store(0);
}

void CostCounter::BackingCall(Context & /*ctx*/, std::string_view what,
                              absl::SourceLocation /*site*/) {
  // A call on a pinned root reads no disk, which is what the count measures
  // (deployment_test's warm walk lists a pinned stub).
  if (what == kPinnedRootCall) return;
  ++counts_.backing_calls;
}

void CostCounter::CacheMadeDurable(Context & /*ctx*/) {
  ++counts_.cache_durable_points;
  Write();
}

void CostCounter::DeadConnectionsGone(Context & /*ctx*/) {
  ++counts_.dead_connections_gone;
  Write();
}

void CostCounter::DaemonWorked(Context & /*ctx*/, bool work_left) {
  if (work_left == work_left_) return;
  work_left_ = work_left;
  if (publishing_ == Publishing::kEveryRequest) Write();
}

void CostCounter::CheckRequestBegin(Context & /*ctx*/, const Bookkeeping &fs,
                                    const ProtocolRequest &request) {
  op_in_request_ = std::string(OpName(request.op));
  ++counts_.requests[op_in_request_];
  in_request_ = &fs;
  if (work_left_) return;
  work_left_ = true;
  if (publishing_ == Publishing::kEveryRequest) Write();
}

void CostCounter::Replied(Context & /*ctx*/, int errnum) {
  if (errnum == 0 && in_request_ != nullptr) ++counts_.ok[op_in_request_];
  if (publishing_ == Publishing::kEveryRequest) Write();
}

void CostCounter::CheckRequestEnd(Context & /*ctx*/, const Bookkeeping &fs,
                                  const ProtocolRequest &request) {
  ++counts_.ended[std::string(OpName(request.op))];
  lookup_nodes_ = static_cast<int64_t>(fs.LookupEntries());
  root_lookups_ = RootLookupsOf(fs);
  in_request_ = nullptr;
  if (publishing_ == Publishing::kEveryRequest) Write();
}

void CostCounter::CheckRunStarted(Context & /*ctx*/) { Write(); }

void CostCounter::CheckDestroyed(Context & /*ctx*/, const Bookkeeping &fs) {
  lookup_nodes_ = static_cast<int64_t>(fs.LookupEntries());
  root_lookups_ = RootLookupsOf(fs);
  Write();
}

void CostCounter::Write() const {
  // Best effort: a failure leaves the readers the last text.
  Publish().IgnoreError();
}

absl::Status CostCounter::Publish() const {
  absl::optional_ref<const FileDescriptor> dir = Dir();
  if (!dir.has_value()) return absl::OkStatus();
  // What the counters write to publish themselves is no I/O of the daemon.
  IoCountsMute mute;
  std::string text = Text();
  // chosen: 0644 (rw for the root daemon, r for others), a test record that
  // the guests read back (testutil count and the waits).
  constexpr mode_t kCountersMode = 0644;
  ASSIGN_OR_RETURN(
      FileDescriptor temp,
      BackingOpenat(*dir, temp_name_, O_WRONLY | O_CREAT | O_TRUNC | O_NOCTTY,
                    kCountersMode));
  absl::Status published = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(size_t written,
                     BackingPwrite(temp, text.data(), text.size(), 0));
    // Short only when the cache's filesystem is full (ENOSPC, EDQUOT): a
    // partial text must never be published.
    if (written != text.size()) {
      return absl::ResourceExhaustedError("short write of the counters");
    }
    return BackingRenameat2(*dir, temp_name_, *dir, name_, 0);
  }();
  if (published.ok()) return published;
  // Best effort: the failure being returned is the one to report, and a
  // temporary left behind is replaced by the next write.
  BackingUnlinkat(*dir, temp_name_, 0).IgnoreError();
  return published;
}

int64_t CostCounter::LookupNodes() const {
  return in_request_ != nullptr
             ? static_cast<int64_t>(in_request_->LookupEntries())
             : lookup_nodes_;
}

int64_t CostCounter::RootLookups() const {
  return in_request_ != nullptr ? RootLookupsOf(*in_request_) : root_lookups_;
}

std::string CostCounter::Text() const {
  // Every opcode has its line from the start: a line that is there says
  // nothing of whether its request came. Values are plain decimals, as any
  // reader's awk or $(( )) takes them (a leading zero would be octal to the
  // shell). Each write is a whole new file, so no reader sees a stale tail.
  absl::btree_map<std::string, int64_t> requests;
  absl::btree_map<std::string, int64_t> ended;
  for (int op = 0; op < static_cast<int>(Op::kCount); ++op) {
    requests[std::string(OpName(static_cast<Op>(op)))] = 0;
    ended[std::string(OpName(static_cast<Op>(op)))] = 0;
  }
  for (const auto &[op, n] : counts_.requests) requests[op] = n;
  for (const auto &[op, n] : counts_.ended) ended[op] = n;
  absl::btree_map<std::string, int64_t> ok = ended;
  for (auto &[op, n] : ok) n = 0;
  for (const auto &[op, n] : counts_.ok) ok[op] = n;
  Counts now = counts();
  std::string text = absl::StrFormat(
      "steps %d\ntransactions %d\ndurable_transactions %d\n"
      "backing_calls %d\ncache_durable_points %d\ndead_connections_gone %d\n",
      now.steps, now.transactions, now.durable_transactions, now.backing_calls,
      now.cache_durable_points, now.dead_connections_gone);
  for (const auto &[op, n] : requests) {
    absl::StrAppendFormat(&text, "request.%s %d\n", op, n);
  }
  for (const auto &[op, n] : ended) {
    absl::StrAppendFormat(&text, "ended.%s %d\n", op, n);
  }
  for (const auto &[op, n] : ok) {
    absl::StrAppendFormat(&text, "ok.%s %d\n", op, n);
  }
  absl::StrAppend(&text, IoCountsText());
  absl::StrAppendFormat(&text, "lookup_nodes %d\n", LookupNodes());
  absl::StrAppendFormat(&text, "root_lookups %d\n", RootLookups());
  absl::StrAppendFormat(&text, "work_left %d\n", work_left_ ? 1 : 0);
  return text;
}

std::optional<int64_t> ProcessStartTicks(std::string_view stat) {
  // proc(5): "pid (comm) state ppid ...", comm may hold spaces and
  // parentheses, so the fields are counted from the last ")": state is field
  // 3 (the first after it) and starttime field 22.
  constexpr int kStarttimeAfterComm = 22 - 3;
  size_t comm_end = stat.rfind(')');
  if (comm_end == std::string_view::npos) return std::nullopt;
  std::vector<std::string_view> fields = absl::StrSplit(
      stat.substr(comm_end + 1), absl::ByAsciiWhitespace(), absl::SkipEmpty());
  int64_t ticks = 0;
  if (fields.size() <= kStarttimeAfterComm ||
      !absl::SimpleAtoi(fields[kStarttimeAfterComm], &ticks)) {
    return std::nullopt;
  }
  return ticks;
}

std::string CountersDirectory(std::string_view directory,
                              std::string_view init_root) {
  if (directory.empty()) return std::string(directory);
  if (BackingFstatat(DirFd::kCwd, directory).ok()) {
    return std::string(directory);
  }
  std::string under_init = absl::StrCat(init_root, directory);
  return BackingFstatat(DirFd::kCwd, under_init).ok() ? under_init
                                                      : std::string(directory);
}

std::string CountersFileIn(std::string_view directory, int pid,
                           int64_t start_ticks) {
  return absl::StrCat(directory, "/daemon.", pid, ".", start_ticks);
}

std::unique_ptr<CostCounter> MakeCostCounter(const std::string &path,
                                             bool named) {
  if (path.empty()) return std::make_unique<CostCounter>();
  std::string_view full(path);
  size_t slash = full.rfind('/');
  std::string_view dir =
      slash == std::string_view::npos ? "." : full.substr(0, slash + 1);
  std::string_view name =
      slash == std::string_view::npos ? full : full.substr(slash + 1);
  absl::StatusOr<FileDescriptor> opened =
      BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY | O_NOCTTY);
  if (!opened.ok() && !named) {
    LOG(WARNING) << "no cost counters: " << opened.status();
    return std::make_unique<CostCounter>();
  }
  CHECK_OK(opened) << "opening the counters file's directory " << dir;
  auto counter = std::make_unique<CostCounter>(
      *std::move(opened), name,
      named ? CostCounter::Publishing::kEveryRequest
            : CostCounter::Publishing::kDurablePoints);
  // The file exists from the start, with zero counts, whatever an earlier
  // run left; a directory we cannot write, or a path ending in '/', stops
  // a daemon whose file a test named here.
  absl::Status published = counter->Publish();
  if (!published.ok() && !named) {
    LOG(WARNING) << "no cost counters: " << published;
    return std::make_unique<CostCounter>();
  }
  CHECK_OK(published) << "writing the counters file " << path;
  return counter;
}

}  // namespace dcfs
