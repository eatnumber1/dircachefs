// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unit test of testutil waitexit with link-time fakes of
// pidfd_open and poll, and of testutil waitcount, which waits on inotify
// events that the test makes by writing the counters file step by step.

#include <fcntl.h>
#include <linux/prctl.h>
#include <poll.h>
#include <sched.h>
#include <sys/poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

// mkdtemp: misc-include-cleaner attributes the function to this C header.
// NOLINTNEXTLINE(modernize-deprecated-headers): the function is declared here.
#include <stdlib.h>

// SIGSTOP and SIGCONT: misc-include-cleaner attributes them to this C header.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "gtest/gtest.h"
#include "tools/base/testutil.h"

// tools/base/testutil.h declares these for C only (a char * parameter).
extern "C" int cmd_waitcount(char *const args[], int count);
extern "C" int cmd_count(char *const args[], int count);
extern "C" int cmd_waithandles(char *const args[], int count);
extern "C" int cmd_barrier(char *const args[], int count);
extern "C" int cmd_waitheld(char *const args[], int count);
extern "C" int __real_pidfd_open(pid_t pid, unsigned int flags);
extern "C" int __real_poll(struct pollfd *fds, nfds_t nfds, int timeout);

namespace {

struct PollStep {
  int rc;
  int16_t revents;
  int err;
};

bool g_fake_pidfd_open = false;
int g_pidfd_open_calls = 0;
pid_t g_last_pid = 0;
unsigned int g_last_flags = 0;
int g_fake_pidfd = -1;
int g_pidfd_open_errno = 0;

bool g_fake_poll = false;
int g_poll_calls = 0;
absl::NoDestructor<std::vector<PollStep>> g_poll_steps;

void ResetFakes() {
  g_fake_pidfd_open = false;
  g_pidfd_open_calls = 0;
  g_last_pid = 0;
  g_last_flags = 0;
  if (g_fake_pidfd != -1) {
    close(g_fake_pidfd);
    g_fake_pidfd = -1;
  }
  g_pidfd_open_errno = 0;

  g_fake_poll = false;
  g_poll_calls = 0;
  g_poll_steps->clear();
}

}  // namespace

extern "C" int __wrap_pidfd_open(pid_t pid, unsigned int flags);
extern "C" int __wrap_pidfd_open(pid_t pid, unsigned int flags) {
  if (!g_fake_pidfd_open) {
    return __real_pidfd_open(pid, flags);
  }
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "pidfd_open"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  g_pidfd_open_calls++;
  g_last_pid = pid;
  g_last_flags = flags;
  if (g_pidfd_open_errno != 0) {
    errno = g_pidfd_open_errno;
    return -1;
  }
  if (g_fake_pidfd == -1) {
    g_fake_pidfd = open("/dev/null", O_RDONLY | O_CLOEXEC);
  }
  return dup(g_fake_pidfd);
}

extern "C" int __wrap_poll(struct pollfd *absl_nullable fds, nfds_t nfds,
                           int timeout);
extern "C" int __wrap_poll(struct pollfd *fds, nfds_t nfds, int timeout) {
  if (!g_fake_poll) {
    return __real_poll(fds, nfds, timeout);
  }
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "poll"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  g_poll_calls++;
  if (g_poll_steps->empty()) {
    for (struct pollfd &entry : dcfs::SpanOf(fds, nfds)) {
      entry.revents = POLLIN;
    }
    return static_cast<int>(nfds);
  }
  PollStep step = g_poll_steps->front();
  if (g_poll_steps->size() > 1) {
    g_poll_steps->erase(g_poll_steps->begin());
  }
  if (step.rc == -1) {
    errno = step.err;
    return -1;
  }
  for (struct pollfd &entry : dcfs::SpanOf(fds, nfds)) {
    entry.revents = step.revents;
  }
  return step.rc;
}

