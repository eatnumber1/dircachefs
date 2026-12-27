// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Regression test for 0795d12: FuseRequest::Reply*() helpers must build
// their failure Status via bedrock::ErrnoToStatus() (which attaches the
// kErrnoTypeUrl payload GetErrnoFromStatus() needs to recover the original
// errno), not absl::ErrnoToStatus() (which carries no payload) -- so a
// caller that needs to know *why* sending a reply failed (e.g. a broken
// FUSE channel) can actually recover the specific errno from the returned
// Status, rather than just an opaque failure.
//
// A GETATTR decoded as SessionLoop decodes it is served by a FuseRequest
// whose device (a fake ReplySink) fails the reply's write with a chosen
// errno -- deterministic fault injection with no real kernel or mountpoint
// involved -- and whose caller is the header's pid, uid and gid.

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fuse.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <future>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/synchronization/notification.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/process.h"
#include "bedrock/testonly/thread_at_fsuid.h"
#include "fusewire/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/proc_dir.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// State the test's fake device and handler share.
struct FakeChannel {
  // Set by the handler below once FuseRequest::ReplyErrno() returns.
  std::optional<absl::Status> reply_status;
  // The errno the *next* write should fail with (0 means: succeed).
  int next_writev_errno = 0;
  // If set, FakeGetattr replies with ReplyFailureAndLogIfNotOk(*fail_with),
  // the way fuse_dispatch.cc's Serve() does, instead of ReplyErrno(ENOENT).
  std::optional<absl::Status> fail_with;
  // If set, FakeGetattr sends a success reply (which the channel fails with
  // next_writev_errno) and hands its status to ReplyFailureAndLogIfNotOk.
  bool reply_attr_then_fail = false;
  // The errno the GETATTR reply's writev() fails with (the default: EIO, a
  // broken channel, or none when fail_with is set, whose reply is sent).
  std::optional<int> getattr_writev_errno;
  // The status the success reply of reply_attr_then_fail returned.
  std::optional<absl::Status> sent_status;
  // How many times the request wrote to the device: each reply to the
  // GETATTR.
  int writev_calls = 0;
  // The pid, uid and gid the forged GETATTR carries.
  uint32_t request_pid = 0;
  uint32_t request_uid = 0;
  uint32_t request_gid = 0;
  // If set, FakeGetattr stores FuseRequest::Caller()'s result in `caller`.
  bool read_caller = false;
  std::optional<absl::StatusOr<Credentials>> caller;
  // If set, FakeGetattr stores it again after `between_reads`.
  bool read_caller_again = false;
  // If set, FakeGetattr stores FuseRequest::CallerHasCapFsetid()'s result
  // in `cap_fsetid`.
  bool read_cap_fsetid = false;
  std::optional<absl::StatusOr<bool>> cap_fsetid;
  // If set, FakeGetattr stores CallerHasNamespacedCapFsetidOver(0, 0)'s
  // result in `cap_fsetid_over`.
  bool read_cap_fsetid_over = false;
  std::optional<absl::StatusOr<bool>> cap_fsetid_over;
  // If set, FakeGetattr stores CallerModeCapabilitiesOver these ids in
  // `mode_capabilities`.
  std::optional<std::pair<uid_t, gid_t>> mode_capabilities_over;
  std::optional<CapabilitySet> mode_capabilities;
  // If set, FakeGetattr stores CallerIsShownWithout(it, the ids of
  // `mode_capabilities_over` or root's)'s result in `shown_without`.
  std::optional<int> read_shown_without;
  std::optional<bool> shown_without;
  // CallerIsShownWithoutAnywhere's, of the same capability.
  std::optional<bool> shown_without_anywhere;
  // If set, FakeGetattr runs it after Caller() and before
  // CallerHasCapFsetid().
  absl::AnyInvocable<void()> between_reads;
  // The daemon's /proc, through which FakeGetattr's reads go.
  ProcDir proc_dir = ProcDir::Open().value();
};

// The device's side of the replies: each write counted, and failed with
// the channel's next_writev_errno when it is set, as the kernel's write
// fails.
class FakeDevice final : public ReplySink {
 public:
  explicit FakeDevice(FakeChannel &channel) : channel_(channel) {}
  absl::Status Write(std::span<const struct iovec> /*parts*/) override {
    ++channel_.writev_calls;
    if (channel_.next_writev_errno != 0) {
      return ErrnoToStatus(channel_.next_writev_errno, "writev");
    }
    return absl::OkStatus();
  }

 private:
  FakeChannel &channel_;
};

