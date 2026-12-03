// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The client of the merge spool (spool_client.h): it writes the request to
// incoming/ID.json and waits for the answer answers/ID.json. The runner is
// faked: a thread that writes the answer with WriteFileAtomically, the way the
// real one will (plan note section 8a).

#include "tools/agents/spool_client.h"

#include <fcntl.h>
// include-cleaner looks for POLLIN in <sys/poll.h>.
// NOLINTBEGIN(modernize-deprecated-headers): poll.h / sys/poll.h defines
// POLLIN.
#include <poll.h>
#include <sys/poll.h>
// NOLINTEND(modernize-deprecated-headers)
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/atomic_file.h"
#include "tools/agents/foreman_io.h"
#include "tools/agents/spool.pb.h"
#include "tools/agents/spool_protocol.h"

namespace dcfs::spool {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// The facts of the IdSource the tests use: the id of a Submit is
// <unix ns>-<pid>-<counter>, and the tests want it exact, whatever the machine
// says.
constexpr uint64_t kUnixNanos = 1730412345123456789;
constexpr int kPid = 4242;
// The ids of the first two Submits of a client, from the constants above.
constexpr std::string_view kId = "1730412345123456789-4242-0";
constexpr std::string_view kOtherId = "1730412345123456789-4242-1";

// The largest answer the protocol takes, 64 KiB (design note section 8a).
constexpr size_t kAnswerBound = 65536;
constexpr mode_t kFileMode = 0644;
constexpr mode_t kDirMode = 0755;
// open(2) masks the mode of a created file with the process's umask (umask(2)),
// so the test that checks the mode fixes the umask and puts the old one back.
constexpr mode_t kTestUmask = 0022;
constexpr mode_t kModeBits = 07777;

// The IdSource of the tests: the constants above, whatever the machine says.
class FakeIdSource final : public IdSource {
 public:
  uint64_t UnixNanos() override { return kUnixNanos; }
  int Pid() override { return kPid; }
};

// The request the tests submit: a check of lane 1's branch b, the id unset
// (Submit stamps it).
SpoolRequest MakeRequest() {
  SpoolRequest request;
  request.set_kind("check");
  request.set_lane("1");
  request.set_branch("b");
  return request;
}

// The answer the tests write: the fields the runner would have written.
SpoolAnswer MakeAnswer(std::string_view id, std::string_view verdict,
                       std::string_view reason = "",
                       std::string_view output_tail = "") {
  SpoolAnswer answer;
  answer.set_id(id);
  answer.set_verdict(verdict);
  answer.set_reason(reason);
  answer.set_output_tail(output_tail);
  return answer;
}

class SpoolClientTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, syscalls::mkdtemp("/tmp/spool_client.XXXXXX"));
    // The spool's two directories: the client uses them but does not make
    // them, so the test does (the tests that need them missing remove them).
    ASSERT_THAT(syscalls::mkdir(absl::StrCat(root_, "/incoming"), kDirMode),
                IsOk());
    ASSERT_THAT(syscalls::mkdir(absl::StrCat(root_, "/answers"), kDirMode),
                IsOk());
  }

  void TearDown() override { testonly::RemoveAll(root_); }

  // A path under the temporary root.
  std::string Path(std::string_view name) const {
    return absl::StrCat(root_, "/", name);
  }

  // The request and the answer files, by id: incoming/ID.json, answers/ID.json.
  std::string Incoming(std::string_view id) const {
    return absl::StrCat(root_, "/incoming/", id, ".json");
  }
  std::string Answer(std::string_view id) const {
    return absl::StrCat(root_, "/answers/", id, ".json");
  }

  // The answer the runner would have written for `id`: its JSON, the file
  // answers/ID.json, the way the real runner writes it.
  absl::Status WriteAnswer(std::string_view id, std::string_view verdict,
                           std::string_view reason = "",
                           std::string_view output_tail = "") {
    ASSIGN_OR_RETURN(std::string json,
                     AnswerJson(MakeAnswer(id, verdict, reason, output_tail)));
    return agents::WriteFileAtomically(
        Path("answers"), std::string(id) + ".json", json, kFileMode);
  }

  std::string root_;
};

