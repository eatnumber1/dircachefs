// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"

#include <bits/time.h>
// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/nfs4.h>
#include <linux/stat.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/mman.h>
#include <sys/types.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/log/initialize.h"
#include "absl/log/log_entry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_environment.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/hidden_names.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sync_point.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/observers.h"
#include "dcfs/testonly/own_request.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// Logging is initialized for the whole run, before any test (initializing
// per test would change what later tests print).
const bool kLogInitialized = (absl::InitializeLog(), true);

}  // namespace

int ErrnoOf(const absl::Status &status) {
  return GetErrnoFromStatus(status).value_or(0);
}

void WriteFile(const std::string &path, std::string_view contents) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC, 0644));
  if (!contents.empty()) {
    EXPECT_THAT(BackingWrite(fd, contents.data(), contents.size()),
                IsOkAndHolds(contents.size()));
  }
}

std::string ReadWholeFile(const std::string &path) {
  absl::StatusOr<std::string> contents = ReadFileToString(path);
  EXPECT_THAT(contents, IsOk()) << path;
  return contents.value_or("");
}

void AppendToFile(const std::string &path, std::string_view data) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_APPEND));
  EXPECT_THAT(BackingWrite(fd, data.data(), data.size()),
              IsOkAndHolds(data.size()));
}

uint64_t InoOf(const std::string &path) {
  absl::StatusOr<struct stat> st =
      BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW);
  EXPECT_THAT(st, IsOk()) << path;
  return st.ok() ? st->st_ino : 0;
}

absl::Status EndPoint(Context &ctx, SyncPoint &point,
                      const SyncPoint *absl_nullable unproved) {
  OwnRequest request;
  constexpr int kMostSteps = 1000;  // Chosen: more than any test has objects.
  for (int steps = 0; steps < kMostSteps; ++steps) {
    ASSIGN_OR_RETURN(bool more, point.Step(ctx, request, unproved));
    if (!more) return RecountDirty(ctx);
  }
  return InternalErrorBuilder() << "a sync point that does not end";
}

absl::Status SyncDirty(Context &ctx) {
  SyncPoint point({.mutation = ctx.dirty.seq, .atime = ctx.dirty.seq});
  RETURN_IF_ERROR(EndPoint(ctx, point));
  if (point.AwaitsProof()) {
    uint64_t was = std::exchange(ctx.dirty.proved_at, BeginFill(ctx).seq + 1);
    absl::Status ended = EndPoint(ctx, point);
    ctx.dirty.proved_at = was;
    RETURN_IF_ERROR(ended);
  }
  return point.object_failure();
}

absl::Status SyncWhole(Context &ctx) {
  OwnRequest request;
  RETURN_IF_ERROR(SyncBacking(ctx, request));
  return SyncDirty(ctx);
}

void ExpectKeptUnknown(Context &ctx, InodeId id, InodeId dir,
                       std::string_view name) {
  absl::StatusOr<CachedAttr> kept = GetAttr(ctx, id);
  EXPECT_THAT(kept, IsOkAndHolds(::testing::Field(&CachedAttr::valid, false)));
  EXPECT_THAT(CachedLookup(ctx, dir, name),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
}

absl::StatusOr<int64_t> InodeRows(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db.Prepared("SELECT COUNT(*) FROM inodes"));
  ASSIGN_OR_RETURN(bool row, stmt->Step());
  if (!row) return absl::InternalError("no row");
  const int64_t n = stmt->Column<int64_t>(0);
  RETURN_IF_ERROR(stmt->Reset());
  return n;
}

absl::Status SetImmutable(const std::string &path, bool immutable) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY));
  int flags = 0;
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags).status());
  flags = immutable ? flags | FS_IMMUTABLE_FL : flags & ~FS_IMMUTABLE_FL;
  return BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status();
}

void SetTimes(const std::string &path, int64_t atime_ago, int64_t mtime_ago) {
  ASSERT_OK_AND_ASSIGN(struct timespec now,
                       syscalls::clock_gettime(CLOCK_REALTIME));
  const struct timespec times[2] = {
      {.tv_sec = now.tv_sec - atime_ago, .tv_nsec = 0},
      {.tv_sec = now.tv_sec - mtime_ago, .tv_nsec = 0},
  };
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), path, times, AT_SYMLINK_NOFOLLOW),
              IsOk())
      << path;
}

void MakeOldFileAt(const std::string &path) {
  WriteFile(path);
  AppendToFile(path, "contents");
  SetTimes(path, kOldAtimeAgo, kOldMtimeAgo);
}