// The handler under test: wraps the request in a real dcfs::FuseRequest,
// exactly as fuse_dispatch.cc's Serve does, and calls ReplyErrno() -- one
// representative of every Reply* method, which all write through the same
// FuseRequest::Send.
void FakeGetattr(FakeChannel *channel, FuseRequest &fr) {
  if (channel->read_caller) channel->caller = fr.Caller(channel->proc_dir);
  if (channel->between_reads) channel->between_reads();
  if (channel->read_caller_again) {
    channel->caller = fr.Caller(channel->proc_dir);
  }
  if (channel->read_cap_fsetid) {
    channel->cap_fsetid = fr.CallerHasCapFsetid(channel->proc_dir);
  }
  if (channel->read_cap_fsetid_over) {
    channel->cap_fsetid_over =
        fr.CallerHasNamespacedCapFsetidOver(channel->proc_dir, 0, 0);
  }
  if (channel->mode_capabilities_over.has_value()) {
    channel->mode_capabilities = fr.CallerModeCapabilitiesOver(
        channel->proc_dir, channel->mode_capabilities_over->first,
        channel->mode_capabilities_over->second);
  }
  if (channel->read_shown_without.has_value()) {
    auto [owner, group] =
        channel->mode_capabilities_over.value_or(std::pair<uid_t, gid_t>(0, 0));
    channel->shown_without = fr.CallerIsShownWithout(
        channel->proc_dir, *channel->read_shown_without, owner, group);
    channel->shown_without_anywhere = fr.CallerIsShownWithoutAnywhere(
        channel->proc_dir, *channel->read_shown_without);
  }
  if (channel->reply_attr_then_fail) {
    struct stat st = {};
    absl::Status sent = fr.ReplyAttr(st, absl::Seconds(1));
    channel->sent_status = sent;
    fr.ReplyFailureAndLogIfNotOk(sent);
    channel->reply_status = absl::OkStatus();
    return;
  }
  if (channel->fail_with.has_value()) {
    fr.ReplyFailureAndLogIfNotOk(*channel->fail_with);
    channel->reply_status = absl::OkStatus();
    return;
  }
  channel->reply_status = fr.ReplyErrno(ENOENT);
}

// Serves one GETATTR from the channel's caller with FakeGetattr, its
// reply's write (the only write) failing with the chosen errno (EIO, a
// broken channel, by default).
void RunGetattr(FakeChannel &channel) {
  channel.next_writev_errno = channel.getattr_writev_errno.value_or(
      channel.fail_with.has_value() ? 0 : EIO);
  // chosen: a unique; the root, which FakeGetattr ignores.
  constexpr uint64_t kUnique = 2;
  DecodedRequest request = {.header = {.opcode = FUSE_GETATTR,
                                       .unique = kUnique,
                                       .nodeid = 1,
                                       .uid = channel.request_uid,
                                       .gid = channel.request_gid,
                                       .pid = channel.request_pid},
                            .body = GetattrRequest{}};
  FakeDevice device(channel);
  FuseRequest fr(device, request);
  FakeGetattr(&channel, fr);
}

TEST(FuseRequestChannelTest, ReplyErrnoPreservesWriteFailureErrno) {
  FakeChannel channel;
  RunGetattr(channel);
  ASSERT_TRUE(channel.reply_status.has_value())
      << "FUSE_GETATTR did not reach the .getattr op handler";
  EXPECT_FALSE(channel.reply_status->ok());
  auto errno_val = GetErrnoFromStatus(*channel.reply_status);
  ASSERT_THAT(errno_val, IsOk())
      << "ReplyErrno()'s failure Status carries no errno payload: "
      << *channel.reply_status;
  EXPECT_EQ(*errno_val, EIO);
}

// Collects the log lines at ERROR and above while it lives.
class ErrorCapture : public absl::LogSink {
 public:
  ErrorCapture() { absl::AddLogSink(this); }
  ErrorCapture(const ErrorCapture &) = delete;
  ErrorCapture &operator=(const ErrorCapture &) = delete;
  ErrorCapture(ErrorCapture &&) = delete;
  ErrorCapture &operator=(ErrorCapture &&) = delete;
  ~ErrorCapture() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (entry.log_severity() >= absl::LogSeverity::kError) {
      lines.emplace_back(entry.text_message());
    }
  }
  std::vector<std::string> lines;
};