// Submit writes the request as incoming/ID.json, the file the runner takes:
// the id the client chose (not the one the request claimed), the mode the
// reader expects, and no temp file left behind.
TEST_F(SpoolClientTest, SubmitWritesTheRequestFile) {
  mode_t old_umask = syscalls::umask(kTestUmask);
  absl::Cleanup restore = [old_umask] { syscalls::umask(old_umask); };
  FakeIdSource ids;
  SpoolClient client(root_, ids);

  // The caller's id is not the client's: Submit stamps its own, so the file
  // the request goes to is the one the client named, whatever it claimed.
  SpoolRequest request = MakeRequest();
  request.set_id("9-9-9");

  ASSERT_THAT(client.Submit(request), IsOkAndHolds(std::string(kId)));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(Path("incoming")));
  EXPECT_THAT(names, ElementsAre(std::string(kId) + ".json"));
  // The file's contents parse back to the fields the client sent, with the
  // client's id, not the one the request claimed.
  ASSERT_OK_AND_ASSIGN(std::string json,
                       agents::ReadFileContents(Incoming(kId)));
  absl::StatusOr<SpoolRequest> parsed = ParseRequest(json);
  ASSERT_THAT(parsed, IsOk());
  EXPECT_EQ(parsed->id(), std::string(kId));
  EXPECT_EQ(parsed->kind(), "check");
  EXPECT_EQ(parsed->lane(), "1");
  EXPECT_EQ(parsed->branch(), "b");
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(Incoming(kId)));
  EXPECT_EQ(st.st_mode & kModeBits, kFileMode);
  // The wait's directory is untouched by a Submit.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> answers,
                       testonly::ListDirectory(Path("answers")));
  EXPECT_THAT(answers, IsEmpty());
}

