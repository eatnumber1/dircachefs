// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_journal.h"

#include <fcntl.h>
#include <sys/types.h>

#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"
#include "tools/agents/foreman_io.h"

namespace dcfs::foreman {
namespace {

// What the journal files get: rw-r--r--, the usual mode of the run's other
// files under umask 022 (chosen: the same as RunJournal in foreman.py).
constexpr mode_t kJournalMode = 0644;

}  // namespace

absl::StatusOr<std::string> FormatJournalLine(const JournalEvent &event) {
  // A journal line is a JSON array of strings and numbers, which is what
  // google.protobuf.ListValue prints as (json_util's MessageToJsonString,
  // google/protobuf/json/json.h: a well-known type is printed as its JSON
  // mapping; PrintOptions' default is compact, no whitespace).
  google::protobuf::ListValue line;
  line.add_values()->set_string_value(event.action);
  line.add_values()->set_number_value(event.run);
  line.add_values()->set_string_value(event.role);
  line.add_values()->set_string_value(event.recipient);
  if (event.pid.has_value()) {
    line.add_values()->set_number_value(*event.pid);
  }
  std::string json;
  RETURN_IF_ERROR(google::protobuf::json::MessageToJsonString(line, &json));
  return json;
}

absl::StatusOr<Journal> Journal::OpenFile(std::string_view path, Open how) {
  // O_APPEND: "the file offset is positioned at the end of the file, as if
  // with lseek(2)" and the write is atomic with it (open(2)), so the owner and
  // a refused launch (run 2) never overwrite each other's lines.
  int flags = O_WRONLY | O_APPEND | (how == Open::kCreate ? O_CREAT : 0);
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, flags, kJournalMode));
  return Journal(std::move(fd));
}

absl::Status Journal::Record(const JournalEvent &event) {
  ASSIGN_OR_RETURN(std::string line, FormatJournalLine(event));
  line.push_back('\n');
  RETURN_IF_ERROR(WriteAll(fd_, line));
  return backing::Fsync(fd_);
}

}  // namespace dcfs::foreman