// Collects the log lines at WARNING and above while it lives.
class WarningCapture : public absl::LogSink {
 public:
  WarningCapture() { absl::AddLogSink(this); }
  WarningCapture(const WarningCapture &) = delete;
  WarningCapture &operator=(const WarningCapture &) = delete;
  WarningCapture(WarningCapture &&) = delete;
  WarningCapture &operator=(WarningCapture &&) = delete;
  ~WarningCapture() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (entry.log_severity() >= absl::LogSeverity::kWarning) {
      lines.emplace_back(entry.text_message());
    }
  }
  std::vector<std::string> lines;
};

// Step 26.14d: Caller() reads the supplementary groups of the request's pid
// (libfuse's fuse_req_getgroups: /proc/<pid>/task/<pid>/status), takes the
// ids from the header, and logs nothing when it can read them.
TEST(FuseRequestChannelTest, CallerHasTheGroupsOfTheRequestsPid) {
  // The guest's root, on the main thread, whose /proc entry
  // (/proc/<pid>/task/<pid>) is the one libfuse reads.
  std::vector<gid_t> before(64);
  ASSERT_OK_AND_ASSIGN(
      int n,
      syscalls::getgroups(static_cast<int>(before.size()), before.data()));
  before.resize(static_cast<size_t>(n));
  const gid_t mine[] = {4242, 4343};
  ASSERT_THAT(syscalls::setgroups(mine), IsOk());
  FakeChannel channel;
  channel.read_caller = true;
  channel.request_pid = static_cast<uint32_t>(syscalls::getpid());
  channel.request_uid = 1000;
  channel.request_gid = 2000;
  WarningCapture capture;
  RunGetattr(channel);
  ASSERT_THAT(syscalls::setgroups(before), IsOk());
  ASSERT_TRUE(channel.caller.has_value());
  ASSERT_THAT(*channel.caller, IsOk());
  EXPECT_EQ((*channel.caller)->uid, 1000u);
  EXPECT_EQ((*channel.caller)->gid, 2000u);
  EXPECT_THAT((*channel.caller)->groups,
              testing::UnorderedElementsAre(4242u, 4343u));
  EXPECT_THAT(capture.lines, testing::IsEmpty())
      << absl::StrJoin(capture.lines, "\n");
}

// A request with pid 0 -- the kernel sends it for a caller outside the
// daemon's pid namespace (fuse_request_init's pid_nr_ns, fs/fuse/req.c:13
// (Linux v7.3-rc7)) -- names no process, so no /proc entry is looked up for
// it: the caller is served with its ids and no groups, and the administrator
// is told (logged once per 60 s for the process, so no other test in this
// binary may send a pid-0 request that reads its caller).
TEST(FuseRequestChannelTest, CallerOfPidZeroHasNoGroupsAndIsWarnedAbout) {
  FakeChannel channel;
  channel.read_caller = true;
  channel.request_pid = 0;
  channel.request_uid = 1000;
  channel.request_gid = 2000;
  WarningCapture capture;
  RunGetattr(channel);
  ASSERT_TRUE(channel.caller.has_value());
  ASSERT_THAT(*channel.caller, IsOk());
  EXPECT_EQ((*channel.caller)->uid, 1000u);
  EXPECT_EQ((*channel.caller)->gid, 2000u);
  EXPECT_THAT((*channel.caller)->groups, testing::IsEmpty());
  EXPECT_THAT(capture.lines,
              testing::ElementsAre(testing::AllOf(
                  testing::HasSubstr("outside dcfs's pid namespace: no "
                                     "supplementary groups known"),
                  testing::Not(testing::HasSubstr("/proc")))))
      << absl::StrJoin(capture.lines, "\n");
}

// CAP_FSETID counts where /proc shows it for the request's uid in dcfs's
// user namespace: this process (root, every capability) as uid 0,
// but not as uid 1000 (a kernel caller acting with overridden credentials
// shows its own uid in /proc, not the request's).
TEST(FuseRequestChannelTest, CallerHasCapFsetidWhereProcShowsItForItsUid) {
  for (uid_t uid : {0u, 1000u}) {
    FakeChannel channel;
    channel.read_cap_fsetid = true;
    channel.request_pid = static_cast<uint32_t>(syscalls::getpid());
    channel.request_uid = uid;
    channel.request_gid = 0;
    RunGetattr(channel);
    EXPECT_THAT(channel.cap_fsetid,
                testing::Optional(absl_testing::IsOkAndHolds(uid == 0)))
        << uid;
  }
}

