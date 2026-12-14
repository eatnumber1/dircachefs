// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The commit-message check (docs/style.md 7, "Commit subject" and "Commit
// body"): columns, the final trailer block and the Co-Authored-By trailer.
// tools/commit_subjects_main.cc is its command; the history gate runs it
// over a range, and the commit-msg hook over one message.
#ifndef DCFS_TOOLS_COMMIT_SUBJECTS_H_
#define DCFS_TOOLS_COMMIT_SUBJECTS_H_

#include <string>
#include <string_view>
#include <vector>

#include "tools/command_runner.h"

namespace dcfs::commit_subjects {

// The width of a subject or body line in bytes: chosen, docs/style.md 7
// ("Commit subject"). Columns are bytes (LC_ALL=C), the same as columns while
// names and messages are ASCII.
inline constexpr size_t kMaxColumns = 72;

struct Message {
  std::string hash;  // `-` where the input has none
  std::string subject;
  std::string body;  // the lines after the subject, possibly empty
};

// The problems of the columns of `message`, one line each.
std::vector<std::string> CheckColumns(const Message &message);

// The problems of the trailers of `message`: git's own reading of its final
// trailer block (git-interpret-trailers(1)) is asked of `runner`.
std::vector<std::string> CheckTrailers(const Message &message,
                                       command::CommandRunner &runner);

// Splits NUL-terminated records, each `HASH<TAB>SUBJECT`, a newline and the
// body (as `git log -z --format='%h%x09%B'` prints them).
std::vector<Message> ParseMessages(std::string_view text);

// One message per line, `HASH<TAB>SUBJECT`: no body.
std::vector<Message> ParseLog(std::string_view text);

// Every problem of `messages`; with `trailers`, their trailers too.
std::vector<std::string> CheckAll(const std::vector<Message> &messages,
                                  bool trailers,
                                  command::CommandRunner &runner);

}  // namespace dcfs::commit_subjects

#endif  // DCFS_TOOLS_COMMIT_SUBJECTS_H_