namespace {

TEST(WaitexitTest, NotReadyPollRetriesAndReadableReturnsZero) {
  ResetFakes();
  g_fake_pidfd_open = true;
  g_fake_poll = true;
  *g_poll_steps = {
      PollStep{.rc = 0, .revents = 0, .err = 0},
      PollStep{.rc = 1, .revents = POLLIN, .err = 0},
  };

  char pid_str[] = "12345";
  char *pids[] = {pid_str};
  int rc = cmd_waitexit(pids, 1);

  EXPECT_EQ(rc, 0);
  EXPECT_EQ(g_pidfd_open_calls, 1);
  EXPECT_EQ(g_last_pid, 12345);
  EXPECT_EQ(g_last_flags, 0U);
  EXPECT_EQ(g_poll_calls, 2);

  ResetFakes();
}

TEST(WaitexitTest, ProcessAlreadyGoneReturnsZero) {
  ResetFakes();
  g_fake_pidfd_open = true;
  g_fake_poll = true;
  g_pidfd_open_errno = ESRCH;

  char pid_str[] = "99999";
  char *pids[] = {pid_str};
  int rc = cmd_waitexit(pids, 1);

  EXPECT_EQ(rc, 0);
  EXPECT_EQ(g_pidfd_open_calls, 1);
  EXPECT_EQ(g_poll_calls, 0);

  ResetFakes();
}

TEST(WaitexitTest, NotAPidReturnsTwo) {
  ResetFakes();
  g_fake_pidfd_open = true;
  g_fake_poll = true;

  char invalid_pid[] = "not-a-pid";
  char *pids[] = {invalid_pid};
  int rc = cmd_waitexit(pids, 1);

  EXPECT_EQ(rc, 2);
  EXPECT_EQ(g_pidfd_open_calls, 0);
  EXPECT_EQ(g_poll_calls, 0);

  ResetFakes();
}

TEST(WaitexitTest, PollEintrRetries) {
  ResetFakes();
  g_fake_pidfd_open = true;
  g_fake_poll = true;
  *g_poll_steps = {
      PollStep{.rc = -1, .revents = 0, .err = EINTR},
      PollStep{.rc = 1, .revents = POLLIN, .err = 0},
  };

  char pid_str[] = "12345";
  char *pids[] = {pid_str};
  int rc = cmd_waitexit(pids, 1);

  EXPECT_EQ(rc, 0);
  EXPECT_EQ(g_pidfd_open_calls, 1);
  EXPECT_EQ(g_poll_calls, 2);

  ResetFakes();
}

namespace {

// rw-r--r--: the mode open(2) gives a new file under the usual umask 022
// (0666 & ~022); chosen, as the counters file is one a user reads.
constexpr mode_t kCountersMode = 0644;
// The bytes read from a pipe at a time (chosen: any size reads the text).
constexpr size_t kPipeChunk = 256;

}  // namespace

// A waitcount in a child process, its stderr on a pipe.
class Waiter {
 public:
  // `command` is a testutil subcommand of this file's tools: waitcount, count
  // or waithandles. Its stdout is on the pipe too (Stderr()).
  explicit Waiter(const std::vector<std::string> &args,
                  int (*command)(char *const[], int) = cmd_waitcount) {
    int fds[2];
    EXPECT_EQ(pipe(fds), 0);
    pid_ = fork();
    if (pid_ == 0) {
      for (int target : {1, 2}) dup2(fds[1], target);
      close(fds[0]);
      close(fds[1]);
      std::vector<char *> argv;
      argv.reserve(args.size());
      for (const std::string &a : args) {
        argv.push_back(const_cast<char *>(a.c_str()));
      }
      int rc = command(argv.data(), static_cast<int>(argv.size()));
      EXPECT_EQ(fflush(stdout), 0);
      _exit(rc);
    }
    close(fds[1]);
    err_ = fds[0];
  }
  ~Waiter() { close(err_); }
  Waiter(const Waiter &) = delete;
  Waiter &operator=(const Waiter &) = delete;
  Waiter(Waiter &&) = delete;
  Waiter &operator=(Waiter &&) = delete;

  // Blocks until the child says it waits: its watch is in place by then.
  void AwaitWaitingLine() const {
    char c = '\0';
    std::string line;
    while (read(err_, &c, 1) == 1 && c != '\n') line += c;
    EXPECT_NE(line.find("waiting"), std::string::npos) << line;
  }
  std::string Pid() const { return absl::StrCat(pid_); }
  // True while the child has not exited, without waiting for it.
  bool Running() const { return Await(WEXITED | WNOHANG) == 0; }
  // Blocks until the child has exited, leaving it to be waited for (a
  // zombie, whose pidfd is readable).
  void AwaitEnded() const { EXPECT_EQ(Await(WEXITED), pid_); }
  // Stops the child and blocks until it is stopped: it runs no code, and
  // so reads nothing, until Continue().
  void Stop() const {
    EXPECT_TRUE(dcfs::syscalls::kill(pid_, SIGSTOP).ok());
    EXPECT_EQ(Await(WSTOPPED), pid_);
  }
  void Continue() const {
    EXPECT_TRUE(dcfs::syscalls::kill(pid_, SIGCONT).ok());
  }
  // The exit status; blocks until the child exits.
  int Exit() const {
    int status = 0;
    EXPECT_EQ(waitpid(pid_, &status, 0), pid_);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  }
  std::string Stderr() const {
    std::string text;
    char buf[kPipeChunk];
    ssize_t n = 0;
    while ((n = read(err_, buf, sizeof(buf))) > 0) {
      text.append(buf, static_cast<size_t>(n));
    }
    return text;
  }

 private:
  // waitid(2) of the child without reaping it: its pid if it changed, else 0.
  pid_t Await(int options) const {
    absl::StatusOr<dcfs::syscalls::WaitIdResult> changed =
        dcfs::syscalls::waitid(pid_, options | WNOWAIT);
    EXPECT_TRUE(changed.ok()) << changed.status();
    return changed.ok() ? changed->pid : 0;
  }
  pid_t pid_ = -1;
  int err_ = -1;
};

class WaitcountTest : public testing::Test {
 protected:
  void SetUp() override {
    char tmpl[] = "/tmp/waitcount_test.XXXXXX";
    ASSERT_NE(mkdtemp(tmpl), nullptr);
    dir_ = tmpl;
    file_ = dir_ + "/counters";
  }
  void TearDown() override {
    for (std::string_view name : {"/counters", "/before", "/holder"}) {
      unlink((dir_ + std::string(name)).c_str());
    }
    rmdir(dir_.c_str());
  }
  // Rewrites the counters file in place, as the counter does.
  void Write(const std::string &text) { WriteTo(file_, text); }
  static void WriteTo(const std::string &path, const std::string &text) {
    absl::StatusOr<dcfs::FileDescriptor> fd =
        dcfs::syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, kCountersMode);
    ASSERT_TRUE(fd.ok()) << fd.status();
    absl::StatusOr<size_t> wrote =
        dcfs::BackingWrite(*fd, text.data(), text.size());
    ASSERT_TRUE(wrote.ok()) << wrote.status();
    ASSERT_EQ(*wrote, text.size());
  }
  // A process that lives until EndHolder(): a waitcount for a counter that
  // EndHolder() sets. Ended and not yet reaped (holder.Exit()) it is a
  // zombie, whose pidfd is readable.
  std::unique_ptr<Waiter> StartHolder() {
    WriteTo(dir_ + "/holder", "ended 0\n");
    return std::make_unique<Waiter>(
        std::vector<std::string>{dir_ + "/holder", "ended==1"});
  }
  void EndHolder() { WriteTo(dir_ + "/holder", "ended 1\n"); }
  std::string dir_, file_;
};