// A caller in dcfs's own user namespace is no namespaced holder: the
// kernel's flag has already said it lacks CAP_FSETID there. (A pid-0 request
// shares its warning with CapFsetidOfPidZeroIsNoneAndIsWarnedAbout, which
// owns it.)
TEST(FuseRequestChannelTest, ACallerInDcfssNamespaceIsNoNamespacedHolder) {
  FakeChannel channel;
  channel.read_cap_fsetid_over = true;
  channel.request_pid = static_cast<uint32_t>(syscalls::getpid());
  channel.request_uid = 0;
  channel.request_gid = 0;
  RunGetattr(channel);
  EXPECT_THAT(channel.cap_fsetid_over,
              testing::Optional(absl_testing::IsOkAndHolds(false)));
}

constexpr uid_t kMapped = 2000;
constexpr uint32_t kUnmapped = 3000;

// A process of uid kThreadFsuid in a user namespace of its own that maps the
// uids kThreadFsuid and kMapped and the gid 0, with every capability there but
// `dropped`.
class NamespacedProcess {
 public:
  explicit NamespacedProcess(CapabilitySet dropped = {}) { Start(dropped); }
  ~NamespacedProcess() {
    here_ = FileDescriptor();
    int status = -1;
    EXPECT_THAT(syscalls::waitpid(child_, &status, 0),
                absl_testing::IsOkAndHolds(child_));
    EXPECT_EQ(status, 0);
  }
  NamespacedProcess(const NamespacedProcess &) = delete;
  NamespacedProcess &operator=(const NamespacedProcess &) = delete;
  NamespacedProcess(NamespacedProcess &&) = delete;
  NamespacedProcess &operator=(NamespacedProcess &&) = delete;

  uint32_t pid() const { return static_cast<uint32_t>(child_); }

 private:
  static absl::Status Drop(CapabilitySet dropped) {
    ASSIGN_OR_RETURN(syscalls::CapabilitySets mine, syscalls::capget());
    mine.effective = CapabilitySet::FromKernel(mine.effective.ToKernel() &
                                               ~dropped.ToKernel());
    return syscalls::capset(mine);
  }

  void Start(CapabilitySet dropped) {
    ASSERT_OK_AND_ASSIGN(auto ends,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    auto &[here, there] = ends;
    ASSERT_OK_AND_ASSIGN(child_, syscalls::fork());
    if (child_ == 0) {
      char byte = 0;
      here = FileDescriptor();
      bool ok =
          syscalls::setresuid(kThreadFsuid, kThreadFsuid, kThreadFsuid).ok() &&
          syscalls::unshare(CLONE_NEWUSER).ok() && Drop(dropped).ok() &&
          BackingWrite(there, &byte, 1).ok() &&
          BackingRead(there, &byte, 1).ok();  // the end of the test
      syscalls::_exit(ok ? 0 : 1);
    }
    here_ = std::move(here);
    there = FileDescriptor();
    char byte = 0;
    ASSERT_THAT(BackingRead(here_, &byte, 1), absl_testing::IsOkAndHolds(1));
    std::string uid_map =
        absl::StrCat("0 ", kThreadFsuid, " 1\n1 ", kMapped, " 1\n");
    for (auto [file, map] :
         {std::pair<std::string_view, std::string_view>("uid_map", uid_map),
          std::pair<std::string_view, std::string_view>("gid_map",
                                                        "0 0 1\n")}) {
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor fd,
          syscalls::open(absl::StrCat("/proc/", child_, "/", file), O_WRONLY));
      ASSERT_THAT(BackingWrite(fd, map.data(), map.size()),
                  absl_testing::IsOk());
    }
  }

  FileDescriptor here_;
  pid_t child_ = -1;
};

// A chmod's capabilities in a user namespace of the caller's own: CAP_FOWNER by
// the owner's mapping alone, CAP_FSETID by the group's too.
TEST(FuseRequestChannelTest, ANamespacesModeCapabilitiesGoByTheIdsItMaps) {
  NamespacedProcess process;
  CapabilitySet fowner;
  fowner.Add(CAP_FOWNER);
  CapabilitySet both = fowner;
  both.Add(CAP_FSETID);
  for (auto [ids, want] :
       {std::pair(std::pair<uid_t, gid_t>(kMapped, 0), both),
        std::pair(std::pair<uid_t, gid_t>(kMapped, kUnmapped), fowner),
        std::pair(std::pair<uid_t, gid_t>(kUnmapped, 0), CapabilitySet())}) {
    FakeChannel channel;
    channel.mode_capabilities_over = ids;
    channel.read_shown_without = CAP_FOWNER;
    channel.request_pid = process.pid();
    channel.request_uid = kThreadFsuid;
    RunGetattr(channel);
    EXPECT_THAT(channel.shown_without, testing::Optional(!want.Has(CAP_FOWNER)))
        << ids.first << ":" << ids.second;
    EXPECT_THAT(channel.shown_without_anywhere, testing::Optional(false))
        << "held in its own namespace, whatever that maps";
    EXPECT_THAT(channel.mode_capabilities,
                testing::Optional(testing::Property(&CapabilitySet::ToKernel,
                                                    want.ToKernel())))
        << ids.first << ":" << ids.second;
  }
  // Another uid's request does not get what this one's process holds.
  FakeChannel other;
  other.mode_capabilities_over = std::pair<uid_t, gid_t>(kMapped, 0);
  other.request_pid = process.pid();
  other.request_uid = kThreadFsuid + 1;
  RunGetattr(other);
  EXPECT_THAT(other.mode_capabilities, testing::Optional(testing::Property(
                                           &CapabilitySet::ToKernel, 0)));
}