// The counter of a client starts at 0 and counts one per Submit: the ids of
// three Submits are <ns>-<pid>-0, -1 and -2, in that order.
TEST_F(SpoolClientTest, TheIdsOfASubmitCountFromZero) {
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  SpoolRequest request = MakeRequest();
  EXPECT_THAT(client.Submit(request), IsOkAndHolds(std::string(kId)));
  EXPECT_THAT(client.Submit(request),
              IsOkAndHolds(absl::StrCat(kUnixNanos, "-", kPid, "-1")));
  EXPECT_THAT(client.Submit(request),
              IsOkAndHolds(absl::StrCat(kUnixNanos, "-", kPid, "-2")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(Path("incoming")));
  EXPECT_THAT(names,
              ElementsAre(std::string(kId) + ".json",
                          absl::StrCat(kUnixNanos, "-", kPid, "-1", ".json"),
                          absl::StrCat(kUnixNanos, "-", kPid, "-2", ".json")));
}

// A request that fails its rules is refused before anything is written: the
// id is stamped, but the kind and the branch are the caller's to name, and a
// refusal of either leaves incoming/ as it was.
TEST_F(SpoolClientTest, SubmitRefusesAnInvalidRequestWithoutWriting) {
  FakeIdSource ids;
  SpoolClient client(root_, ids);

  // An empty request fails the kind's rule (the stamped id is always valid).
  EXPECT_THAT(client.Submit(SpoolRequest()),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // A branch that fails its rule: the refusal names the field.
  SpoolRequest bad_branch = MakeRequest();
  bad_branch.set_branch("a b");
  EXPECT_THAT(
      client.Submit(bad_branch),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("branch")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(Path("incoming")));
  EXPECT_THAT(names, IsEmpty());
}

// Two clients that made the same id (the pids repeat across sandboxes, and the
// clock is then all that tells the ids apart) must not lose a request: the
// second Submit is an error, and the first request is as it was.
TEST_F(SpoolClientTest, SubmitOfAnIdThatIsTakenIsAnErrorAndLosesNothing) {
  ASSERT_THAT(
      agents::WriteFileAtomically(Path("incoming"), std::string(kId) + ".json",
                                  "the other client's request", kFileMode),
      IsOk());
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  EXPECT_THAT(client.Submit(MakeRequest()),
              StatusIs(absl::StatusCode::kAlreadyExists));
  EXPECT_THAT(agents::ReadFileContents(Incoming(kId)),
              IsOkAndHolds(std::string("the other client's request")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(Path("incoming")));
  EXPECT_THAT(names, ElementsAre(std::string(kId) + ".json"));
}

// The client does not make the spool's directories: a missing incoming/ is
// the error the write gives, NotFound.
TEST_F(SpoolClientTest, SubmitOfAMissingIncomingDirectoryIsNotFound) {
  ASSERT_THAT(syscalls::rmdir(Path("incoming")), IsOk());
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  EXPECT_THAT(client.Submit(MakeRequest()),
              StatusIs(absl::StatusCode::kNotFound));
}

// An answer that is there when Await starts is returned: the wait is for the
// file, not for an event.
TEST_F(SpoolClientTest, AwaitReturnsAnAnswerThatIsAlreadyThere) {
  ASSERT_THAT(WriteAnswer(kId, "granted", "", "merged into main"), IsOk());
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  absl::StatusOr<SpoolAnswer> answer = client.Await(kId);
  ASSERT_THAT(answer, IsOk());
  EXPECT_EQ(answer->id(), std::string(kId));
  EXPECT_EQ(answer->verdict(), "granted");
  EXPECT_EQ(answer->reason(), "");
  EXPECT_EQ(answer->output_tail(), "merged into main");
}

// An answer written by a thread while Await runs is returned, whichever of the
// two gets there first: the thread may write before Await's first read (the
// answer is then simply there) or after Await has blocked (the wait is
// exercised). The test does not force the second order, and it does not pin
// the ordering of the watch before the first read either: that ordering (the
// watch is set in WatchAnswers, and AwaitOn takes the watch it is given) is
// pinned by the code's structure, and by reading. No sleep is used to make the
// second order likely.
TEST_F(SpoolClientTest, AwaitReturnsAnAnswerWrittenWhileItWaits) {
  FakeIdSource ids;
  SpoolClient client(root_, ids);

  // The future's destructor waits for the thread on every path out of the
  // scope: a joinable std::thread at scope exit would terminate the binary.
  std::future<absl::Status> written = std::async(std::launch::async, [this] {
    return WriteAnswer(kId, "refused", "lane-1 is not a clone",
                       "fatal: not a git repository");
  });

  absl::StatusOr<SpoolAnswer> answer = client.Await(kId);
  ASSERT_THAT(answer, IsOk());
  EXPECT_EQ(answer->id(), std::string(kId));
  EXPECT_EQ(answer->verdict(), "refused");
  EXPECT_EQ(answer->reason(), "lane-1 is not a clone");
  EXPECT_EQ(answer->output_tail(), "fatal: not a git repository");
  // get() orders the runner's stores before this read: a file read alone does
  // not, so the status is checked only after the runner has finished.
  EXPECT_THAT(written.get(), IsOk());
}

// The answer comes by the runner's rename (spool_runner.cc writes it with
// WriteFileAtomically), and only the rename is an event of the watch: a file
// created in place in answers/ is not an answer, so it does not wake the wait.
// poll with a zero timeout does not wait: it reads what the watch holds now,
// which the create and the rename have already put there.
TEST_F(SpoolClientTest, TheWatchTakesTheRenameAndNotTheCreate) {
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  ASSERT_OK_AND_ASSIGN(AnswersWatch watch, client.WatchAnswers());

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor created,
      syscalls::open(Path("answers/.tmp"), O_WRONLY | O_CREAT, kFileMode));
  ASSERT_THAT(created.Close(), IsOk());
  EXPECT_THAT(syscalls::poll(watch.inotify, POLLIN, 0), IsOkAndHolds(0));

  ASSERT_THAT(syscalls::rename(Path("answers/.tmp"), Answer(kId)), IsOk());
  EXPECT_THAT(syscalls::poll(watch.inotify, POLLIN, 0), IsOkAndHolds(POLLIN));
}

// The kernel drops the watch when answers/ is removed (inotify(7) IN_IGNORED),
// and no event could come after it: the wait returns an error and does not
// wait for ever. The watch is the test's, set before the removal, so
// the event is in the queue when the wait starts.
TEST_F(SpoolClientTest, AwaitOnReturnsAnErrorWhenAnswersIsRemoved) {
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  ASSERT_OK_AND_ASSIGN(AnswersWatch watch, client.WatchAnswers());
  ASSERT_THAT(syscalls::rmdir(Path("answers")), IsOk());
  EXPECT_THAT(client.AwaitOn(watch, kId),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("answers/ was removed or moved")));
}

// A move of answers/ is the same: the watch follows the directory to its new
// name, and the answers of the spool come to the old one.
TEST_F(SpoolClientTest, AwaitOnReturnsAnErrorWhenAnswersIsMoved) {
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  ASSERT_OK_AND_ASSIGN(AnswersWatch watch, client.WatchAnswers());
  ASSERT_THAT(syscalls::rename(Path("answers"), Path("moved")), IsOk());
  EXPECT_THAT(client.AwaitOn(watch, kId),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("answers/ was removed or moved")));
}