TEST_F(WaitcountTest, AlreadyTrueReturnsAtOnce) {
  Write("request.OPEN 00000000000000000003\n");
  Waiter w({file_, "request.OPEN>=3", "request.OPEN==3"});
  EXPECT_EQ(w.Exit(), 0);
}

// The daemon writes a line for each counter from the start, so a name that a
// file with text lacks is a mistake or a broken counter, never a 0.
TEST_F(WaitcountTest, AMissingKeyIsAnErrorNotZero) {
  Write("steps 00000000000000000001\n");
  for (std::string_view pred :
       {"request.OPEN==0", "steps+request.OPEN>=1", "request.OPEN+steps>=1",
        "steps-1==request.OPEN-0", "request.OPEN-0==steps-1"}) {
    Waiter w({file_, std::string(pred)});
    EXPECT_EQ(w.Exit(), 2) << pred;
    EXPECT_EQ(w.Stderr(), "testutil: " + file_ +
                              " has no counter request.OPEN: an absent counter "
                              "is not 0\n")
        << pred;
  }
}

// Nor is a value that is no number a 0.
TEST_F(WaitcountTest, AValueThatIsNoNumberIsAnError) {
  for (std::string_view value : {"", "x", "1x"}) {
    Write(absl::StrCat("steps 1\nrequest.OPEN ", value, "\n"));
    Waiter w({file_, "steps+request.OPEN>=0"});
    EXPECT_EQ(w.Exit(), 2) << value;
    EXPECT_EQ(w.Stderr(), "testutil: " + file_ +
                              " has no number for the counter request.OPEN\n")
        << value;
  }
  // Cut short, perhaps within the number.
  Write("request.OPEN 1");
  Waiter w({file_, "request.OPEN>=0"});
  EXPECT_EQ(w.Exit(), 2);
}

// A daemon that counts has its file before it serves, so with no file there is
// nobody to wait for: a daemon that writes none (large guest tests boot such a
// one) would be waited for until the test's time is up.
TEST_F(WaitcountTest, NoFileIsAnErrorNotAWait) {
  auto daemon = StartHolder();
  for (const std::vector<std::string> &args :
       {std::vector<std::string>{file_, "lookup_nodes==0"},
        {file_, "lookup_nodes==0", "--", daemon->Pid()}}) {
    Waiter w(args);
    EXPECT_EQ(w.Exit(), 2);
    EXPECT_EQ(w.Stderr(), "testutil: no counters in " + file_ + "\n");
  }
  EndHolder();
  EXPECT_EQ(daemon->Exit(), 0);
}

// A file rewritten in place is empty for a moment.
TEST_F(WaitcountTest, AnEmptyFileIsWaitedForAlsoWhenTheCountIsZero) {
  Write("");
  Waiter w({file_, "lookup_nodes==0"});
  w.AwaitWaitingLine();
  EXPECT_TRUE(w.Running());
  Write("lookup_nodes 0\n");
  EXPECT_EQ(w.Exit(), 0);
}

TEST_F(WaitcountTest, AWatchedPidEndingWithAnEmptyFileNamesTheFile) {
  Write("");
  auto holder = StartHolder();
  Waiter w({file_, "lookup_nodes==0", "--", holder->Pid()});
  w.AwaitWaitingLine();
  EndHolder();
  EXPECT_EQ(w.Exit(), 1);
  EXPECT_EQ(w.Stderr(), "testutil waitcount: pid " + holder->Pid() +
                            " ended before lookup_nodes==0 (no counters in " +
                            file_ + ")\n");
  EXPECT_EQ(holder->Exit(), 0);
}

TEST_F(WaitcountTest, ReturnsOnlyAfterTheSatisfyingWrite) {
  Write("request.OPEN 00000000000000000001\n");
  Waiter w({file_, "request.OPEN>=3"});
  w.AwaitWaitingLine();
  Write("request.OPEN 00000000000000000002\n");
  EXPECT_TRUE(w.Running());
  Write("request.OPEN 00000000000000000003\n");
  EXPECT_EQ(w.Exit(), 0);
}

TEST_F(WaitcountTest, ChangeToAnotherKeyDoesNotSatisfy) {
  Write("request.OPEN 00000000000000000001\n");
  Waiter w({file_, "request.OPEN>=3"});
  w.AwaitWaitingLine();
  Write(
      "request.OPEN 00000000000000000001\nrequest.READ 00000000000000000009\n");
  EXPECT_TRUE(w.Running());
  Write(
      "request.OPEN 00000000000000000004\nrequest.READ 00000000000000000009\n");
  EXPECT_EQ(w.Exit(), 0);
}

TEST_F(WaitcountTest, DifferenceForm) {
  Write(
      "ended.RELEASE 00000000000000000002\nrequest.OPEN "
      "00000000000000000005\n");
  Waiter w({file_, "ended.RELEASE-2==request.OPEN-5"});
  EXPECT_EQ(w.Exit(), 0);

  Waiter v({file_, "ended.RELEASE-2==request.OPEN-4"});
  v.AwaitWaitingLine();
  Write(
      "ended.RELEASE 00000000000000000002\nrequest.OPEN "
      "00000000000000000006\n");
  EXPECT_TRUE(v.Running());
  Write(
      "ended.RELEASE 00000000000000000004\nrequest.OPEN "
      "00000000000000000006\n");
  EXPECT_EQ(v.Exit(), 0);
}