// Nor does a process get there the CAP_FOWNER that it does not hold.
TEST(FuseRequestChannelTest, ANamespacesProcessWithoutCapFownerHasNone) {
  CapabilitySet fowner;
  fowner.Add(CAP_FOWNER);
  NamespacedProcess process(fowner);
  FakeChannel channel;
  channel.mode_capabilities_over = std::pair<uid_t, gid_t>(kMapped, kUnmapped);
  channel.request_pid = process.pid();
  channel.request_uid = kThreadFsuid;
  RunGetattr(channel);
  EXPECT_THAT(channel.mode_capabilities, testing::Optional(testing::Property(
                                             &CapabilitySet::ToKernel, 0)));
}

// A thread whose effective set lacks CAP_FSETID has none, as its own uid.
TEST(FuseRequestChannelTest, CallerWithoutCapFsetidInProcHasNone) {
  ThreadAtFsuid thread(kThreadFsuid, CapFsetid::kDropped);
  FakeChannel channel;
  channel.read_cap_fsetid = true;
  channel.request_pid = static_cast<uint32_t>(thread.tid());
  channel.request_uid = kThreadFsuid;
  channel.request_gid = 0;
  RunGetattr(channel);
  EXPECT_THAT(channel.cap_fsetid,
              testing::Optional(absl_testing::IsOkAndHolds(false)));
}

// A caller is shown to be without a capability only by its own credentials that
// lack it: not by a holder's, by another uid's in its place, or by none.
TEST(FuseRequestChannelTest, OnlyItsOwnCredentialsShowACallerWithout) {
  ThreadAtFsuid thread(kThreadFsuid, CapFsetid::kDropped);
  auto mine = static_cast<uint32_t>(syscalls::getpid());
  auto its = static_cast<uint32_t>(thread.tid());
  WarningCapture capture;
  for (auto [pid, uid, want] :
       {std::tuple(its, uint32_t{kThreadFsuid}, true),
        std::tuple(its, 0U, false), std::tuple(mine, 0U, false),
        std::tuple(0U, 0U, false)}) {
    FakeChannel channel;
    channel.read_shown_without = CAP_FSETID;
    channel.request_pid = pid;
    channel.request_uid = uid;
    RunGetattr(channel);
    EXPECT_THAT(channel.shown_without, testing::Optional(want))
        << pid << " " << uid;
    EXPECT_THAT(channel.shown_without_anywhere, testing::Optional(want))
        << pid << " " << uid;
  }
  EXPECT_THAT(capture.lines, testing::IsEmpty())
      << absl::StrJoin(capture.lines, "\n");
}

// Nor where what decides it cannot be read, here of a thread that is gone
// since: the user namespace that a capability counts in, and for one that it
// does not hold, its mount table. That is said, once a minute, so of the first
// here.
TEST(FuseRequestChannelTest, ACapabilityThatCannotBeJudgedIsTakenAsHeld) {
  constexpr int kHeldByNobody = 63;  // CapEff's last bit: no capability yet
  for (int capability : {CAP_FOWNER, kHeldByNobody}) {
    std::promise<pid_t> tid;
    absl::Notification done;
    std::thread thread([&] {
      tid.set_value(syscalls::gettid());
      done.WaitForNotification();
    });
    FakeChannel channel;
    channel.read_caller = true;
    channel.read_shown_without = capability;
    pid_t caller = tid.get_future().get();
    channel.request_pid = static_cast<uint32_t>(caller);
    channel.between_reads = [&] {
      done.Notify();
      JoinUntilGone(thread, caller);
    };
    WarningCapture capture;
    RunGetattr(channel);
    EXPECT_THAT(channel.shown_without, testing::Optional(false)) << capability;
    if (capability == kHeldByNobody) continue;
    EXPECT_THAT(capture.lines,
                testing::ElementsAre(testing::HasSubstr("taken as held")))
        << absl::StrJoin(capture.lines, "\n");
  }
}