absl::Time BackingAtime(const std::string &path) {
  absl::StatusOr<struct statx> stx =
      BackingStatx(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW, STATX_ATIME);
  EXPECT_THAT(stx, IsOk()) << path;
  if (!stx.ok()) return absl::InfinitePast();
  return absl::FromUnixSeconds(stx->stx_atime.tv_sec) +
         absl::Nanoseconds(stx->stx_atime.tv_nsec);
}

void ReadBacking(const std::string &path, int flags) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), path, flags));
  char c = 0;
  ASSERT_THAT(BackingRead(fd, &c, 1), IsOkAndHolds(1)) << path;
}

Stats StatsIn(const Reply &reply) {
  // The reply's fuse_ioctl_out is before it.
  constexpr size_t kBefore = sizeof(fuse_ioctl_out);
  if (reply.payload.size() != kBefore + sizeof(Stats)) {
    ADD_FAILURE() << "a payload of " << reply.payload.size() << " bytes";
    return {};
  }
  return std::bit_cast<Stats>(Load<std::array<char, sizeof(Stats)>>(
      std::span<const char>(reply.payload).subspan(kBefore)));
}

int OpenFdCount() {
  absl::StatusOr<std::vector<std::string>> fds = ListDirectory("/proc/self/fd");
  EXPECT_THAT(fds, IsOk());
  // The listing's own descriptor is among them, as in the iterator's.
  return fds.ok() ? static_cast<int>(fds->size()) : 0;
}

absl::StatusOr<std::vector<std::string>> InDirectoryOrder(
    std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY | O_DIRECTORY));
  std::vector<std::string> names;
  constexpr size_t kBufferBytes = 32768;
  std::vector<char> buf(kBufferBytes);
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n, BackingGetdents64(dir, buf.data(), buf.size()));
    if (n == 0) return names;
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buf).first(static_cast<size_t>(n)),
        [&names](std::string_view name) { names.emplace_back(name); }));
  }
}

absl::StatusOr<std::vector<std::string>> HiddenIn(const std::string &dir) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, InDirectoryOrder(dir));
  std::erase_if(names,
                [](const std::string &name) { return !MayBeHiddenName(name); });
  return names;
}

void FailCommitsFromTheNextStatx() {
  StatxHook() = [] {
    sqlite3_commit_hook(
        HarnessDb(), [](void *) { return 1; },  // the commit rolls back
        nullptr);
  };
}

void DirCacheFSTest::SetUp() {
  // No periodic sync point in the middle of a test (a test may set
  // ctx_.writeback after this, as the kernel's settings would).
  ctx_.writeback.period = kNoPeriodInATest;
  // A start reads the clock for this; here each row's age counts from long ago.
  // (InfinitePast is further back than TimeTicks has room for.)
  ctx_.dirty.moved_at = absl::UnixEpoch();
  std::optional<std::string> tmpdir = syscalls::getenv("TEST_TMPDIR");
  if (!tmpdir.has_value()) FAIL() << "TEST_TMPDIR is not set";
  std::string templ = absl::StrCat(*tmpdir, "/dcfs_XXXXXX");
  ASSERT_OK_AND_ASSIGN(source_, syscalls::mkdtemp(templ));
}

void DirCacheFSTest::StopChecking() {
  if (db_.Get() != nullptr) Observe(ctx_, &NoProtocolEvents());
  ctx_.events = &NoProtocolEvents();
  observers_.reset();
  checker_.reset();
  HarnessDb() = nullptr;
}

