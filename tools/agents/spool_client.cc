// SPDX-License-Identifier: MIT
#include "tools/agents/spool_client.h"

#include <linux/limits.h>  // NAME_MAX
// include-cleaner looks for POLLIN in <sys/poll.h>.
// NOLINTBEGIN(modernize-deprecated-headers): poll.h / sys/poll.h defines
// POLLIN.
#include <poll.h>
#include <sys/inotify.h>
#include <sys/poll.h>
#include <sys/types.h>
// NOLINTEND(modernize-deprecated-headers)

#include <array>
#include <cstddef>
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
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "tools/agents/atomic_file.h"
#include "tools/agents/spool.pb.h"
#include "tools/agents/spool_protocol.h"

namespace dcfs::spool {
namespace {

// The mode of the request file incoming/ID.json (section 8a): the runner
// reads it; the client's group and the world do not write it.
constexpr mode_t kRequestMode = 0644;

// Room for one inotify event: inotify(7) gives
// sizeof(struct inotify_event) + NAME_MAX + 1 as the buffer that always holds
// one event.
constexpr size_t kInotifyBuffer = sizeof(struct inotify_event) + NAME_MAX + 1;

// The events of the wait: the answer appears by a rename (the runner's atomic
// write) or, for a runner that writes in place, by a create.
constexpr uint32_t kAnswerEvents = IN_MOVED_TO | IN_CREATE;

// The next id of the client: <unix ns>-<pid>-<counter>, `counter` being the
// one taken, so the first Submit of a client is -0.
std::string NextId(IdSource &ids, uint64_t counter) {
  return absl::StrCat(ids.UnixNanos(), "-", ids.Pid(), "-", counter);
}

// read(2) of an inotify descriptor that poll(2) reported readable does not
// block; inotify(7) lists EINVAL for a buffer too small for one event, which
// kInotifyBuffer is not, so a failure here is not expected and ends the wait
// rather than spinning on a descriptor that stays readable.
absl::Status DrainInotify(const FileDescriptor &inotify) {
  std::array<char, kInotifyBuffer> events{};
  return backing::Read(inotify, events.data(), events.size()).status();
}

}  // namespace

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
  RETURN_IF_ERROR(agents::WriteFileAtomically(
      spool_dir_ + "/incoming", id + ".json", json, kRequestMode));
  return id;
}

absl::StatusOr<SpoolAnswer> SpoolClient::Await(std::string_view id) const {
  ASSIGN_OR_RETURN(FileDescriptor inotify, syscalls::inotify_init1(0));
  // The watch before the first read: an answer written in between is seen by
  // the read or by the event, not lost (the runner's atomic write is a rename,
  // the IN_MOVED_TO the watch takes).
  RETURN_IF_ERROR(
      syscalls::inotify_add_watch(inotify, absl::StrCat(spool_dir_, "/answers"),
                                  kAnswerEvents)
          .status());
  std::string answer_path = absl::StrCat(spool_dir_, "/answers/", id, ".json");
  while (true) {
    // The answer, if it is there: the wait is for the file, not for an event,
    // so a file that is there when the wait starts is returned.
    absl::StatusOr<std::string> text = agents::ReadFileContents(answer_path);
    if (!text.ok()) {
      if (text.status().code() != absl::StatusCode::kNotFound) {
        return text.status();
      }
      // No answer yet: wait for the event, read it away, and look again.
      RETURN_IF_ERROR(syscalls::poll(inotify, POLLIN, -1).status());
      RETURN_IF_ERROR(DrainInotify(inotify));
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