// A root caller lacks CAP_SYS_RESOURCE where its own credentials show that, not
// where another uid's do in their place.
TEST(FuseRequestChannelTest, OnlyItsOwnCredentialsShowARootWithoutTheResource) {
  for (uid_t fsuid : {uid_t{0}, kThreadFsuid}) {
    std::promise<pid_t> tid;
    absl::Notification done;
    std::thread thread([&] {
      EXPECT_THAT(syscalls::setfsuid(fsuid), IsOk());
      absl::StatusOr<syscalls::CapabilitySets> sets = syscalls::capget();
      EXPECT_THAT(sets, IsOk());
      if (sets.ok()) {
        sets->effective.Remove(CAP_SYS_RESOURCE);
        EXPECT_THAT(syscalls::capset(*sets), IsOk());
      }
      tid.set_value(syscalls::gettid());
      done.WaitForNotification();
    });
    FakeChannel channel;
    channel.read_caller = true;
    channel.request_pid = static_cast<uint32_t>(tid.get_future().get());
    RunGetattr(channel);
    done.Notify();
    thread.join();
    EXPECT_THAT(channel.caller,
                testing::Optional(absl_testing::IsOkAndHolds(testing::Field(
                    &Credentials::lacks_cap_sys_resource, fsuid == 0))))
        << fsuid;
  }
}

// It is taken as held where the user namespace it counts in cannot be read,
// here of a thread that is gone since, and that is said (once a minute).
TEST(FuseRequestChannelTest, ARootsResourceThatCannotBeJudgedIsTakenAsHeld) {
  std::promise<pid_t> tid;
  absl::Notification done;
  std::thread thread([&] {
    tid.set_value(syscalls::gettid());
    done.WaitForNotification();
  });
  pid_t caller = tid.get_future().get();
  FakeChannel channel;
  channel.read_caller = true;
  channel.read_caller_again = true;
  channel.request_pid = static_cast<uint32_t>(caller);
  channel.between_reads = [&] {
    done.Notify();
    JoinUntilGone(thread, caller);
  };
  WarningCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(channel.caller,
              testing::Optional(absl_testing::IsOkAndHolds(testing::Field(
                  &Credentials::lacks_cap_sys_resource, false))));
  EXPECT_THAT(capture.lines,
              testing::ElementsAre(testing::AllOf(
                  testing::HasSubstr("CAP_SYS_RESOURCE unverifiable"),
                  testing::HasSubstr("taken as held"))))
      << absl::StrJoin(capture.lines, "\n");
}

// A caller other than root brings the capabilities its /proc status shows
// for the request's uid (F1374), here a thread at fsuid kThreadFsuid that
// raised CAP_FSETID alone of the filesystem ones and kept the rest of this
// process's; under another uid, none.
TEST(FuseRequestChannelTest, ACallersCapabilitiesAreTheOnesProcShowsForItsUid) {
  ThreadAtFsuid thread(kThreadFsuid, CapFsetid::kRaised);
  ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets mine, syscalls::capget());
  uint64_t shown =
      (mine.effective.ToKernel() & ~kFilesystemCapabilities.ToKernel()) |
      (uint64_t{1} << CAP_FSETID);
  for (uid_t uid : {kThreadFsuid, kThreadFsuid + 1}) {
    FakeChannel channel;
    channel.read_caller = true;
    channel.request_pid = static_cast<uint32_t>(thread.tid());
    channel.request_uid = uid;
    channel.request_gid = 0;
    RunGetattr(channel);
    uint64_t want = uid == kThreadFsuid ? shown : 0;
    EXPECT_THAT(channel.caller,
                testing::Optional(absl_testing::IsOkAndHolds(testing::Field(
                    &Credentials::capabilities,
                    testing::Property(&CapabilitySet::ToKernel, want)))))
        << uid;
  }
}