void DirCacheFSTest::TearDown() {
  // The trace ends here (TearDown's DESTROY is not the test's); the
  // checks go on through it.
  if (observers_ != nullptr && recorder_ != nullptr) {
    observers_->Remove(recorder_.get());
  }
  OpenByHandleHook() = {};
  OpenByHandleFailures().clear();
  NameToHandleHook() = {};
  NameChanges().clear();
  OtherChanges().clear();
  SyncfsHook() = {};
  SyncfsFailure() = 0;
  FakeFilesystemType().reset();
  ShortGetdents() = 0;
  MostGetdents() = 0;
  NamesUnreadable() = UnreadableNames::kNone;
  GetdentsRepeats() = 0;
  FsyncFailsFor() = 0;
  FsyncFailsOnce() = false;
  PreadFailsFor().clear();
  StatvfsReadOnly() = false;
  StatvfsFailure() = 0;
  ProcessVmReadvErrno() = 0;
  NameToHandleFailure() = 0;
  FakeInodeNumbers().clear();
  NotATime() = FakeNotATime();
  StatxFailure() = 0;
  PathReopenFailure() = 0;
  ReadReopenFailure() = 0;
  FakeNfs4Acl().reset();
  Nfs4AclFailures().clear();
  RootOpenFailure() = 0;
  WriteReopenFailure() = 0;
  StatxHook() = {};
  GetxattrFailures().clear();
  GetxattrSizedHook() = {};
  ListxattrSizedHook() = {};
  Calls() = XattrCalls();
  Syncs() = SyncCalls();
  Passthrough() = FakePassthrough();
  FsIoctl() = {};
  FakeSubvolumes().clear();
  FakeAutomounts().clear();
  // TearDown's own requests (the DESTROY) are not watched.
  ctx_.kernel_cache = &NoKernelCache();
  if (se_ != nullptr) EndSession(se_);
  current_ = nullptr;
  sessions_.clear();
  dispatches_.clear();
  fs_.reset();
  StopChecking();
  // The cache database Start() made (its last close removed its WAL and
  // shared-memory files), so that the tests' databases do not fill the
  // guest's TEST_TMPDIR; best effort, as the source tree's.
  if (db_.Get() != nullptr) {
    EXPECT_THAT(db_.Close(), IsOk());
    ctx_.hidden_files.reset();
    // A close after a failure that a test made leaves the WAL.
    for (std::string_view suffix : {"", "-wal", "-shm"}) {
      RemoveAll(absl::StrCat(DbPath(), suffix));
    }
    RemoveAll(MountStatsPath());
  }
  if (!source_.empty()) RemoveAll(source_);
}

void AtLookupEnd::LookupEnd(Context & /*ctx*/,
                            const absl::Status & /*status*/) {
  if (absl::AnyInvocable<void()> run = std::exchange(run_, {}); run) run();
}

void DuringSyncOf::ObjectSyncing(Context & /*ctx*/, Ino id) {
  if (static_cast<InodeId>(id) != id_) return;
  if (absl::AnyInvocable<void()> hook = std::exchange(hook_, {})) hook();
}

void ReplaceByLink::MutationSyscall(Context &, const absl::Status &status) {
  ASSERT_THAT(status, IsOk());
  EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), name_, 0), IsOk());
  EXPECT_THAT(BackingLinkat(DirFd::Cwd(), file_, DirFd::Cwd(), name_, 0),
              IsOk());
  then_();
}

absl::Status DirCacheFSTest::CaptureSink::Write(
    std::span<const struct iovec> parts) {
  // Capture reads the parts only; it takes them as writev(2)'s
  // callback does.
  std::vector<struct iovec> copy(parts.begin(), parts.end());
  if (current_->Capture(copy.data(), static_cast<int>(copy.size())) < 0) {
    return ErrnoToStatus(errno, "the device's write");
  }
  return absl::OkStatus();
}

absl::StatusOr<size_t> DirCacheFSTest::QueueSource::Read(
    std::span<char> buffer) {
  ssize_t n = current_->ReadQueued(buffer.data(), buffer.size());
  if (n < 0) return ErrnoToStatus(errno, "the device's read");
  return static_cast<size_t>(n);
}

absl::Status DirCacheFSTest::DropWatch::DropAttributes(uint64_t ino) {
  drops.push_back(see_(static_cast<InodeId>(ino)));
  return absl::OkStatus();
}

void UniqueRecorder::RequestBegin(Context &, const ProtocolRequest &request) {
  begun.push_back(request.unique);
}

void UniqueRecorder::CheckRequestBegin(Context &, const Bookkeeping &,
                                       const ProtocolRequest &request) {
  checked.push_back(request.unique);
}

void AllLogCapture::Send(const absl::LogEntry &entry) {
  lines.emplace_back(entry.log_severity(), std::string(entry.text_message()));
}

void WarningCapture::Send(const absl::LogEntry &entry) {
  if (entry.log_severity() >= absl::LogSeverity::kWarning) {
    lines.emplace_back(entry.text_message());
  }
  if (entry.log_severity() >= absl::LogSeverity::kError) {
    errors.emplace_back(entry.text_message());
  }
}

absl::Status FakeKernelCache::DropAttributes(uint64_t ino) {
  dropped.push_back(ino);
  return result;
}

void BackingCalls::BackingCall(Context & /*ctx*/, std::string_view what,
                               absl::SourceLocation /*loc*/) {
  calls.emplace_back(what);
}

void AtBackingCall::BackingCall(Context & /*ctx*/, std::string_view what,
                                absl::SourceLocation /*loc*/) {
  if (what == what_) then_(++count_);
}

bool FakeInterrupts::Interrupted() {
  ++checkpoints;
  return at != 0 && checkpoints >= at;
}

bool FakeInterrupts::Killed() { return deadly && Interrupted(); }