// The kernel's limit on the events a new inotify instance queues before it
// queues IN_Q_OVERFLOW instead (inotify(7): /proc/sys/fs/inotify/
// max_queued_events, read when the instance is made); SetMaxQueuedEvents lowers
// it for a test that needs a real overflow of two events and not 16384
// (inotify(7): "Events in excess of this limit are dropped, but an
// IN_Q_OVERFLOW event is always generated").
constexpr std::string_view kMaxQueuedEvents =
    "/proc/sys/fs/inotify/max_queued_events";

// Sets max_queued_events to `limit`; returns the old value for the caller to
// put back.
absl::StatusOr<std::string> SetMaxQueuedEvents(std::string_view limit) {
  ASSIGN_OR_RETURN(std::string old, agents::ReadFileContents(kMaxQueuedEvents));
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(kMaxQueuedEvents, O_WRONLY | O_TRUNC));
  RETURN_IF_ERROR(foreman::WriteAll(fd, limit));
  RETURN_IF_ERROR(fd.Close());
  return old;
}

// Overflows the watch of answers/ (made with the limit at 1): the first
// rename into answers/ queues IN_MOVED_TO and the second is in excess of the
// limit, so IN_Q_OVERFLOW is queued in its place. Events that follow, such as
// the removal of answers/, are dropped: the case an overflow check is for.
absl::Status OverflowTheWatch(const std::string &root) {
  for (std::string_view name : {"a.json", "b.json"}) {
    RETURN_IF_ERROR(agents::WriteFileAtomically(root, name, "{}", kFileMode));
    RETURN_IF_ERROR(syscalls::rename(absl::StrCat(root, "/", name),
                                     absl::StrCat(root, "/answers/", name)));
  }
  return absl::OkStatus();
}

// Inotify drops events on queue overflow (IN_Q_OVERFLOW), so the removal of
// answers/ may never arrive. When answers/ was moved away and another directory
// made in its place, a path check of the new directory would pass: the watch is
// on the old one, which nothing will ever change. The wait must see that its
// watch is gone and return the error, not wait for ever in poll(2).
TEST_F(SpoolClientTest,
       AwaitOnReturnsAnErrorWhenQueueOverflowsAndAnswersIsReplaced) {
  ASSERT_OK_AND_ASSIGN(std::string old_limit, SetMaxQueuedEvents("1"));
  absl::Cleanup restore = [&] { SetMaxQueuedEvents(old_limit).IgnoreError(); };

  FakeIdSource ids;
  SpoolClient client(root_, ids);
  ASSERT_OK_AND_ASSIGN(AnswersWatch watch, client.WatchAnswers());
  ASSERT_THAT(OverflowTheWatch(root_), IsOk());
  ASSERT_THAT(syscalls::rename(Path("answers"), Path("moved")), IsOk());
  ASSERT_THAT(syscalls::mkdir(Path("answers"), kDirMode), IsOk());

  EXPECT_THAT(client.AwaitOn(watch, kId),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("answers/ was removed or moved")));
}