TEST_F(WaitcountTest, FileReplacedByRename) {
  Write("request.OPEN 00000000000000000001\n");
  Waiter w({file_, "request.OPEN==2"});
  w.AwaitWaitingLine();
  std::string tmp = dir_ + "/counters.tmp";
  WriteTo(tmp, "request.OPEN 00000000000000000002\n");
  ASSERT_TRUE(dcfs::syscalls::rename(tmp, file_).ok());
  EXPECT_EQ(w.Exit(), 0);
}

TEST_F(WaitcountTest, MalformedPredicateExitsTwo) {
  for (std::string_view bad : {"request.OPEN", "request.OPEN>=x", "==3",
                               "A-1==5x", "request.OPEN<=3", "A-x==B-1"}) {
    Waiter w({file_, std::string(bad)});
    EXPECT_EQ(w.Exit(), 2) << bad;
    EXPECT_NE(w.Stderr().find("waitcount"), std::string::npos) << bad;
  }
}

TEST_F(WaitcountTest, NoPredicateExitsTwo) {
  Waiter w({file_});
  EXPECT_EQ(w.Exit(), 2);
}

// waitcount FILE PRED... -- PID...: a watched process that ends before
// every predicate holds ends the wait with a failure naming it.
TEST_F(WaitcountTest, WatchedPidEndingBeforeThePredicateFails) {
  Write("lookup_nodes 00000000000000000003\n");
  auto holder = StartHolder();
  Waiter w({file_, "lookup_nodes==4", "--", holder->Pid()});
  w.AwaitWaitingLine();
  EXPECT_TRUE(w.Running());
  EndHolder();
  EXPECT_EQ(w.Exit(), 1);
  std::string err = w.Stderr();
  EXPECT_NE(err.find("pid " + holder->Pid() + " ended before lookup_nodes==4"),
            std::string::npos)
      << err;
  EXPECT_NE(err.find("(now 3)"), std::string::npos) << err;
  EXPECT_EQ(holder->Exit(), 0);
}

TEST_F(WaitcountTest, WatchedPidAlreadyGoneFails) {
  Write("lookup_nodes 00000000000000000003\n");
  auto gone = StartHolder();
  std::string pid = gone->Pid();
  EndHolder();
  EXPECT_EQ(gone->Exit(), 0);
  Waiter w({file_, "lookup_nodes==4", "--", pid});
  EXPECT_EQ(w.Exit(), 1);
  EXPECT_NE(w.Stderr().find("pid " + pid + " ended before lookup_nodes==4"),
            std::string::npos);
}

// The bytes of one message on a child's stderr: a waitcount line is far
// shorter (chosen as a page, so a whole line fits one read).
constexpr size_t kMessageBytes = 4096;

