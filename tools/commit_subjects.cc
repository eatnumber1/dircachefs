// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/commit_subjects.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "tools/command_runner.h"
#include "tools/refusal.h"

namespace dcfs {
namespace {

// The trailer keys the history gate (tools/history_gate.cc) and this check
// read.
constexpr std::array<std::string_view, 4> kTrailerKeys = {
    "Weakens", "Russ-approved", "Local-tests-deferred", "Co-Authored-By"};

bool IsSpace(char c) {
  return absl::ascii_isspace(static_cast<unsigned char>(c));
}

// Whether `line` is exempt from the width: indented, quoted with `>`, holding
// a URL, or a Co-Authored-By or Claude-Session line.
bool ExemptFromWidth(std::string_view line) {
  if (line.empty()) return false;
  if (line[0] == ' ' || line[0] == '\t' || line[0] == '>') return true;
  return absl::StrContains(line, "http://") ||
         absl::StrContains(line, "https://") ||
         absl::StartsWithIgnoreCase(line, "co-authored-by:") ||
         absl::StartsWith(line, "Claude-Session:");
}

// Whether `line` starts with `key`, any spaces, then a colon, in any case, as
// git reads a trailer key (it accepts `Key : value` too).
bool StartsWithKey(std::string_view line, std::string_view key) {
  if (!absl::StartsWithIgnoreCase(line, key)) return false;
  line.remove_prefix(key.size());
  while (!line.empty() && IsSpace(line.front())) line.remove_prefix(1);
  return !line.empty() && line.front() == ':';
}

size_t CountKey(std::string_view text, std::string_view key) {
  size_t count = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (StartsWithKey(line, key)) ++count;
  }
  return count;
}

// Whether `value` is `Name <address>`: a name with no angle bracket, not blank
// at either end, a space, and an address without spaces or brackets that has
// something either side of an at sign.
bool IsCoAuthor(std::string_view value) {
  auto bad = [](char c) { return IsSpace(c) || c == '<' || c == '>'; };
  size_t open = value.find('<');
  if (open == std::string_view::npos || open < 2 || value.back() != '>') {
    return false;
  }
  if (value[open - 1] != ' ') return false;
  std::string_view name = value.substr(0, open - 1);
  std::string_view address = value.substr(open + 1, value.size() - open - 2);
  if (name.find_first_of("<>") != std::string_view::npos) return false;
  if (bad(name.front()) || bad(name.back())) return false;
  for (char c : address) {
    if (bad(c)) return false;
  }
  // `[^...]+@[^...]+`: any at sign with a character each side will do.
  for (size_t i = 1; i + 1 < address.size(); ++i) {
    if (address[i] == '@') return true;
  }
  return false;
}

}  // namespace

std::vector<Refusal> CheckCommitColumns(const CommitMessage &message) {
  std::vector<Refusal> problems;
  if (message.subject.size() > kMaxCommitColumns) {
    problems.emplace_back(
        Phrase("subject is ", message.subject.size(), " columns (max ",
               kMaxCommitColumns, "): ", message.hash, " ", message.subject),
        Phrase("shorten the subject to at most ", kMaxCommitColumns,
               " columns"),
        Rule("docs/rules/style/commit-subject.md"));
  }
  size_t number = 0;
  for (std::string_view line : absl::StrSplit(message.body, '\n')) {
    ++number;
    if (ExemptFromWidth(line) || line.size() <= kMaxCommitColumns) continue;
    problems.emplace_back(
        Phrase("body line ", number, " is ", line.size(), " columns (max ",
               kMaxCommitColumns, "): ", message.hash, " ", line),
        Phrase("wrap the line at ", kMaxCommitColumns,
               " columns, or indent it if it quotes a capture byte for "
               "byte"),
        Rule("docs/rules/style/commit-body.md"));
  }
  return problems;
}

