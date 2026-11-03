// SPDX-License-Identifier: MIT
#ifndef DCFS_TOOLS_AGENTS_SPOOL_CLIENT_H_
#define DCFS_TOOLS_AGENTS_SPOOL_CLIENT_H_

#include <sys/stat.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"
#include "tools/agents/spool.pb.h"

namespace dcfs::spool {

// The facts of the machine a client's ids need (section 8a): the id of a
// Submit is <unix ns>-<pid>-<counter>, and the tests fake the clock and the
// pid.
class IdSource {
 public:
  IdSource() = default;
  IdSource(const IdSource &) = delete;
  IdSource &operator=(const IdSource &) = delete;
  IdSource(IdSource &&) = delete;
  IdSource &operator=(IdSource &&) = delete;
  virtual ~IdSource() = default;
  // The time, in nanoseconds since the Unix epoch.
  virtual uint64_t UnixNanos() = 0;
  // The client's pid.
  virtual int Pid() = 0;
};

// The IdSource of a real client: the system's clock and the process's pid.
class SystemIdSource final : public IdSource {
 public:
  uint64_t UnixNanos() override;
  int Pid() override;
};

// The client of the merge spool (section 8a): it writes the request to
// incoming/ID.json and waits for the answer answers/ID.json. The client uses
// the spool's directories but does not make them: a missing one is the error
// of the file operation.
class SpoolClient {
 public:
  SpoolClient(std::string spool_dir, IdSource &ids);
  SpoolClient(const SpoolClient &) = delete;
  SpoolClient &operator=(const SpoolClient &) = delete;
  SpoolClient(SpoolClient &&) = delete;
  SpoolClient &operator=(SpoolClient &&) = delete;
  ~SpoolClient() = default;

  // Validates `request` (ParseRequest's rules, over the text that will be
  // written), stamps the client's next id on it (the request's own id is
  // ignored) and writes it whole to incoming/ID.json, 0644, no temp left
  // behind. Returns the id it wrote; a refused request writes nothing. A
  // request of that name already in incoming/ is not replaced: AlreadyExists.
  absl::StatusOr<std::string> Submit(const SpoolRequest &request);

  // Waits for the answer answers/ID.json of `id` and returns it. The wait is
  // an event on answers/ (inotify), not a poll: the watch is set before the
  // first read, so an answer written in between is not lost. There is no
  // deadline: the caller bounds it (design note section 5.3), and one that
  // gave up reads answers/ID.json by the id Submit returned. InvalidArgument:
  // an `id` that is not a client id, an answer that is not a regular file of
  // at most kMaxAnswerBytes (no symlink, no FIFO), one that names another id,
  // or not the JSON ParseAnswer takes. answers/ removed or moved during the
  // wait is FailedPrecondition; another read failure keeps its status.
  absl::StatusOr<SpoolAnswer> Await(std::string_view id) const;

  // The two halves of Await, apart so that a test can set the watch itself:
  // WatchAnswers returns an inotify descriptor with the watch on answers/,
  // and AwaitOn waits on a descriptor so made, with Await's reads and
  // refusals. The caller sets the watch before AwaitOn's first read.
  absl::StatusOr<FileDescriptor> WatchAnswers() const;
  absl::StatusOr<SpoolAnswer> AwaitOn(const FileDescriptor &inotify,
                                      std::string_view id) const;

 private:
  std::string spool_dir_;
  IdSource &ids_;
  // The counter of the client's ids, per client, from 0.
  std::atomic<uint64_t> counter_{0};
};

// Whether answers/ is still the directory the watch was placed on: false if it
// was removed, replaced with a non-directory, or replaced with a new directory.
bool IsWatchedDirectoryValid(std::string_view answers_dir,
                             const absl::StatusOr<struct stat> &watch_st);

// Waits for an inotify event on answers/ and checks for directory removal.
absl::Status WaitForAnswerEvent(const FileDescriptor &inotify,
                                std::string_view answers_dir,
                                const absl::StatusOr<struct stat> &watch_st);

}  // namespace dcfs::spool

#endif  // DCFS_TOOLS_AGENTS_SPOOL_CLIENT_H_
