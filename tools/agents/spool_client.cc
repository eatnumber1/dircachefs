// SPDX-License-Identifier: MIT
#include "tools/agents/spool_client.h"

// include-cleaner looks for POLLIN in <sys/poll.h>.
// NOLINTBEGIN(modernize-deprecated-headers): poll.h / sys/poll.h defines
// POLLIN.
#include <poll.h>
#include <sys/inotify.h>
#include <sys/poll.h>
#include <sys/stat.h>
// NOLINTEND(modernize-deprecated-headers)

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "tools/agents/atomic_file.h"
#include "tools/agents/inotify_drain.h"
#include "tools/agents/spool.pb.h"
#include "tools/agents/spool_protocol.h"

namespace dcfs::spool {
namespace {

// The mode of the request file incoming/ID.json (section 8a): the runner
// reads it; the client's group and the world do not write it.
constexpr mode_t kRequestMode = 0644;

// The event of the wait: the answer appears by a rename, the runner's atomic
// write (WriteFileAtomically), and the rename is the protocol. A create in
// place is not an event of it: a file the runner is still writing is not an
// answer, so a runner that wrote in place would not be waited for.
constexpr uint32_t kAnswerEvents = IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF;

// The events after which no answer can come to the watch: answers/ was removed
// (IN_DELETE_SELF, and IN_IGNORED when the kernel drops the watch) or moved
// (IN_MOVE_SELF: the watch follows the directory to its new name); inotify(7).
constexpr uint32_t kAnswersGone = IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED;

// The next id of the client: <unix ns>-<pid>-<counter>, `counter` being the
// one taken, so the first Submit of a client is -0.
std::string NextId(IdSource &ids, uint64_t counter) {
  return absl::StrCat(ids.UnixNanos(), "-", ids.Pid(), "-", counter);
}

}  // namespace

// Whether answers/ is still the directory the watch was placed on: false if it
// was removed, replaced with a non-directory, or replaced with a new directory.
bool IsWatchedDirectoryValid(std::string_view answers_dir,
                             const absl::StatusOr<struct stat> &watch_st) {
  absl::StatusOr<struct stat> current_st = syscalls::stat(answers_dir);
  if (!current_st.ok() || !S_ISDIR(current_st->st_mode)) {
    return false;
  }
  if (!watch_st.ok()) {
    return true;
  }
  return current_st->st_ino == watch_st->st_ino &&
         current_st->st_dev == watch_st->st_dev;
}

// Waits for an inotify event on answers/ and checks for directory removal.
absl::Status WaitForAnswerEvent(const FileDescriptor &inotify,
                                std::string_view answers_dir,
                                const absl::StatusOr<struct stat> &watch_st) {
  RETURN_IF_ERROR(syscalls::poll(inotify, POLLIN, -1).status());
  ASSIGN_OR_RETURN(uint32_t seen, agents::DrainInotifyMasks(inotify));
  if ((seen & kAnswersGone) != 0) {
    return FailedPreconditionErrorBuilder()
           << "answers/ was removed or moved during the wait";
  }
  if ((seen & IN_Q_OVERFLOW) != 0 &&
      !IsWatchedDirectoryValid(answers_dir, watch_st)) {
    return FailedPreconditionErrorBuilder()
           << "answers/ was removed or moved during the wait";
  }
  return absl::OkStatus();
}

uint64_t SystemIdSource::UnixNanos() {
  // The wall clock in nanoseconds since the epoch, the id's <unix ns>: the
  // same clock foreman_launch's run id reads, in seconds.
  return absl::ToUnixNanos(absl::Now());
}

int SystemIdSource::Pid() { return syscalls::getpid(); }

SpoolClient::SpoolClient(std::string spool_dir, IdSource &ids)
    : spool_dir_(std::move(spool_dir)), ids_(ids) {}

absl::StatusOr<std::string> SpoolClient::Submit(const SpoolRequest &request) {
  // The counter counts the client's Submits, refused ones included: an id is
  // the client's, and a refused Submit leaves its id unused, the way the
  // counter says the next one is new.
  uint64_t counter = counter_.fetch_add(1);
  std::string id = NextId(ids_, counter);
  SpoolRequest stamped = request;
  stamped.set_id(id);
  std::string json = RequestJson(stamped);
  // The client's own rules over its own text: a request that fails them is
  // refused before anything is written.
  RETURN_IF_ERROR(ParseRequest(json).status());
  // A request never replaces another: two clients that made the same id (the
  // clock is all that tells them apart across the sandboxes' pid spaces) make
  // the second Submit an error, not the first request lost.
  RETURN_IF_ERROR(agents::WriteFileAtomically(spool_dir_ + "/incoming",
                                              id + ".json", json, kRequestMode,
                                              agents::Existing::kRefuse));
  return id;
}

absl::StatusOr<FileDescriptor> SpoolClient::WatchAnswers() const {
  ASSIGN_OR_RETURN(FileDescriptor inotify, syscalls::inotify_init1(0));
  RETURN_IF_ERROR(
      syscalls::inotify_add_watch(inotify, absl::StrCat(spool_dir_, "/answers"),
                                  kAnswerEvents)
          .status());
  return inotify;
}

absl::StatusOr<SpoolAnswer> SpoolClient::Await(std::string_view id) const {
  // The watch before the first read: an answer written in between is seen by
  // the read or by the event, not lost (the runner's atomic write is a rename,
  // the IN_MOVED_TO the watch takes).
  ASSIGN_OR_RETURN(FileDescriptor inotify, WatchAnswers());
  return AwaitOn(inotify, id);
}

absl::StatusOr<SpoolAnswer> SpoolClient::AwaitOn(const FileDescriptor &inotify,
                                                 std::string_view id) const {
  // The path is made from the id, so the id is checked first: an id with a '/'
  // or a ".." would reach outside answers/.
  if (!IsValidId(id)) {
    return InvalidArgumentErrorBuilder()
           << "the id awaited must be a client id";
  }
  std::string answers_dir = absl::StrCat(spool_dir_, "/answers");
  absl::StatusOr<struct stat> watch_st = syscalls::stat(answers_dir);
  std::string answer_path = absl::StrCat(answers_dir, "/", id, ".json");
  while (true) {
    // The answer, if it is there: the wait is for the file, not for an event,
    // so a file that is there when the wait starts is returned.
    absl::StatusOr<std::string> text =
        agents::ReadBoundedRegularFile(answer_path, kMaxAnswerBytes);
    if (!text.ok()) {
      if (text.status().code() != absl::StatusCode::kNotFound) {
        return text.status();
      }
      // No answer yet: wait for the event, read it away, and look again.
      RETURN_IF_ERROR(WaitForAnswerEvent(inotify, answers_dir, watch_st));
      continue;
    }
    absl::StatusOr<SpoolAnswer> answer = ParseAnswer(*text);
    if (!answer.ok()) return answer.status();
    // The file name is not the id: the answer's own id field is, and an
    // answer that names another id is not the answer awaited.
    if (answer->id() != id) {
      return InvalidArgumentErrorBuilder() << "id must be the id awaited";
    }
    return *answer;
  }
}

}  // namespace dcfs::spool