// The exit status of `pid`, reaped; -1 if it did not exit.
int ReapExitStatus(pid_t pid) {
  int status = 0;
  absl::StatusOr<pid_t> reaped = dcfs::syscalls::waitpid(pid, &status, 0);
  EXPECT_TRUE(reaped.ok()) << reaped.status();
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// A waitcount whose stderr is the child end of a SOCK_SEQPACKET socketpair:
// each write(2) of the child is one message, so a line the child writes in
// several calls reaches the reader in pieces. The reader's end is *reader;
// the child's pid is *pid.
void StartSeqpacketWaitcount(const std::vector<std::string> &args, pid_t *pid,
                             dcfs::FileDescriptor *reader) {
  absl::StatusOr<std::pair<dcfs::FileDescriptor, dcfs::FileDescriptor>> fds =
      dcfs::syscalls::socketpair(AF_UNIX, SOCK_SEQPACKET, 0);
  ASSERT_TRUE(fds.ok()) << fds.status();
  absl::StatusOr<pid_t> forked = dcfs::syscalls::fork();
  ASSERT_TRUE(forked.ok()) << forked.status();
  *pid = *forked;
  if (*pid == 0) {
    EXPECT_TRUE(dcfs::syscalls::dup2(fds->second, 2).ok());
    std::vector<char *> argv;
    argv.reserve(args.size());
    for (const std::string &a : args) {
      argv.push_back(const_cast<char *>(a.c_str()));
    }
    dcfs::syscalls::_exit(
        cmd_waitcount(argv.data(), static_cast<int>(argv.size())));
  }
  *reader = std::move(fds->first);
}

// The first message the child wrote to its stderr.
std::string FirstMessage(const dcfs::FileDescriptor &reader) {
  char buf[kMessageBytes];
  absl::StatusOr<size_t> n = dcfs::BackingRead(reader, buf, sizeof(buf));
  EXPECT_TRUE(n.ok()) << n.status();
  return n.ok() ? std::string(buf, *n) : std::string();
}

TEST_F(WaitcountTest, WaitingLineIsOneWrite) {
  Write("lookup_nodes 00000000000000000003\n");
  pid_t pid = -1;
  dcfs::FileDescriptor reader;
  StartSeqpacketWaitcount({file_, "lookup_nodes==4"}, &pid, &reader);
  EXPECT_EQ(FirstMessage(reader),
            "testutil waitcount: waiting for " + file_ + ": lookup_nodes==4\n");
  Write("lookup_nodes 00000000000000000004\n");
  EXPECT_EQ(ReapExitStatus(pid), 0);
}

TEST_F(WaitcountTest, PidEndedLineIsOneWrite) {
  Write("lookup_nodes 00000000000000000003\n");
  auto gone = StartHolder();
  std::string pid_text = gone->Pid();
  EndHolder();
  EXPECT_EQ(gone->Exit(), 0);
  pid_t pid = -1;
  dcfs::FileDescriptor reader;
  StartSeqpacketWaitcount({file_, "lookup_nodes==4", "--", pid_text}, &pid,
                          &reader);
  EXPECT_EQ(FirstMessage(reader),
            "testutil waitcount: pid " + pid_text +
                " ended before lookup_nodes==4 (now 3)\n");
  EXPECT_EQ(ReapExitStatus(pid), 1);
}

TEST_F(WaitcountTest, PredicateHoldingBeforeAPidEndsReturnsZero) {
  Write("lookup_nodes 00000000000000000003\n");
  auto holder = StartHolder();
  Waiter w({file_, "lookup_nodes==4", "--", holder->Pid()});
  w.AwaitWaitingLine();
  Write("lookup_nodes 00000000000000000004\n");
  EXPECT_EQ(w.Exit(), 0);
  EndHolder();
  EXPECT_EQ(holder->Exit(), 0);
}

TEST_F(WaitcountTest, PredicateAlreadyHoldingIgnoresAGonePid) {
  Write("lookup_nodes 00000000000000000004\n");
  auto gone = StartHolder();
  std::string pid = gone->Pid();
  EndHolder();
  EXPECT_EQ(gone->Exit(), 0);
  Waiter w({file_, "lookup_nodes==4", "--", pid});
  EXPECT_EQ(w.Exit(), 0);
}

// The pid is seen ended and the file satisfied at once: the file is read
// again after the wake, so the count that holds is the verdict.
TEST_F(WaitcountTest, PredicateHoldingWhenThePidEndsIsReadAfterTheWake) {
  Write("lookup_nodes 00000000000000000003\n");
  auto holder = StartHolder();
  Waiter w({file_, "lookup_nodes==4", "--", holder->Pid()});
  w.AwaitWaitingLine();
  w.Stop();
  Write("lookup_nodes 00000000000000000004\n");
  EndHolder();
  holder->AwaitEnded();
  w.Continue();
  EXPECT_EQ(w.Exit(), 0);
  EXPECT_EQ(holder->Exit(), 0);
}

TEST_F(WaitcountTest, NotAPidAfterTheSeparatorExitsTwo) {
  Waiter w({file_, "lookup_nodes==4", "--", "x"});
  EXPECT_EQ(w.Exit(), 2);
}

// testutil count: the value of one counter; a key or a file that is not there
// is an error, with nothing that reads as a number.
TEST_F(WaitcountTest, CountPrintsTheCounterOrFails) {
  Write("request.READ 9\nrequest.WRITE 2\n");
  Waiter present({file_, "request.READ"}, cmd_count);
  EXPECT_EQ(present.Exit(), 0);
  EXPECT_EQ(present.Stderr(), "9\n");
  Waiter missing({file_, "request.OPEN"}, cmd_count);
  EXPECT_EQ(missing.Exit(), 2);
  EXPECT_EQ(missing.Stderr(), "testutil: " + file_ +
                                  " has no counter request.OPEN: an absent "
                                  "counter is not 0\n");
  Waiter no_file({dir_ + "/none", "request.READ"}, cmd_count);
  EXPECT_EQ(no_file.Exit(), 2);
  EXPECT_EQ(no_file.Stderr(), "testutil: no counters in " + dir_ + "/none\n");
}

TEST_F(WaitcountTest, CountWithoutAKeyExitsTwo) {
  Waiter w({file_}, cmd_count);
  EXPECT_EQ(w.Exit(), 2);
}

// testutil waithandles COUNTERS BEFORE: waits until every OPEN, CREATE and
// OPENDIR that succeeded since BEFORE (ok.*) has its RELEASE and RELEASEDIR
// ended; a failed one has none.
class WaithandlesTest : public WaitcountTest {
 protected:
  void SetUp() override {
    WaitcountTest::SetUp();
    before_ = dir_ + "/before";
  }
  // `text` and a 0 line for each other counter that waithandles reads, as the
  // daemon's file has one for every counter from the start.
  static std::string Daemon(std::string text) {
    for (std::string_view name :
         {"ok.OPEN", "ok.CREATE", "ok.TMPFILE", "ok.OPENDIR", "ended.RELEASE",
          "ended.RELEASEDIR", "lookup_nodes", "work_left"}) {
      if (!absl::StrContains(absl::StrCat("\n", text),
                             absl::StrCat("\n", name, " "))) {
        absl::StrAppend(&text, name, " 0\n");
      }
    }
    return text;
  }
  void WriteBefore(const std::string &text) {
    std::string keep = file_;
    file_ = before_;
    Write(text);
    file_ = keep;
  }
  std::string before_;
};

TEST_F(WaithandlesTest, ComparesTheChangeSinceBefore) {
  WriteBefore(
      "ok.OPEN 5\nok.CREATE 0\nok.TMPFILE 0\nended.RELEASE 3\nok.OPENDIR 2\n"
      "ended.RELEASEDIR 1\n");
  Write(
      "ok.OPEN 7\nok.CREATE 0\nok.TMPFILE 0\nended.RELEASE 5\nok.OPENDIR 3\n"
      "ended.RELEASEDIR 2\nwork_left 0\n");
  Waiter w({file_, before_}, cmd_waithandles);
  EXPECT_EQ(w.Exit(), 0);
}

TEST_F(WaithandlesTest, EndsOnlyWhenBothPairsAreSettled) {
  WriteBefore(
      "ok.OPEN 1\nok.CREATE 0\nok.TMPFILE 0\nended.RELEASE 0\nok.OPENDIR 0\n"
      "ended.RELEASEDIR 0\n");
  Write(
      "ok.OPEN 3\nok.CREATE 0\nok.TMPFILE 0\nended.RELEASE 0\nok.OPENDIR 1\n"
      "ended.RELEASEDIR 0\nwork_left 0\n");
  Waiter w({file_, before_}, cmd_waithandles);
  w.AwaitWaitingLine();
  Write(
      "ok.OPEN 3\nok.CREATE 0\nok.TMPFILE 0\nended.RELEASE 2\nok.OPENDIR 1\n"
      "ended.RELEASEDIR 0\nwork_left 0\n");
  EXPECT_TRUE(w.Running());
  Write(
      "ok.OPEN 3\nok.CREATE 0\nok.TMPFILE 0\nended.RELEASE 2\nok.OPENDIR 1\n"
      "ended.RELEASEDIR 1\nwork_left 0\n");
  EXPECT_EQ(w.Exit(), 0);
}

// BEFORE is an earlier copy of the counters, or /dev/null for "since the
// daemon started"; a copy that is not there, or lacks a name, is an error.
TEST_F(WaithandlesTest, BeforeIsACopyOrDevNullNeverAnAbsentFile) {
  Write(
      "ok.OPEN 2\nok.CREATE 0\nok.TMPFILE 0\nended.RELEASE 2\nok.OPENDIR 1\n"
      "ended.RELEASEDIR 1\nwork_left 0\n");
  Waiter since_start({file_, "/dev/null"}, cmd_waithandles);
  EXPECT_EQ(since_start.Exit(), 0);
  Waiter no_copy({file_, before_}, cmd_waithandles);
  EXPECT_EQ(no_copy.Exit(), 2);
  EXPECT_EQ(no_copy.Stderr(), "testutil: no counters in " + before_ + "\n");
  WriteBefore(
      "ok.OPEN 0\nok.CREATE 0\nok.TMPFILE 0\nended.RELEASE 0\nok.OPENDIR 0\n");
  Waiter lacking({file_, before_}, cmd_waithandles);
  EXPECT_EQ(lacking.Exit(), 2);
  EXPECT_EQ(lacking.Stderr(), "testutil: " + before_ +
                                  " has no counter ended.RELEASEDIR: an absent "
                                  "counter is not 0\n");
}

// barrier: the daemon's STATFS of the mount (here any directory) is the last
// request it has ended.
TEST_F(WaithandlesTest, BarrierWaitsForOneMoreEndedStatfs) {
  Write("ended.STATFS 4\nwork_left 0\n");
  Waiter w({file_, dir_}, cmd_barrier);
  w.AwaitWaitingLine();
  EXPECT_TRUE(w.Running());
  Write("ended.STATFS 5\nwork_left 1\n");
  EXPECT_TRUE(w.Running());
  Write("ended.STATFS 5\nwork_left 0\n");
  EXPECT_EQ(w.Exit(), 0);
}

TEST_F(WaithandlesTest, BarrierNeedsTheCountersFileAndItsStatfs) {
  Waiter no_file({file_, dir_}, cmd_barrier);
  EXPECT_EQ(no_file.Exit(), 2);
  EXPECT_EQ(no_file.Stderr(), "testutil: no counters in " + file_ + "\n");
  Write("work_left 0\n");
  Waiter lacking({file_, dir_}, cmd_barrier);
  EXPECT_EQ(lacking.Exit(), 2);
}

TEST_F(WaithandlesTest, BarrierFailsWhenTheWatchedPidEndsFirst) {
  Write("ended.STATFS 4\nwork_left 0\n");
  auto daemon = StartHolder();
  Waiter w({file_, dir_, "--", daemon->Pid()}, cmd_barrier);
  w.AwaitWaitingLine();
  EndHolder();
  EXPECT_EQ(w.Exit(), 1);
  EXPECT_EQ(daemon->Exit(), 0);
}

// waitheld DAEMON DIR CLIENT, here with this process as the daemon, which no
// freeze holds (by a real freeze: fault_power_test). It waits for as long as
// the client runs, and no longer.
TEST_F(WaithandlesTest, WaitheldFailsOnceTheClientHasEnded) {
  auto client = StartHolder();
  std::string daemon = absl::StrCat(dcfs::syscalls::getpid());
  Waiter w({daemon, dir_, client->Pid()}, cmd_waitheld);
  EXPECT_TRUE(w.Running());
  EndHolder();
  EXPECT_EQ(w.Exit(), 1);
  EXPECT_EQ(client->Exit(), 0);
  Waiter gone({daemon, dir_, client->Pid()}, cmd_waitheld);
  EXPECT_EQ(gone.Exit(), 1);
}

TEST_F(WaithandlesTest, WaitheldFailsOnceTheDaemonHasEnded) {
  auto daemon = StartHolder();
  std::string client = absl::StrCat(dcfs::syscalls::getpid());
  Waiter w({daemon->Pid(), dir_, client}, cmd_waitheld);
  EXPECT_TRUE(w.Running());
  EndHolder();
  EXPECT_EQ(w.Exit(), 1);
  EXPECT_EQ(daemon->Exit(), 0);
}

TEST_F(WaithandlesTest, WaitheldFailsForADaemonThatIsGone) {
  auto daemon = StartHolder();
  EndHolder();
  EXPECT_EQ(daemon->Exit(), 0);
  std::string client = absl::StrCat(dcfs::syscalls::getpid());
  Waiter w({daemon->Pid(), dir_, client}, cmd_waitheld);
  EXPECT_EQ(w.Exit(), 1);
  EXPECT_NE(w.Stderr().find("the daemon " + daemon->Pid() + " ended"),
            std::string::npos);
}

// The daemon ends after the poll that saw it alive: the look at it finds no
// /proc entry, and the next poll says that it ended.
TEST_F(WaithandlesTest, WaitheldLooksAtADaemonThatHasJustEnded) {
  auto daemon = StartHolder();
  EndHolder();
  EXPECT_EQ(daemon->Exit(), 0);
  std::string client = absl::StrCat(dcfs::syscalls::getpid());
  ResetFakes();
  g_fake_pidfd_open = true;
  g_fake_poll = true;
  *g_poll_steps = {
      PollStep{.rc = 0, .revents = 0, .err = 0},
      PollStep{.rc = 1, .revents = POLLIN, .err = 0},
  };
  Waiter w({daemon->Pid(), dir_, client}, cmd_waitheld);
  ResetFakes();
  EXPECT_EQ(w.Exit(), 1);
  EXPECT_NE(w.Stderr().find("the daemon " + daemon->Pid() + " ended"),
            std::string::npos);
}

TEST_F(WaithandlesTest, WaitheldPollsAgainAfterASignalAndReportsAnError) {
  std::string self = absl::StrCat(dcfs::syscalls::getpid());
  ResetFakes();
  g_fake_poll = true;
  *g_poll_steps = {
      PollStep{.rc = -1, .revents = 0, .err = EINTR},
      PollStep{.rc = -1, .revents = 0, .err = ENOMEM},
  };
  Waiter w({self, dir_, self}, cmd_waitheld);
  ResetFakes();
  EXPECT_EQ(w.Exit(), 2);
  EXPECT_NE(w.Stderr().find("ERR ENOMEM"), std::string::npos);
}

TEST_F(WaithandlesTest, WaitheldOfADirectoryThatIsNotThereExitsTwo) {
  std::string self = absl::StrCat(dcfs::syscalls::getpid());
  Waiter w({self, dir_ + "/absent", self}, cmd_waitheld);
  EXPECT_EQ(w.Exit(), 2);
}

// The daemon is a process that sleeps uninterruptibly in a call whose first
// argument is a descriptor of `dir`, or none that is open, as one that a freeze
// holds: the parent of a clone with CLONE_VFORK sleeps so until its child ends,
// and the call's first argument is its flags, a number like any other (Linux
// 7.3 kernel/fork.c, wait_for_vfork_done). The child ends with it.
TEST_F(WaithandlesTest, WaitheldTellsWhichDeviceTheDaemonSleepsOn) {
  auto start = [](const std::string &dir) {
    constexpr rlim_t kFiles = CLONE_VFORK + 1;
    absl::StatusOr<pid_t> pid = dcfs::syscalls::fork();
    if (!pid.ok() || *pid != 0) return pid;
    absl::StatusOr<dcfs::FileDescriptor> at =
        dcfs::syscalls::open(dir, O_RDONLY | O_CLOEXEC);
    bool ready = !at.ok() ||
                 (dcfs::syscalls::setrlimit(
                      RLIMIT_NOFILE, {.rlim_cur = kFiles, .rlim_max = kFiles})
                      .ok() &&
                  dcfs::syscalls::dup2(*at, CLONE_VFORK).ok());
    if (ready && syscall(SYS_clone, CLONE_VFORK, 0, 0, 0, 0) == 0) {
      dcfs::syscalls::prctl<PR_SET_PDEATHSIG>(SIGKILL).IgnoreError();
      while (true) dcfs::syscalls::pause().IgnoreError();
    }
    dcfs::syscalls::_exit(1);
  };
  auto end = [](pid_t pid) {
    EXPECT_TRUE(dcfs::syscalls::kill(pid, SIGKILL).ok());
    EXPECT_TRUE(dcfs::syscalls::waitpid(pid, nullptr, 0).ok());
  };
  absl::StatusOr<pid_t> held = start(dir_);
  ASSERT_TRUE(held.ok()) << held.status();
  // The client lives: waitheld looks until the daemon sleeps there.
  std::string self = absl::StrCat(dcfs::syscalls::getpid());
  Waiter on({absl::StrCat(*held), dir_, self}, cmd_waitheld);
  EXPECT_EQ(on.Exit(), 0);
  EXPECT_NE(on.Stderr().find(absl::StrCat("fd -> ", dir_)), std::string::npos);
  // It sleeps there still, and /proc is another device.
  auto client = StartHolder();
  EndHolder();
  EXPECT_EQ(client->Exit(), 0);
  Waiter elsewhere({absl::StrCat(*held), "/proc", client->Pid()}, cmd_waitheld);
  EXPECT_EQ(elsewhere.Exit(), 1);
  EXPECT_NE(elsewhere.Stderr().find("is not held: D "), std::string::npos);
  end(*held);
  // One whose call has no open descriptor there, looked at until it sleeps.
  absl::StatusOr<pid_t> nowhere = start(dir_ + "/absent");
  ASSERT_TRUE(nowhere.ok()) << nowhere.status();
  std::string said;
  while (!absl::StrContains(said, "is not held: D ")) {
    Waiter none({absl::StrCat(*nowhere), dir_, client->Pid()}, cmd_waitheld);
    ASSERT_EQ(none.Exit(), 1);
    said = none.Stderr();
    ASSERT_NE(said.find("is not held: "), std::string::npos) << said;
  }
  EXPECT_NE(said.find("fd -> \n"), std::string::npos) << said;
  end(*nowhere);
}

TEST_F(WaithandlesTest, WaitheldWithoutAClientExitsTwo) {
  Waiter w({"1", dir_}, cmd_waitheld);
  EXPECT_EQ(w.Exit(), 2);
}

TEST_F(WaithandlesTest, BarrierWithoutADirectoryExitsTwo) {
  Waiter w({file_}, cmd_barrier);
  EXPECT_EQ(w.Exit(), 2);
}

TEST_F(WaithandlesTest, BarrierWhoseStatfsFailsExitsOne) {
  Write("ended.STATFS 4\nwork_left 0\n");
  Waiter w({file_, dir_ + "/none"}, cmd_barrier);
  EXPECT_EQ(w.Exit(), 1);
}

TEST_F(WaithandlesTest, BarrierWithAThirdWordOtherThanPidsExitsTwo) {
  Waiter w({file_, dir_, "x"}, cmd_barrier);
  EXPECT_EQ(w.Exit(), 2);
}

TEST_F(WaithandlesTest, WatchedPidEndingBeforeTheHandlesSettleFails) {
  WriteBefore(Daemon("ok.OPEN 1\n"));
  Write(Daemon("ok.OPEN 3\nended.RELEASE 0\n"));
  auto daemon = StartHolder();
  Waiter w({file_, before_, "--", daemon->Pid()}, cmd_waithandles);
  w.AwaitWaitingLine();
  EXPECT_TRUE(w.Running());
  EndHolder();
  EXPECT_EQ(w.Exit(), 1);
  EXPECT_NE(w.Stderr().find("pid " + daemon->Pid() + " ended before "),
            std::string::npos);
  EXPECT_EQ(daemon->Exit(), 0);
}

TEST_F(WaithandlesTest, WatchedPidAndNodesSettleBeforeThePidEnds) {
  WriteBefore(Daemon("ok.OPEN 1\n"));
  Write(Daemon("ok.OPEN 3\nended.RELEASE 0\nlookup_nodes 5\n"));
  auto daemon = StartHolder();
  Waiter w({file_, before_, "2", "--", daemon->Pid()}, cmd_waithandles);
  w.AwaitWaitingLine();
  Write(Daemon("ok.OPEN 3\nended.RELEASE 2\nlookup_nodes 2\n"));
  EXPECT_EQ(w.Exit(), 0);
  EndHolder();
  EXPECT_EQ(daemon->Exit(), 0);
}

TEST_F(WaithandlesTest, ACreateGetsARelease) {
  WriteBefore(Daemon("ok.OPEN 1\nok.CREATE 1\nended.RELEASE 2\n"));
  Write(
      Daemon("ok.OPEN 2\nok.CREATE 3\nended.RELEASE 4\n"
             "ok.OPENDIR 0\nended.RELEASEDIR 0\n"));
  Waiter w({file_, before_}, cmd_waithandles);
  w.AwaitWaitingLine();
  // Three handles since BEFORE (one OPEN, two CREATEs), two released.
  EXPECT_TRUE(w.Running());
  Write(
      Daemon("ok.OPEN 2\nok.CREATE 3\nended.RELEASE 5\n"
             "ok.OPENDIR 0\nended.RELEASEDIR 0\n"));
  EXPECT_EQ(w.Exit(), 0);
}

// An unnamed file (O_TMPFILE) is opened by its TMPFILE.
TEST_F(WaithandlesTest, ATmpfileGetsARelease) {
  WriteBefore(Daemon("ok.OPEN 1\nok.TMPFILE 1\nended.RELEASE 2\n"));
  Write(Daemon("ok.OPEN 2\nok.TMPFILE 2\nended.RELEASE 3\n"));
  Waiter w({file_, before_}, cmd_waithandles);
  w.AwaitWaitingLine();
  EXPECT_TRUE(w.Running());
  Write(Daemon("ok.OPEN 2\nok.TMPFILE 2\nended.RELEASE 4\n"));
  EXPECT_EQ(w.Exit(), 0);
}

TEST_F(WaithandlesTest, AFailedOpenHasNoReleaseToWaitFor) {
  WriteBefore(Daemon("request.OPEN 0\nok.OPEN 0\n"));
  // Three OPENs replied, one of them with an error: two get a RELEASE.
  Write(Daemon("request.OPEN 3\nok.OPEN 2\nended.RELEASE 1\n"));
  Waiter w({file_, before_}, cmd_waithandles);
  w.AwaitWaitingLine();
  EXPECT_TRUE(w.Running());
  Write(Daemon("request.OPEN 3\nok.OPEN 2\nended.RELEASE 2\n"));
  EXPECT_EQ(w.Exit(), 0);
}

TEST_F(WaithandlesTest, AFailedOpendirHasNoReleasedirToWaitFor) {
  WriteBefore(Daemon("request.OPENDIR 0\nok.OPENDIR 0\n"));
  Write(Daemon("request.OPENDIR 2\nok.OPENDIR 1\nended.RELEASEDIR 0\n"));
  Waiter w({file_, before_}, cmd_waithandles);
  w.AwaitWaitingLine();
  EXPECT_TRUE(w.Running());
  Write(Daemon("request.OPENDIR 2\nok.OPENDIR 1\nended.RELEASEDIR 1\n"));
  EXPECT_EQ(w.Exit(), 0);
}

TEST_F(WaithandlesTest, NodesWaitsForTheLookupsToBeForgotten) {
  WriteBefore(Daemon("ok.OPEN 0\n"));
  Write(Daemon("ok.OPEN 0\nlookup_nodes 3\n"));
  Waiter w({file_, before_, "1"}, cmd_waithandles);
  w.AwaitWaitingLine();
  EXPECT_TRUE(w.Running());
  Write(Daemon("ok.OPEN 0\nlookup_nodes 1\n"));
  EXPECT_EQ(w.Exit(), 0);
}

TEST_F(WaithandlesTest, WithoutBeforeExitsTwo) {
  Waiter w({file_}, cmd_waithandles);
  EXPECT_EQ(w.Exit(), 2);
}

TEST_F(WaitcountTest, UnreadableDirectoryExitsTwo) {
  Waiter w({dir_ + "/no-such-dir/counters", "request.OPEN==0"});
  EXPECT_EQ(w.Exit(), 2);
}

}  // namespace
