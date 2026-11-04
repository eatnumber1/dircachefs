// SPDX-License-Identifier: MIT
#include "tools/weakens.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/status.h"
#include "tools/test_first.h"

namespace dcfs::weakens {
namespace {

// The output of a command that has to succeed, without the final newline.
absl::StatusOr<std::string> Capture(test_first::CommandRunner &runner,
                                    std::vector<std::string> argv) {
  const std::string line = absl::StrJoin(argv, " ");
  ASSIGN_OR_RETURN(test_first::CommandResult result, runner.Run(argv));
  if (result.exit_code != 0) {
    return InternalErrorBuilder() << "`" << line << "` exit "
                                  << result.exit_code << ": " << result.output;
  }
  return std::string(absl::StripTrailingAsciiWhitespace(result.output));
}

// The gtest prefixes that declare a test case: the paren in the prefix keeps
// TYPED_TEST_SUITE and TESTS out.
constexpr std::array<std::string_view, 4> kGtestPrefixes = {
    "TEST_F(", "TEST_P(", "TYPED_TEST(", "TEST("};

// The identifier at the start of `line`, consumed from it.
std::string ConsumeName(std::string_view &line) {
  size_t at = 0;
  while (at < line.size() &&
         (absl::ascii_isalnum(static_cast<unsigned char>(line[at])) ||
          line[at] == '_')) {
    ++at;
  }
  const std::string name(line.substr(0, at));
  line.remove_prefix(at);
  return name;
}

// The `start[,count]` side of a hunk header: the count is one when omitted.
bool ParseSide(std::string_view side, int &start, int &count) {
  count = 1;
  const size_t comma = side.find(',');
  if (!absl::SimpleAtoi(
          comma == std::string_view::npos ? side : side.substr(0, comma),
          &start)) {
    return false;
  }
  return comma == std::string_view::npos ||
         absl::SimpleAtoi(side.substr(comma + 1), &count);
}

// A hunk header `@@ -old[,count] +new[,count] @@`, read to the second @@.
std::optional<Hunk> ParseHunkHeader(std::string_view line) {
  const size_t space = line.find(' ', 3);  // after "@@ "
  if (space == std::string_view::npos) return std::nullopt;
  std::string_view old_side = line.substr(3, space - 3);
  std::string_view new_side = line.substr(space + 1);
  if (!absl::ConsumePrefix(&new_side, "+")) return std::nullopt;
  if (const size_t tail = new_side.find(" @@"); tail != std::string_view::npos) {
    new_side = new_side.substr(0, tail);
  }
  Hunk hunk;
  if (!absl::ConsumePrefix(&old_side, "-") ||
      !ParseSide(old_side, hunk.old_start, hunk.old_count) ||
      !ParseSide(new_side, hunk.new_start, hunk.new_count)) {
    return std::nullopt;
  }
  return hunk;
}

// Whether `path` is a BUILD file, where a removed macro call removes a test.
bool IsBuildFile(std::string_view path) {
  const std::string_view base = path.substr(path.rfind('/') + 1);
  return base == "BUILD.bazel" || base == "BUILD";
}

// The lines of the Starlark call that starts at `lines[i]`: the contiguous
// run of the same marker, to the line that closes the call's parens.
std::vector<std::string> CallLines(const std::vector<HunkLine> &lines,
                                   size_t i) {
  std::vector<std::string> call;
  int depth = 0;
  for (size_t at = i; at < lines.size(); ++at) {
    const HunkLine &line = lines[at];
    if (line.marker != lines[i].marker) break;
    call.push_back(line.text);
    for (const char c : line.text) {
      if (c == '(') ++depth;
      if (c == ')') --depth;
    }
    if (depth <= 0) break;
  }
  return call;
}

// The test identity `lines[i]` declares, or none: the gtest, Python and shell
// declarations anywhere, and a Starlark test macro call in a BUILD file, whose
// identity is its name attribute or its macro's name.
std::optional<std::string> IdentityOf(std::string_view path,
                                      const std::vector<HunkLine> &lines,
                                      size_t i) {
  const std::string_view text = lines[i].text;
  if (const std::optional<std::string> identity = GtestCase(text)) {
    return identity;
  }
  if (const std::optional<std::string> identity = PythonTest(text)) {
    return identity;
  }
  if (const std::optional<std::string> identity = ShellTest(text)) {
    return identity;
  }
  if (IsBuildFile(path)) {
    if (const std::optional<std::string> macro = StarlarkTest(text)) {
      const std::vector<std::string> call = CallLines(lines, i);
      if (const std::optional<std::string> name = NameAttribute(call)) {
        return name;
      }
      return macro;
    }
  }
  return std::nullopt;
}

// What a commit's diff does to the tests: the test cases it deletes (not
// re-added with the same name in the commit) and the expected values it
// changes (a removed assertion line paired with the added line of the same
// file that differs from it only in a literal or an operator).
std::vector<Finding> Findings(const std::vector<FileDiff> &files) {
  // The test identities the commit adds, anywhere in it.
  absl::flat_hash_set<std::string> added;
  for (const FileDiff &file : files) {
    for (const Hunk &hunk : file.hunks) {
      for (size_t i = 0; i < hunk.lines.size(); ++i) {
        const HunkLine &line = hunk.lines[i];
        if (line.marker != '+') continue;
        if (const std::optional<std::string> identity =
                IdentityOf(file.path, hunk.lines, i)) {
          added.insert(std::move(*identity));
        }
      }
    }
  }
  std::vector<Finding> findings;
  for (const FileDiff &file : files) {
    std::vector<const HunkLine *> removed_assertions;
    std::vector<const HunkLine *> added_lines;
    for (const Hunk &hunk : file.hunks) {
      for (size_t i = 0; i < hunk.lines.size(); ++i) {
        const HunkLine &line = hunk.lines[i];
        if (line.marker == '+') {
          added_lines.push_back(&line);
          continue;
        }
        if (line.marker != '-') continue;
        if (const std::optional<std::string> identity =
                IdentityOf(file.path, hunk.lines, i)) {
          if (!added.contains(*identity)) {
            findings.push_back(Finding{
                .kind = FindingKind::kDeletedTest,
                .name = std::move(*identity),
                .file = file.path,
                .line = line.old_line,
                .old_text = line.text,
            });
          }
          continue;
        }
        if (IsAssertion(line.text)) {
          removed_assertions.push_back(&line);
        }
      }
    }
    for (const HunkLine *removed : removed_assertions) {
      const std::string normalized = Normalize(removed->text);
      for (const HunkLine *add : added_lines) {
        if (Normalize(add->text) != normalized) continue;
        if (absl::StripAsciiWhitespace(add->text) ==
            absl::StripAsciiWhitespace(removed->text)) {
          continue;
        }
        findings.push_back(Finding{
            .kind = FindingKind::kChangedValue,
            .file = file.path,
            .line = removed->old_line,
            .old_text = removed->text,
            .new_text = add->text,
        });
        break;
      }
    }
  }
  return findings;
}

}  // namespace

std::optional<std::string> GtestCase(std::string_view line) {
  line = absl::StripLeadingAsciiWhitespace(line);
  if (line.starts_with("//") || line.starts_with("*")) return std::nullopt;
  for (const std::string_view prefix : kGtestPrefixes) {
    if (!absl::ConsumePrefix(&line, prefix)) continue;
    line = line.substr(0, line.find(')'));
    const size_t comma = line.find(',');
    if (comma == std::string_view::npos) continue;
    const std::string suite =
        std::string(absl::StripAsciiWhitespace(line.substr(0, comma)));
    const std::string case_name =
        std::string(absl::StripAsciiWhitespace(line.substr(comma + 1)));
    if (suite.empty() || case_name.empty()) continue;
    return absl::StrCat(suite, ".", case_name);
  }
  return std::nullopt;
}

std::optional<std::string> PythonTest(std::string_view line) {
  line = absl::StripLeadingAsciiWhitespace(line);
  if (!absl::ConsumePrefix(&line, "def ")) return std::nullopt;
  const size_t paren = line.find('(');
  if (paren == std::string_view::npos) return std::nullopt;
  const std::string name =
      std::string(absl::StripAsciiWhitespace(line.substr(0, paren)));
  if (!name.empty() && name.starts_with("test_")) return name;
  return std::nullopt;
}

std::optional<std::string> ShellTest(std::string_view line) {
  line = absl::StripLeadingAsciiWhitespace(line);
  absl::ConsumePrefix(&line, "function ");
  const std::string name = ConsumeName(line);
  line = absl::StripLeadingAsciiWhitespace(line);
  if (absl::ConsumePrefix(&line, "(")) {
    line = absl::StripLeadingAsciiWhitespace(line);
    if (!absl::ConsumePrefix(&line, ")")) return std::nullopt;
  }
  line = absl::StripLeadingAsciiWhitespace(line);
  if (!absl::ConsumePrefix(&line, "{")) return std::nullopt;
  if (name.starts_with("test_") || name.ends_with("_test")) return name;
  return std::nullopt;
}

std::optional<std::string> StarlarkTest(std::string_view line) {
  line = absl::StripLeadingAsciiWhitespace(line);
  const std::string name = ConsumeName(line);
  if (!name.empty() && name.ends_with("_test") && !line.empty() &&
      line.front() == '(') {
    return name;
  }
  return std::nullopt;
}

std::optional<std::string> NameAttribute(std::span<const std::string> lines) {
  for (const std::string &raw : lines) {
    std::string_view line = absl::StripAsciiWhitespace(raw);
    if (!absl::ConsumePrefix(&line, "name")) continue;
    line = absl::StripLeadingAsciiWhitespace(line);
    if (!absl::ConsumePrefix(&line, "=")) continue;
    line = absl::StripLeadingAsciiWhitespace(line);
    if (line.empty()) continue;
    const char quote = line.front();
    if (quote != '"' && quote != '\'') continue;
    const size_t end = line.find(quote, 1);
    if (end == std::string_view::npos) continue;
    return std::string(line.substr(1, end - 1));
  }
  return std::nullopt;
}

bool IsAssertion(std::string_view line) {
  line = absl::StripAsciiWhitespace(line);
  if (line.starts_with('"') || line.starts_with('\'')) return true;
  return absl::StrContains(line, "EXPECT_") ||
         absl::StrContains(line, "ASSERT_") ||
         absl::StrContains(line, "self.assert");
}

std::string Normalize(std::string_view text) {
  std::string out;
  size_t i = 0;
  const size_t n = text.size();
  while (i < n) {
    const char c = text[i];
    if (c == '"' || c == '\'') {
      // A string or char literal, to its closing quote: a backslash escapes
      // the next character.
      size_t j = i + 1;
      while (j < n) {
        if (text[j] == '\\') {
          j += 2;
          continue;
        }
        if (text[j] == c) break;
        ++j;
      }
      out += 'S';
      i = j < n ? j + 1 : n;
      continue;
    }
    if (absl::ascii_isdigit(static_cast<unsigned char>(c))) {
      // A numeric literal: hex, a decimal point, and the u/U/l/L/f/F
      // suffixes. A digit inside a name is the name's (the name branch
      // consumes it), so foo1 stays whole.
      size_t j = i;
      if (j + 1 < n && text[j] == '0' &&
          (text[j + 1] == 'x' || text[j + 1] == 'X')) {
        j += 2;
        while (j < n &&
               absl::ascii_isxdigit(static_cast<unsigned char>(text[j]))) {
          ++j;
        }
      } else {
        while (j < n &&
               absl::ascii_isdigit(static_cast<unsigned char>(text[j]))) {
          ++j;
        }
        if (j < n && text[j] == '.') {
          ++j;
          while (j < n &&
                 absl::ascii_isdigit(static_cast<unsigned char>(text[j]))) {
            ++j;
          }
        }
      }
      while (j < n &&
             (text[j] == 'u' || text[j] == 'U' || text[j] == 'l' ||
              text[j] == 'L' || text[j] == 'f' || text[j] == 'F')) {
        ++j;
      }
      out += 'N';
      i = j;
      continue;
    }
    if (absl::ascii_isalpha(static_cast<unsigned char>(c)) || c == '_') {
      // A name: an EXPECT_ or ASSERT_ macro normalizes to M, the rest stays.
      size_t j = i;
      while (j < n &&
             (absl::ascii_isalnum(static_cast<unsigned char>(text[j])) ||
              text[j] == '_')) {
        ++j;
      }
      const std::string_view name = text.substr(i, j - i);
      if (absl::StartsWith(name, "EXPECT_") ||
          absl::StartsWith(name, "ASSERT_")) {
        out += 'M';
      } else {
        absl::StrAppend(&out, name);
      }
      i = j;
      continue;
    }
    if (absl::ascii_isspace(static_cast<unsigned char>(c))) {
      out += ' ';
      ++i;
      continue;
    }
    out += c;
    ++i;
  }
  return std::string(absl::StripAsciiWhitespace(out));
}

std::optional<std::string> Waiver(std::string_view message) {
  message = absl::StripTrailingAsciiWhitespace(message);
  std::vector<std::string_view> lines;
  for (const std::string_view line : absl::StrSplit(message, '\n')) {
    lines.push_back(line);
  }
  // The last non-empty line, and the start of the paragraph that holds it.
  size_t last = lines.size();
  while (last > 0 &&
         absl::StripAsciiWhitespace(lines[last - 1]).empty()) {
    --last;
  }
  if (last == 0) return std::nullopt;
  size_t first = last;
  while (first > 0 && !absl::StripAsciiWhitespace(lines[first - 1]).empty()) {
    --first;
  }
  for (size_t at = first; at < last; ++at) {
    std::string_view line = lines[at];
    if (!absl::ConsumePrefix(&line, "Weakens:")) continue;
    line = absl::StripAsciiWhitespace(line);
    if (!line.empty()) return std::string(line);
  }
  return std::nullopt;
}

absl::StatusOr<std::vector<FileDiff>> ParseDiff(std::string_view diff) {
  std::vector<FileDiff> files;
  bool in_hunk = false;
  int added = 0;    // the + lines of the hunk being read, so far
  int removed = 0;  // and the - lines
  for (const std::string_view line : absl::StrSplit(diff, '\n')) {
    if (in_hunk) {
      // The hunk-line signs are read before the file-level prefixes, so a
      // removed line that says `diff --git ...` is a removal, not a file.
      if (line.size() >= 2 && line[0] == '@' && line[1] == '@') {
        const std::optional<Hunk> hunk = ParseHunkHeader(line);
        if (!hunk.has_value()) {
          return InternalErrorBuilder()
                 << "unreadable hunk header of git diff: " << line;
        }
        files.back().hunks.push_back(std::move(*hunk));
        added = 0;
        removed = 0;
        continue;
      }
      if (line.empty()) continue;  // the end of the diff, not a hunk line
      const char marker = line.front();
      if (marker == '-' || marker == '+' || marker == ' ' || marker == '\\') {
        if (marker != '\\') {  // `\ No newline at end of file`
          HunkLine hunk_line;
          hunk_line.marker = marker;
          hunk_line.text = std::string(line.substr(1));
          Hunk &hunk = files.back().hunks.back();
          if (marker == '-') {
            hunk_line.old_line = hunk.old_start + removed;
            ++removed;
          } else if (marker == '+') {
            hunk_line.new_line = hunk.new_start + added;
            ++added;
          } else {
            hunk_line.old_line = hunk.old_start + removed;
            hunk_line.new_line = hunk.new_start + added;
            ++added;
            ++removed;
          }
          hunk.lines.push_back(std::move(hunk_line));
        }
        continue;
      }
      in_hunk = false;  // a file-level line ends the hunk
    }
    if (absl::StartsWith(line, "diff --git ")) {
      // The path is the line's last word, without its b/ prefix.
      std::string_view path = line.substr(line.rfind(' ') + 1);
      absl::ConsumePrefix(&path, "b/");
      files.push_back(FileDiff{.path = std::string(path)});
      continue;
    }
    if (absl::StartsWith(line, "deleted file mode")) {
      if (!files.empty()) files.back().deleted = true;
      continue;
    }
    if (line.starts_with("@@ ")) {
      if (files.empty()) {
        return InternalErrorBuilder()
               << "a hunk before any file of git diff: " << line;
      }
      const std::optional<Hunk> hunk = ParseHunkHeader(line);
      if (!hunk.has_value()) {
        return InternalErrorBuilder()
               << "unreadable hunk header of git diff: " << line;
      }
      files.back().hunks.push_back(std::move(*hunk));
      in_hunk = true;
      added = 0;
      removed = 0;
      continue;
    }
    // The rest of the file-level lines (index, ---, +++, new file mode, ...)
    // name no line.
  }
  return files;
}

bool Report::Accepted() const {
  return absl::c_all_of(commits, [](const Commit &commit) {
    return commit.Accepted();
  });
}

absl::StatusOr<Report> Check(test_first::CommandRunner &runner,
                             const Options &options) {
  if (options.first.empty() || options.last.empty()) {
    return InvalidArgumentErrorBuilder()
           << "the slice's commits must be named (Options::first and "
              "Options::last)";
  }
  Report report;
  ASSIGN_OR_RETURN(
      report.first,
      Capture(runner, {"git", "rev-parse", "--verify",
                       absl::StrCat(options.first, "^{commit}")}));
  ASSIGN_OR_RETURN(
      report.last,
      Capture(runner, {"git", "rev-parse", "--verify",
                       absl::StrCat(options.last, "^{commit}")}));
  ASSIGN_OR_RETURN(
      std::string listed,
      Capture(runner, {"git", "rev-list", "--reverse",
                       absl::StrCat(report.first, "..", report.last)}));
  std::vector<std::string> ids = {report.first};
  for (const std::string_view id :
       absl::StrSplit(listed, '\n', absl::SkipEmpty())) {
    ids.push_back(std::string(id));
  }
  for (const std::string &id : ids) {
    ASSIGN_OR_RETURN(
        std::string diff,
        Capture(runner, {"git", "diff-tree", "-p", "-U0", "--no-commit-id",
                         "--no-renames", "--root", id}));
    ASSIGN_OR_RETURN(std::vector<FileDiff> files, ParseDiff(diff));
    std::vector<Finding> findings = Findings(files);
    if (findings.empty()) continue;
    ASSIGN_OR_RETURN(std::string message,
                     Capture(runner, {"git", "log", "-1", "--format=%B", id}));
    Commit commit;
    commit.id = id;
    commit.findings = std::move(findings);
    commit.waiver = Waiver(message);
    report.commits.push_back(std::move(commit));
  }
  return report;
}

std::string FormatReport(const Report &report) {
  const auto short_id = [](const std::string &id) {
    return id.substr(0, id.size() < 12 ? id.size() : 12);
  };
  std::string text = absl::StrCat(
      "weakens: ", report.Accepted() ? "ACCEPTED" : "REJECTED",
      "\nslice: ", short_id(report.first), "..", short_id(report.last), "\n");
  if (report.commits.empty()) {
    absl::StrAppend(&text, "no findings\n");
    return text;
  }
  for (const Commit &commit : report.commits) {
    absl::StrAppend(&text, "commit ", short_id(commit.id), ":\n");
    for (const Finding &finding : commit.findings) {
      if (finding.kind == FindingKind::kDeletedTest) {
        absl::StrAppend(&text, "  deleted test case: ", finding.name, " at ",
                        finding.file, ":", finding.line, "\n    - ",
                        finding.old_text, "\n");
      } else {
        absl::StrAppend(&text, "  changed expected value at ", finding.file,
                        ":", finding.line, "\n    - ", finding.old_text,
                        "\n    + ", finding.new_text, "\n");
      }
    }
    if (commit.waiver.has_value()) {
      absl::StrAppend(&text, "  Weakens: ", *commit.waiver, "\n");
    }
  }
  return text;
}

}  // namespace dcfs::weakens