void ExpectTraceIsRead(std::string_view suite, std::string_view path) {
  std::vector<std::string_view> suites =
      absl::StrSplit(DCFS_TRACED_SUITES, ',');
  EXPECT_TRUE(suite == "DirCacheFSTest" || absl::c_contains(suites, suite))
      << "no dir_cache_fs_trace_*_test runs " << suite
      << ": add it to DIR_CACHE_FS_TRACED_SUITES in dcfs/traced_suites.bzl";
  std::string_view file = path.substr(path.rfind('/') + 1);
  std::vector<std::string_view> files = absl::StrSplit(DCFS_TRACED_FILES, ',');
  EXPECT_TRUE(absl::c_contains(files, file))
      << "no dir_cache_fs_trace_*_test runs " << file << ": add its subject to "
      << "DIR_CACHE_FS_TRACED_SUBJECTS in dcfs/traced_suites.bzl";
}

std::string MkdirBody(std::string_view name) {
  struct fuse_mkdir_in in = {};
  in.mode = kDirMode;
  std::string body;
  AppendBytes(body, in);
  body.append(name);
  body.push_back('\0');
  return body;
}

std::string Nfs4AclRefusing(const std::vector<int> &refused) {
  constexpr uint32_t kRead = NFS4_ACE_READ_DATA;
  constexpr uint32_t kReadWrite =
      kRead | NFS4_ACE_WRITE_DATA | NFS4_ACE_APPEND_DATA;
  std::string list;
  auto word = [&list](uint32_t value) {
    std::array<char, sizeof(uint32_t)> bytes{};
    Store(std::span<char>(bytes), htobe32(value));
    list.append(bytes.begin(), bytes.end());
  };
  auto entry = [&](uint32_t type, std::string_view who, uint32_t rights) {
    word(type);
    word(0);
    word(rights);
    word(static_cast<uint32_t>(who.size()));
    list.append(who);
    while (list.size() % sizeof(uint32_t) != 0) list.push_back('\0');
  };
  constexpr uint32_t kEntriesOfNobody = 3;
  word(kEntriesOfNobody + static_cast<uint32_t>(refused.size()));
  entry(NFS4_ACE_ACCESS_ALLOWED_ACE_TYPE, "OWNER@", kReadWrite);
  for (int user : refused) {
    entry(NFS4_ACE_ACCESS_DENIED_ACE_TYPE, absl::StrCat(user), kRead);
  }
  entry(NFS4_ACE_ACCESS_ALLOWED_ACE_TYPE, "GROUP@", kRead);
  entry(NFS4_ACE_ACCESS_ALLOWED_ACE_TYPE, "EVERYONE@", kRead);
  return list;
}

int IoctlResult(const Reply &reply) {
  if (reply.error != 0) return reply.error;
  struct fuse_ioctl_out out = {};
  if (reply.payload.size() < sizeof(out)) return -EPROTO;
  ReadBytes(reply.payload, out);
  return out.result;
}

void CountBackingCalls::BackingCall(Context & /*ctx*/, std::string_view what,
                                    absl::SourceLocation /*site*/) {
  if (what == what_) ++count;
}

void LifetimeSteps::LifetimeChanged(Context &, Ino, LifetimeStep step,
                                    uint64_t arg, LifetimeFn) {
  steps.emplace_back(step, arg);
}

void RetryCounter::NameResolved(Context & /*ctx*/, Ino /*parent*/,
                                std::string_view name, bool /*present*/) {
  resolved.emplace_back(name);
}

void MutateWhilePopulating::PopulateStarted(Context &ctx, Ino dir) {
  AssertMayWaitForDisk();
  if (!every_time_ && std::exchange(done_, true)) return;
  absl::StatusOr<Mutation> mutation = BeginAttrChange(ctx, dir);
  ASSERT_THAT(mutation, IsOk());
  mutation->End();
}

void MutateAfterTheProbe::ResolveProbed(Context &ctx, Ino parent,
                                        std::string_view /*name*/,
                                        const NameProbe & /*probe*/) {
  AssertMayWaitForDisk();
  absl::StatusOr<Mutation> mutation = BeginAttrChange(ctx, parent);
  ASSERT_THAT(mutation, IsOk());
  mutation->End();
}

void DestroyCounter::CheckDestroying(Context & /*ctx*/,
                                     const Bookkeeping & /*book*/) {
  ++destroying;
}

bool SweepInterrupts::Interrupted() { return pending; }

bool BackingHas(const std::string &path) {
  return BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW).ok();
}

std::string LongName(int i) {
  constexpr size_t kPadding = 40;
  return absl::StrCat(std::string(kPadding, 'n'), i);
}

}  // namespace dcfs