// The same overflow with answers/ moved away and nothing in its place: the
// path is gone, so the watch is lost.
TEST_F(SpoolClientTest,
       AwaitOnReturnsAnErrorWhenQueueOverflowsAndAnswersIsMoved) {
  ASSERT_OK_AND_ASSIGN(std::string old_limit, SetMaxQueuedEvents("1"));
  absl::Cleanup restore = [&] { SetMaxQueuedEvents(old_limit).IgnoreError(); };

  FakeIdSource ids;
  SpoolClient client(root_, ids);
  ASSERT_OK_AND_ASSIGN(AnswersWatch watch, client.WatchAnswers());
  ASSERT_THAT(OverflowTheWatch(root_), IsOk());
  ASSERT_THAT(syscalls::rename(Path("answers"), Path("moved")), IsOk());

  EXPECT_THAT(client.AwaitOn(watch, kId),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("answers/ was removed or moved")));
}

// An overflow that left answers/ where it was is not an error: the wait goes
// on and reads the directory again, where the answer is. The thread writes the
// answer while AwaitOn runs, so the test does not force the order of the
// thread and the first read (as AwaitReturnsAnAnswerWrittenWhileItWaits does
// not, F460); when the thread is first, the overflow is never looked at and the
// test only checks the answer.
TEST_F(SpoolClientTest, AwaitOnGoesOnWhenQueueOverflowsAndAnswersStaysPut) {
  ASSERT_OK_AND_ASSIGN(std::string old_limit, SetMaxQueuedEvents("1"));
  absl::Cleanup restore = [&] { SetMaxQueuedEvents(old_limit).IgnoreError(); };

  FakeIdSource ids;
  SpoolClient client(root_, ids);
  ASSERT_OK_AND_ASSIGN(AnswersWatch watch, client.WatchAnswers());
  ASSERT_THAT(OverflowTheWatch(root_), IsOk());

  std::future<absl::Status> written = std::async(
      std::launch::async, [this] { return WriteAnswer(kId, "granted"); });
  absl::StatusOr<SpoolAnswer> answer = client.AwaitOn(watch, kId);
  EXPECT_THAT(written.get(), IsOk());
  ASSERT_THAT(answer, IsOk());
  EXPECT_EQ(answer->id(), std::string(kId));
}

// WatchAnswers is the call Await makes first; its error is pinned here without
// a wait, where AwaitOfAMissingAnswersDirectoryIsNotFound pins what Await
// returns of it.
TEST_F(SpoolClientTest, WatchAnswersFailsWhenAnswersDirMissing) {
  FakeIdSource ids;
  SpoolClient client(Path("nonexistent_spool"), ids);
  EXPECT_THAT(client.WatchAnswers(), StatusIs(absl::StatusCode::kNotFound));
}

// Await builds the answer's path from the id, so an id that is not a client id
// (IsValidId) is refused before any path is made: "../x" would read outside
// answers/, and "a/b" inside a subdirectory of it. A valid answer for kId
// stands at each path the id would reach, so that a client that read them
// would have an answer to return.
TEST_F(SpoolClientTest, AwaitRefusesAnIdThatIsNotAClientId) {
  absl::StatusOr<std::string> json = AnswerJson(MakeAnswer(kId, "granted"));
  ASSERT_THAT(json, IsOk());
  ASSERT_THAT(agents::WriteFileAtomically(root_, "x.json", *json, kFileMode),
              IsOk());
  ASSERT_THAT(syscalls::mkdir(Path("answers/a"), kDirMode), IsOk());
  ASSERT_THAT(agents::WriteFileAtomically(Path("answers/a"), "b.json", *json,
                                          kFileMode),
              IsOk());
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  for (std::string_view id : {"../x", "a/b"}) {
    EXPECT_THAT(client.Await(id),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("the id awaited must be a client id")))
        << id;
  }
}

// The file name is not the id: the answer's own id field is, and an answer
// that names another id is not the answer awaited, though the file is the one
// awaited.
TEST_F(SpoolClientTest, AwaitRefusesAnAnswerWithAnotherId) {
  // The file is answers/kId.json, but the answer inside names kOtherId: the
  // runner wrote the wrong answer to the right file.
  absl::StatusOr<std::string> json =
      AnswerJson(MakeAnswer(kOtherId, "granted"));
  ASSERT_THAT(json, IsOk());
  ASSERT_THAT(
      agents::WriteFileAtomically(Path("answers"), std::string(kId) + ".json",
                                  *json, kFileMode),
      IsOk());
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  EXPECT_THAT(client.Await(kId),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("id must be the id awaited")));
}