namespace {

// git's reading of the final trailer block of `message`
// (git-interpret-trailers(1)): its output, or nothing if git failed. The
// message is handed over in a file, as git reads one.
std::optional<std::string> ReadTrailers(const CommitMessage &message,
                                        CommandRunner &runner) {
  std::string pattern = "/tmp/commit_subjects.XXXXXX";
  absl::StatusOr<FileDescriptor> file = syscalls::mkstemp(pattern);
  std::string text = absl::StrCat(message.subject, "\n", message.body, "\n");
  absl::StatusOr<size_t> written =
      file.ok() ? BackingWrite(*file, text.data(), text.size())
                : absl::StatusOr<size_t>(file.status());
  absl::StatusOr<CommandResult> run =
      written.ok() && *written == text.size()
          ? runner.Run(std::vector<std::string>{"git", "interpret-trailers",
                                                "--parse", "--no-divider",
                                                pattern})
          : absl::StatusOr<CommandResult>(absl::InternalError("short write"));
  if (file.ok()) syscalls::unlink(pattern).IgnoreError();
  if (!run.ok() || run->exit_code != 0) return std::nullopt;
  return std::move(run->output);
}

// A known trailer key that starts a line outside the final trailer block is
// ignored by the gate, which reads them from that block only.
std::vector<Refusal> CheckKeys(const CommitMessage &message,
                               std::string_view trailers,
                               std::string_view subject_line) {
  std::vector<Refusal> problems;
  for (std::string_view key : kTrailerKeys) {
    if (CountKey(message.body, key) > CountKey(trailers, key)) {
      problems.emplace_back(
          Phrase("trailer ", key,
                 ": starts a line outside the final trailer block: ",
                 subject_line),
          Phrase("move the `", key, ":` line into the last paragraph"),
          Rule("docs/rules/style/commit-body.md"));
    }
  }
  return problems;
}

// Every commit needs a Co-Authored-By line in the final trailer block, and
// each is N/A or `Name <address>`.
std::vector<Refusal> CheckCoAuthors(std::string_view trailers,
                                    std::string_view subject_line) {
  std::vector<Refusal> problems;
  bool found = false;
  for (std::string_view line : absl::StrSplit(trailers, '\n')) {
    if (!absl::StartsWithIgnoreCase(line, "co-authored-by:")) continue;
    found = true;
    std::string_view value = line.substr(line.find(':') + 1);
    while (!value.empty() && IsSpace(value.front())) value.remove_prefix(1);
    if (value == "N/A" || IsCoAuthor(value)) continue;
    problems.emplace_back(
        Phrase("malformed Co-Authored-By value: ", subject_line,
               " (want N/A or Name <address>): ", value),
        Phrase("write `Co-Authored-By: Name <address>`, or "
               "`Co-Authored-By: N/A` if no model wrote the commit"),
        Rule("docs/rules/style/commit-body.md"));
  }
  if (!found) {
    problems.emplace_back(
        Phrase("missing Co-Authored-By trailer in the final trailer block: ",
               subject_line),
        Phrase("name the model that wrote the commit, as "
               "`Co-Authored-By: Name <address>`; `Co-Authored-By: N/A` "
               "only if none did"),
        Rule("docs/rules/style/commit-body.md"));
  }
  return problems;
}

}  // namespace

std::vector<Refusal> CheckCommitTrailers(const CommitMessage &message,
                                         CommandRunner &runner) {
  std::string subject_line = absl::StrCat(message.hash, " ", message.subject);
  std::optional<std::string> trailers = ReadTrailers(message, runner);
  if (!trailers.has_value()) {
    std::vector<Refusal> failed;
    failed.emplace_back(
        Phrase("git interpret-trailers failed: ", subject_line),
        Phrase("check that `git interpret-trailers --parse` runs here and "
               "that /tmp is writable, then check the commit again"),
        Rule("docs/rules/style/commit-body.md"));
    return failed;
  }
  std::vector<Refusal> problems = CheckKeys(message, *trailers, subject_line);
  for (Refusal &problem : CheckCoAuthors(*trailers, subject_line)) {
    problems.push_back(std::move(problem));
  }
  return problems;
}

std::vector<CommitMessage> ParseCommitMessages(std::string_view text) {
  std::vector<CommitMessage> messages;
  for (std::string_view record : absl::StrSplit(text, '\0')) {
    if (record.empty()) continue;
    CommitMessage message;
    size_t tab = record.find('\t');
    message.hash = std::string(record.substr(0, tab));
    std::string_view rest =
        tab == std::string_view::npos ? "" : record.substr(tab + 1);
    size_t newline = rest.find('\n');
    message.subject = std::string(rest.substr(0, newline));
    if (newline != std::string_view::npos) {
      message.body = std::string(rest.substr(newline + 1));
    }
    messages.push_back(std::move(message));
  }
  return messages;
}

std::vector<CommitMessage> ParseCommitLog(std::string_view text) {
  std::vector<CommitMessage> messages;
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  if (!lines.empty() && lines.back().empty()) lines.pop_back();
  for (std::string_view line : lines) {
    CommitMessage message;
    size_t tab = line.find('\t');
    message.hash = std::string(line.substr(0, tab));
    message.subject =
        std::string(tab == std::string_view::npos ? "" : line.substr(tab + 1));
    messages.push_back(std::move(message));
  }
  return messages;
}

std::vector<Refusal> CheckCommitMessages(
    const std::vector<CommitMessage> &messages, bool trailers,
    CommandRunner &runner) {
  std::vector<Refusal> problems;
  for (const CommitMessage &message : messages) {
    for (Refusal &problem : CheckCommitColumns(message)) {
      problems.push_back(std::move(problem));
    }
    if (!trailers) continue;
    for (Refusal &problem : CheckCommitTrailers(message, runner)) {
      problems.push_back(std::move(problem));
    }
  }
  return problems;
}

}  // namespace dcfs
