// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_JOURNAL_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_JOURNAL_H_

// The run journal: one JSON array per line, <<action, run, role, recipient>>
// and, for a child's events, its pid, the shape formal/ForemanTrace.tla
// replays and tools/agents/foreman.py's RunJournal writes
// (formal/README-foreman.md, "Trace validation and missing production
// events").

#include <sys/types.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"

namespace dcfs::foreman {

struct JournalEvent {
  std::string action;
  // The model's run number: 1 for the run that owns the journal, 2 for a
  // launch that was refused because it holds the lane.
  int run = 1;
  std::string role;
  std::string recipient;
  std::optional<pid_t> pid;
};

// The event as its journal line, without the newline.
absl::StatusOr<std::string> FormatJournalLine(const JournalEvent &event);

class Journal {
 public:
  enum class Open { kCreate, kExisting };

  static absl::StatusOr<Journal> OpenFile(std::string_view path, Open how);

  // Appends the event and makes it durable before it returns: the action it
  // announces goes on only after.
  absl::Status Record(const JournalEvent &event);

  // Whether the journal already holds exactly this event's line.
  absl::StatusOr<bool> Contains(const JournalEvent &event) const;

 private:
  Journal(FileDescriptor fd, std::string path)
      : fd_(std::move(fd)), path_(std::move(path)) {}

  FileDescriptor fd_;
  std::string path_;
};

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_JOURNAL_H_