// A file that is not the answer's JSON is refused with the parse error, not
// waited past: the runner's file is the answer, and not something else.
TEST_F(SpoolClientTest, AwaitRefusesAnAnswerThatIsNotTheAnswersJson) {
  ASSERT_THAT(
      agents::WriteFileAtomically(Path("answers"), std::string(kId) + ".json",
                                  "not an answer", kFileMode),
      IsOk());
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  EXPECT_THAT(client.Await(kId),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("the answer must be a JSON object")));
}

// A file at the answer's name that is not a regular file is refused, not read:
// a directory is the first of them (the read of it would be EISDIR).
TEST_F(SpoolClientTest, AwaitRefusesADirectoryAtTheAnswersName) {
  ASSERT_THAT(syscalls::mkdir(Answer(kId), kDirMode), IsOk());
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  EXPECT_THAT(client.Await(kId), StatusIs(absl::StatusCode::kInvalidArgument,
                                          HasSubstr("not a regular file")));
}

// A FIFO at the answer's name, with no writer, would block an open(2) for
// ever: the wait refuses it and returns. Only the runner writes answers/, and
// the client trusts no more of what it finds there than it must.
TEST_F(SpoolClientTest, AwaitRefusesAFifoAtTheAnswersNameWithoutBlocking) {
  ASSERT_THAT(
      backing::Mknodat(DirFd::Cwd(), Answer(kId), S_IFIFO | kFileMode, 0),
      IsOk());
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  EXPECT_THAT(client.Await(kId), StatusIs(absl::StatusCode::kInvalidArgument,
                                          HasSubstr("not a regular file")));
}

// A symlink at the answer's name is not followed: a link to a valid answer
// elsewhere is refused (a link to a file that never ends would be read without
// end).
TEST_F(SpoolClientTest, AwaitDoesNotFollowASymlinkAtTheAnswersName) {
  absl::StatusOr<std::string> json = AnswerJson(MakeAnswer(kId, "granted"));
  ASSERT_THAT(json, IsOk());
  ASSERT_THAT(
      agents::WriteFileAtomically(root_, "elsewhere.json", *json, kFileMode),
      IsOk());
  ASSERT_THAT(syscalls::symlink(Path("elsewhere.json"), Answer(kId)), IsOk());
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  EXPECT_THAT(client.Await(kId), StatusIs(absl::StatusCode::kInvalidArgument,
                                          HasSubstr("not a regular file")));
}

// An answer past the bound is refused by its size, whatever is in it: the
// bound is the answer's (design note section 8a, at most 64 KiB).
TEST_F(SpoolClientTest, AwaitRefusesAnAnswerPastTheBound) {
  ASSERT_THAT(agents::WriteFileAtomically(
                  Path("answers"), std::string(kId) + ".json",
                  std::string(kAnswerBound + 1, ' '), kFileMode),
              IsOk());
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  EXPECT_THAT(client.Await(kId), StatusIs(absl::StatusCode::kInvalidArgument,
                                          HasSubstr("at most")));
}

// The client does not make the spool's directories: a missing answers/ is the
// error the watch gives, NotFound.
TEST_F(SpoolClientTest, AwaitOfAMissingAnswersDirectoryIsNotFound) {
  ASSERT_THAT(syscalls::rmdir(Path("answers")), IsOk());
  FakeIdSource ids;
  SpoolClient client(root_, ids);
  EXPECT_THAT(client.Await(kId), StatusIs(absl::StatusCode::kNotFound));
}

// An IdSource is used through its base (the client holds one), so its
// destructor is virtual: destroying a FakeIdSource through the base is well
// defined.
TEST_F(SpoolClientTest, AnIdSourceIsDestroyedThroughItsBase) {
  std::unique_ptr<IdSource> ids = std::make_unique<FakeIdSource>();
  SpoolClient client(root_, *ids);
  EXPECT_THAT(client.Submit(MakeRequest()), IsOk());
}

}  // namespace
}  // namespace dcfs::spool