// Caller and CallerHasCapFsetid answer from one read of the status file:
// a thread that drops CAP_FSETID (a nonzero fsuid) after Caller() read it
// is still the thread Caller() saw.
TEST(FuseRequestChannelTest, CallerAndCapFsetidShareOneReadOfTheStatus) {
  std::promise<pid_t> tid;
  absl::Notification drop;
  absl::Notification dropped;
  absl::Notification done;
  std::thread thread([&] {
    tid.set_value(syscalls::gettid());
    drop.WaitForNotification();
    EXPECT_THAT(syscalls::setfsuid(1000), IsOk());
    dropped.Notify();
    done.WaitForNotification();
  });
  FakeChannel channel;
  channel.read_caller = true;
  channel.read_cap_fsetid = true;
  channel.request_pid = static_cast<uint32_t>(tid.get_future().get());
  channel.between_reads = [&] {
    drop.Notify();
    dropped.WaitForNotification();
  };
  RunGetattr(channel);
  done.Notify();
  thread.join();
  EXPECT_THAT(channel.cap_fsetid,
              testing::Optional(absl_testing::IsOkAndHolds(true)));
}

// pid 0 names no process whose /proc entry could vouch for CAP_FSETID: none,
// with no lookup, and the administrator is told (once per 60 s for the
// process, so no other test in this binary may ask it of a pid-0 request).
TEST(FuseRequestChannelTest, CapFsetidOfPidZeroIsNoneAndIsWarnedAbout) {
  FakeChannel channel;
  channel.read_cap_fsetid = true;
  channel.request_pid = 0;
  channel.request_uid = 0;
  channel.request_gid = 0;
  WarningCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(channel.cap_fsetid,
              testing::Optional(absl_testing::IsOkAndHolds(false)));
  EXPECT_THAT(capture.lines,
              testing::ElementsAre(testing::AllOf(
                  testing::HasSubstr(
                      "outside dcfs's pid namespace: CAP_FSETID unverifiable"),
                  testing::Not(testing::HasSubstr("/proc")))))
      << absl::StrJoin(capture.lines, "\n");
}

// A caller that exited before dcfs read its /proc entry has none: no groups,
// no CAP_FSETID (namespaced or not), and the administrator is told of each
// (once per 60 s, so no other test in this binary may send a request of an
// exited thread). The kernel hands pids out cyclically (alloc_pid's
// idr_alloc_cyclic, kernel/pid.c:262 (Linux v7.3-rc7)), so the joined thread's
// tid names no task for the rest of the test.
TEST(FuseRequestChannelTest, ACallerThatExitedHasNoGroupsNorCapFsetid) {
  std::promise<pid_t> tid;
  std::thread thread([&] { tid.set_value(syscalls::gettid()); });
  pid_t gone = tid.get_future().get();
  JoinUntilGone(thread, gone);
  FakeChannel channel;
  channel.read_caller = true;
  channel.read_cap_fsetid = true;
  channel.read_cap_fsetid_over = true;
  channel.read_shown_without = CAP_FSETID;
  channel.request_pid = static_cast<uint32_t>(gone);
  channel.request_uid = 0;
  channel.request_gid = 0;
  WarningCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(channel.caller,
              testing::Optional(absl_testing::IsOkAndHolds(
                  testing::Field(&Credentials::groups, testing::IsEmpty()))));
  EXPECT_THAT(channel.cap_fsetid_over,
              testing::Optional(absl_testing::IsOkAndHolds(false)));
  EXPECT_THAT(channel.shown_without, testing::Optional(false));
  EXPECT_THAT(channel.shown_without_anywhere, testing::Optional(false));
  EXPECT_THAT(channel.cap_fsetid,
              testing::Optional(absl_testing::IsOkAndHolds(false)));
  EXPECT_THAT(
      capture.lines,
      testing::ElementsAre(
          testing::HasSubstr("supplementary groups unreadable (NOT_FOUND"),
          testing::HasSubstr("CAP_FSETID unverifiable (NOT_FOUND")))
      << absl::StrJoin(capture.lines, "\n");
}

// The capabilities that /proc cannot show (the caller is gone) are none, and
// the line says so, as it does for CAP_FSETID.
TEST(FuseRequestChannelTest,
     ACallerThatExitedHasNoModeCapabilitiesAndIsLogged) {
  std::promise<pid_t> tid;
  std::thread([&] { tid.set_value(syscalls::gettid()); }).join();
  FakeChannel channel;
  channel.mode_capabilities_over = std::pair<uid_t, gid_t>(1, 1);
  channel.request_pid = static_cast<uint32_t>(tid.get_future().get());
  channel.request_uid = kThreadFsuid;
  WarningCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(channel.mode_capabilities,
              testing::Optional(testing::Property(&CapabilitySet::ToKernel,
                                                  CapabilitySet().ToKernel())));
  EXPECT_THAT(
      capture.lines,
      testing::ElementsAre(testing::HasSubstr(
          "capabilities over the file's owner are unverifiable (NOT_FOUND")))
      << absl::StrJoin(capture.lines, "\n");
}

