// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The waivers of a test that stopped running: how a `Weakens:` line of a
// commit gives one, and what its words alone show to be wrong with it. The
// weakens check (weakens.h), and so the commit-msg hook, refuses those; the
// history gate (history_gate.h, JudgeLostTest) reads the same grammar and
// judges the rest against the tests that run.
#ifndef DCFS_TOOLS_WEAKENS_WAIVER_H_
#define DCFS_TOOLS_WEAKENS_WAIVER_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// One `Weakens:` entry of a commit of the range: the whole of what the author
// wrote after `Weakens:` (weakens_lines.h), and the commit's own date, in the
// author's zone (`git log --format=%as`), as YYYY-MM-DD.
struct WeakensEntry {
  std::string text;
  std::string date;
};

// The shape of an entry that can waive tests: `LABEL[, LABEL...]: REASON`, the
// labels (`//pkg:name`) separated by commas or spaces and ended by the colon
// after the last, REASON the rest. Nothing for an entry without that shape.
struct ParsedWeakens {
  std::vector<std::string> labels;
  std::string reason;
};
std::optional<ParsedWeakens> ParseWeakensEntry(std::string_view text);

// Whether the entry `text` gives a label a reason of the three below but does
// not begin with it (`FILE //a:t: moved to //x:t`): it can waive no test,
// whatever the run set says.
bool MisplacedWaiver(std::string_view text);

// An entry that is written as a waiver and can waive no test, by its words
// alone.
struct UnusableWaiver {
  size_t entry = 0;  // its index
  std::string problem;
};

// The entries that are misplaced (MisplacedWaiver), and those whose reason is
// one of the three of WaiverProblem (history_gate.h) but breaks its
// form, or gives a test file as the subject: no list of tests is needed to say
// so. Judged only where the words are surely a waiver's (`moved to` a label,
// `russ` and a year), since prose of a living test may begin alike; and not
// where another entry of a sound form names every one of its labels.
// JudgeLostTest judges all of them again, with the run set.
std::vector<UnusableWaiver> UnusableWaivers(
    const std::vector<WeakensEntry> &entries);

// The words of a refusal that say how to waive a test, the grammar exactly.
std::string_view WaiverGrammar();

// Whether `word` is a label: `//pkg:name`, one colon, a name after it.
bool IsLabel(std::string_view word);

// The word that starts the rest of a reason, without the comma that ends it,
// and whether what follows it is allowed: nothing, or `, WHY` (the comma is
// the word's).
struct NamedInReason {
  std::string_view word;
  bool well_formed = false;
};
NamedInReason NamedWord(std::string_view rest);

// The problems of how the three reasons are written, `rest` being what follows
// the form's words; empty when there is none. The gate asks more of a reason
// than these (WaiverProblem).
std::string MovedFormProblem(std::string_view form, std::string_view rest);
// Or of a path that is a test by its name alone.
std::string DeletedFormProblem(std::string_view rest);
// `russ DATE: "WORDS"`: a real date, not after `date`, and words.
std::string RussProblem(std::string_view rest, std::string_view date);

}  // namespace dcfs

#endif  // DCFS_TOOLS_WEAKENS_WAIVER_H_
