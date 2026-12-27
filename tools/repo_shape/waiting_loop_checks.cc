// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/waiting_loop_checks.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/comment_text.h"
#include "tools/repo_shape/known_counts.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/repo_shape/waiting_loops.h"

namespace dcfs {
namespace {

constexpr Literal kKnownLoops = "tools/repo_shape_waiting_loops.txt";
constexpr Rule kNoRetryLoops("docs/rules/style/no-retry-loops.md");

bool IsShell(std::string_view path) {
  return path.ends_with(".sh") || path.ends_with(".sh.tpl") ||
         path == "test/qemu/guest/init";
}

bool IsRead(std::string_view path) {
  return IsShell(path) || IsCxxFile(path) || path.ends_with(".c") ||
         path.ends_with(".py");
}

// Whether the comment `text` excuses `loop`.
bool Excuses(std::string_view text, const WaitingLoop &loop) {
  static const absl::NoDestructor<RE2> kExcuse(
      R"(retry loop approved,\s*russ,\s*20\d\d-\d\d-\d\d|\bunknowable:\s*\S)");
  static const absl::NoDestructor<RE2> kCannotSignal(
      R"(\bcannot signal:\s*\S)");
  return RE2::PartialMatch(text, *kExcuse) ||
         (!loop.counts_attempts && RE2::PartialMatch(text, *kCannotSignal));
}

// Whether a comment inside `loop`, or in the lines of comment directly above
// it, excuses it.
bool IsExcused(const WaitingLoop &loop, const CommentLines &comments) {
  auto inside = comments.lower_bound(loop.first_line);
  for (auto line = inside;
       line != comments.end() && line->first <= loop.last_line; ++line) {
    if (Excuses(line->second.text, loop)) return true;
  }
  for (int above = loop.first_line - 1;; --above) {
    auto line = comments.find(above);
    if (line == comments.end() || !line->second.alone) return false;
    if (Excuses(line->second.text, loop)) return true;
  }
}

// The loops of `file` that need an excuse and have none. With `may_sleep`, a
// loop needs none for its sleeps.
std::vector<WaitingLoop> UnexcusedLoops(const SourceFile &file,
                                        bool may_sleep) {
  // The language is read off the name.
  std::string name = IsShell(file.path) ? "script.sh" : file.path;
  std::string code = CodeOf(name, file.text);
  std::vector<WaitingLoop> loops;
  if (IsShell(file.path)) {
    loops = ShellWaitingLoops(code, WithoutCommentsOf(name, file.text));
  } else if (file.path.ends_with(".py")) {
    loops = PythonWaitingLoops(code);
  } else {
    loops = CxxWaitingLoops(code);
  }
  std::vector<WaitingLoop> unexcused;
  if (loops.empty()) return unexcused;
  CommentLines comments = ReadComments(name, file.text);
  for (WaitingLoop loop : loops) {
    if (may_sleep) loop.sleeps = false;
    if (!loop.sleeps && !loop.counts_attempts) continue;
    if (!IsExcused(loop, comments)) unexcused.push_back(loop);
  }
  return unexcused;
}

Refusal OfLoop(std::string_view path, const WaitingLoop &loop, int known) {
  std::string_view what = "counts attempts (a retry budget)";
  if (loop.sleeps) {
    what = loop.counts_attempts
               ? "sleeps (a timer) and counts attempts (a retry budget)"
               : "sleeps (a timer)";
  }
  std::string beyond =
      known == 0 ? ""
                 : absl::StrCat(", and the file has more such loops than the ",
                                known, " that ", kKnownLoops.view(), " counts");
  return {
      Phrase::About(absl::StrCat(path, ":", loop.first_line), "loop ", what,
                    beyond),
      Phrase("wait on the event instead; a loop that must stay says why in a "
             "comment on it: `retry loop approved, russ, YYYY-MM-DD: WHY` in "
             "russ's words, `unknowable: SOURCE`, or, if it only sleeps, "
             "`cannot signal: WHAT` and what the interval bounds"),
      kNoRetryLoops};
}

}  // namespace

std::vector<Refusal> WaitingLoopsExcused(const SourceTree &tree) {
  absl::btree_set<std::string> carried = UnmodifiedCopies(tree);
  FileCounts sleeps = ListedCounts(tree, "tools/repo_shape_sleeps.txt");
  FileCounts known = ListedCounts(tree, kKnownLoops.view());
  FileCounts counts;
  std::vector<Refusal> refusals;
  for (const SourceFile &file :
       FilesOf(tree, [&carried](std::string_view path) {
         return IsRead(path) && !carried.contains(path);
       })) {
    std::vector<WaitingLoop> loops =
        UnexcusedLoops(file, sleeps.contains(file.path));
    if (loops.empty()) continue;
    auto listed = known.find(file.path);
    int allowed = listed == known.end() ? 0 : listed->second;
    int count = static_cast<int>(loops.size());
    counts[file.path] = std::min(count, allowed);
    if (count <= allowed) continue;
    for (const WaitingLoop &loop : loops) {
      refusals.push_back(OfLoop(file.path, loop, allowed));
    }
  }
  // What is left to compare is what the list has too much.
  std::vector<Refusal> stale =
      CompareCounts(tree, counts,
                    {.list = kKnownLoops,
                     .what = "loop(s) that sleep or count attempts",
                     .fix = "wait on the event instead",
                     .rule = kNoRetryLoops});
  refusals.insert(refusals.end(), stale.begin(), stale.end());
  return refusals;
}

}  // namespace dcfs