// docs/style.md 1.7: the handler that replies is the one place that logs a
// request's failure, and an errno the backing filesystem answered with
// (ENOENT from openat) is the answer, not a failure of dcfs.
TEST(FuseRequestChannelTest, ABackingErrnoIsNotLoggedAtError) {
  FakeChannel channel;
  channel.fail_with = ErrnoToStatus(ENOENT, "openat(5, \"x\")");
  ErrorCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(capture.lines, testing::IsEmpty())
      << absl::StrJoin(capture.lines, "\n");
}

// A success reply that fails (a broken channel: its write fails with EIO) is a
// failure of dcfs, logged once at ERROR with what failed, and the used request
// is not replied to a second time.
TEST(FuseRequestChannelTest, AFailedSuccessReplyIsLoggedOnceAtError) {
  FakeChannel channel;
  channel.reply_attr_then_fail = true;
  ErrorCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(capture.lines,
              testing::ElementsAre(testing::HasSubstr("(attributes)")))
      << absl::StrJoin(capture.lines, "\n");
}

// A reply the kernel no longer waits for is no failure of dcfs (F605): the
// kernel's write of a reply returns ENOENT when the connection was aborted or
// no request it read has the reply's unique id (fs/fuse/dev.c:2217 and :2258,
// Linux v6.18, `fuse_dev_do_write`; libfuse 3.18.2 passed it on silently,
// lib/fuse_lowlevel.c:247, `fuse_write_msg_dev`). The reply's status still
// carries ENOENT, is not marked as dcfs's own, and the used request is not
// replied to again (one write).
TEST(FuseRequestChannelTest,
     AReplyTheKernelNoLongerWaitsForIsNotLoggedAtError) {
  FakeChannel channel;
  channel.reply_attr_then_fail = true;
  channel.getattr_writev_errno = ENOENT;
  ErrorCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(capture.lines, testing::IsEmpty())
      << absl::StrJoin(capture.lines, "\n");
  absl::Status sent = channel.sent_status.value_or(
      absl::InternalError("the success reply was not sent"));
  EXPECT_THAT(GetErrnoFromStatus(sent), absl_testing::IsOkAndHolds(ENOENT));
  EXPECT_FALSE(ProducedByDcfs(sent));
  EXPECT_EQ(channel.writev_calls, 1);
}

// The same for the reply that carries a failure: an operation fails with the
// backing filesystem's errno (no log line of dcfs's), and the kernel no longer
// waits for the request, so the reply of the errno is not a failure of dcfs
// either (F605; fuse_dispatch.cc's Serve does this for every operation).
TEST(FuseRequestChannelTest, AFailureReplyTheKernelDroppedIsNotLoggedAtError) {
  FakeChannel channel;
  channel.fail_with = ErrnoToStatus(EACCES, "openat(5, \"x\")");
  channel.getattr_writev_errno = ENOENT;
  ErrorCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(capture.lines, testing::IsEmpty())
      << absl::StrJoin(capture.lines, "\n");
  EXPECT_EQ(channel.writev_calls, 1);
}

// A dropped reply is logged below ERROR, so that the next sighting of F605 has
// something to be caught by: why the kernel no longer waited (an aborted
// connection, a wrong id, a second reply) is not known.
TEST(FuseRequestChannelTest, ADroppedReplyIsLoggedAsAWarningNamingIt) {
  FakeChannel channel;
  channel.reply_attr_then_fail = true;
  channel.getattr_writev_errno = ENOENT;
  WarningCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(capture.lines, testing::ElementsAre(testing::AllOf(
                                 testing::HasSubstr("(attributes)"),
                                 testing::HasSubstr("kernel no longer waits"))))
      << absl::StrJoin(capture.lines, "\n");
}

// Every other errno of a failure reply stays an error of dcfs, logged once.
TEST(FuseRequestChannelTest, AFailureReplyThatFailsOtherwiseIsLoggedAtError) {
  FakeChannel channel;
  channel.fail_with = ErrnoToStatus(EACCES, "openat(5, \"x\")");
  channel.getattr_writev_errno = EIO;
  ErrorCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(
      capture.lines,
      testing::ElementsAre(testing::HasSubstr("Failed to reply with failure")))
      << absl::StrJoin(capture.lines, "\n");
}

}  // namespace
}  // namespace dcfs
