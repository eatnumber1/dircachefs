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

#include "groundrules/refusal.h"
#include "weakens/command_runner.h"

namespace dcfs {

// The width of a subject or body line in bytes: chosen, docs/style.md 7
// ("Commit subject"). Columns are bytes (LC_ALL=C), the same as columns while
// names and messages are ASCII.
inline constexpr size_t kMaxCommitColumns = 72;

struct CommitMessage {
  std::string hash;  // `-` where the input has none
  std::string subject;
  std::string body;  // the lines after the subject, possibly empty
};

// The refusals for the columns of `message`.
std::vector<Refusal> CheckCommitColumns(const CommitMessage &message);

// The refusals for the trailers of `message`: git's own reading of its final
// trailer block (git-interpret-trailers(1)) is asked of `runner`.
std::vector<Refusal> CheckCommitTrailers(const CommitMessage &message,
                                         CommandRunner &runner);

// Splits NUL-terminated records, each `HASH<TAB>SUBJECT`, a newline and the
// body (as `git log -z --format='%h%x09%B'` prints them).
std::vector<CommitMessage> ParseCommitMessages(std::string_view text);

// One message per line, `HASH<TAB>SUBJECT`: no body.
std::vector<CommitMessage> ParseCommitLog(std::string_view text);

// Every refusal for `messages`; with `trailers`, for their trailers too.
std::vector<Refusal> CheckCommitMessages(
    const std::vector<CommitMessage> &messages, bool trailers,
    CommandRunner &runner);

}  // namespace dcfs

#endif  // DCFS_TOOLS_COMMIT_SUBJECTS_H_
