// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/weakens_lists.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "tools/test_needs_vocabulary.h"
#include "weakens/weakens.h"

namespace dcfs {
namespace {

constexpr std::string_view kGuestDirectory = "test/qemu/guest";
constexpr std::string_view kNeedsFile = "test/qemu/test_needs.txt";
constexpr std::string_view kBaselineFile = "third_party/pynfs/baseline.txt";
constexpr std::string_view kProvidedFile = "test/qemu/uml_provides.txt";
constexpr std::string_view kExtProvidedFile = "test/qemu/uml_ext_provides.txt";
constexpr std::string_view kOptionsFile = "test/qemu/need_kernel_config.txt";
constexpr std::string_view kTransactionsFile = "dcfs/transaction_counts.txt";

// How a kind of file reads its lines and what it counts as a loosening.
enum class Kind {
  kNone,      // not an expectation file
  kBudget,    // `OP KIND MAX`: a raised MAX or a removed line
  kCount,     // `SHARD N`: a lowered N or a removed line
  kWord,      // the first word is the entry: an added entry
  kRegex,     // the raw line is the entry (a regex): an added or changed line
  kBaseline,  // the text before the bar is the entry: an added entry
  kNotRun,    // the first word is the entry: an added entry or a new reason
  kNeeds,     // `LABEL | NEED | EVIDENCE`: an added or removed row
  kProvided,  // `NEED | WHY`: an added need
  kOptions,   // `NEED | OPTIONS | SOURCE`: a removed row or option
  kGolden,    // a line is the entry: an added or a removed line
  kTransactions,  // `CASE TRANSACTIONS COMMITS`: a raised number, a removed
                  // case
  kExpected  // `BUILD | STEP | METRIC | VALUE`: a grown value, a removed row
};

constexpr std::string_view kWordSuffixes[] = {".expected_failures",
                                              ".excluded",
                                              ".slow",
                                              ".backing_failures",
                                              ".backing_divergences",
                                              ".expected_divergences"};

bool EndsWithAny(std::string_view name, std::span<const std::string_view> s) {
  return absl::c_any_of(
      s, [&](std::string_view suffix) { return name.ends_with(suffix); });
}

Kind KindOfGuestFile(std::string_view name) {
  if (name == "pjdfstest.checks") return Kind::kCount;
  if (name.ends_with("_budgets.txt")) return Kind::kBudget;
  if (name == "xfstests.skipped_reasons") return Kind::kRegex;
  if (name == "sync_point.golden") return Kind::kGolden;
  if (name.ends_with(".expected")) return Kind::kExpected;
  if (name.ends_with(".notrun")) return Kind::kNotRun;
  return EndsWithAny(name, kWordSuffixes) ? Kind::kWord : Kind::kNone;
}

Kind KindOf(std::string_view path) {
  if (path == kNeedsFile) return Kind::kNeeds;
  if (path == kBaselineFile) return Kind::kBaseline;
  if (path == kProvidedFile || path == kExtProvidedFile) {
    return Kind::kProvided;
  }
  if (path == kOptionsFile) return Kind::kOptions;
  if (path == kTransactionsFile) return Kind::kTransactions;
  size_t slash = path.rfind('/');
  if (slash == std::string_view::npos ||
      path.substr(0, slash) != kGuestDirectory) {
    return Kind::kNone;
  }
  return KindOfGuestFile(path.substr(slash + 1));
}

// Budgets (test/qemu/guest/*_budgets.txt, `OP KIND MAX`: the most a measured
// cost may be) and counts (test/qemu/guest/pjdfstest.checks, `SHARD N`: the
// checks a shard must run) are read whole, before and after the commit. A
// RAISED budget or a LOWERED count, or a removed line of either, is a finding;
// the other direction and an added line are not.

// A line of a file, read: what it is called, the number or the reason it
// carries, and where it is.
struct Entry {
  std::string key;
  int64_t number = 0;
  int64_t second = 0;  // the number before the last, when a line has two
  std::string reason = {};
  std::string text = {};  // the line, without the whitespace at its ends
  int line = 0;
  bool unread = false;  // a line of a counts file that is not a count
  std::vector<std::string> options = {};  // the CONFIG_ words of a kernel row
};

// The words of `text` that come before a comment's `#`.
std::vector<std::string_view> Words(std::string_view text) {
  std::vector<std::string_view> words;
  for (std::string_view word :
       absl::StrSplit(text, absl::ByAnyChar(" \t"), absl::SkipEmpty())) {
    if (word.starts_with('#')) break;
    words.push_back(word);
  }
  return words;
}

// `OP KIND MAX` (a budget), `SHARD N` (a count) or `CASE TRANSACTIONS COMMITS`
// (the second of two numbers is `second`): the name is the words before the
// last `numbers` words, which are numbers.
std::optional<Entry> NumberedEntry(std::string_view text, size_t words_count,
                                   size_t numbers = 1) {
  std::vector<std::string_view> words = Words(text);
  Entry entry;
  if (words.size() < words_count ||
      !absl::SimpleAtoi(words[words_count - numbers], &entry.number) ||
      (numbers > 1 &&
       !absl::SimpleAtoi(words[words_count - 1], &entry.second))) {
    return std::nullopt;
  }
  words.resize(words_count - numbers);
  entry.key = absl::StrJoin(words, " ");
  return entry;
}

// Needs (test/qemu/test_needs.txt, `LABEL | NEED | EVIDENCE`): the row is a
// person's claim of what the test needs, so an ADDED row (the test stays off
// an environment) and a REMOVED one (it runs where it was held to check most:
// without smp, kvm or real_time) are both findings. The needs
// //tools:test_needs_test derives both ways (and cpus_faster, which that test
// holds to the CPU count) are held by it, and are none. A changed need is a
// removal and an addition. An added row of a label the commit adds as a
// target (its BUILD file's literal `name`) is none: the test ran nowhere
// before.
std::optional<Entry> NeedsEntry(std::string_view text) {
  std::vector<std::string_view> fields =
      absl::StrSplit(text, '|', absl::SkipEmpty());
  constexpr size_t kLabelAndNeed = 2;
  if (fields.size() < kLabelAndNeed) return std::nullopt;
  std::string_view label = absl::StripAsciiWhitespace(fields[0]);
  std::string need(absl::StripAsciiWhitespace(fields[1]));
  if (IsDerivedBothWays(need) || need == "cpus_faster") {
    return std::nullopt;
  }
  return Entry{.key = absl::StrCat(label, " | ", need)};
}

// A row of test/qemu/need_kernel_config.txt, `NEED | OPTIONS | SOURCE`: the
// options of the need's kernel are checked in a built .config, so a removed
// row or a CONFIG_ option dropped from one asks less of a kernel.
std::optional<Entry> OptionsEntry(std::string_view text) {
  std::vector<std::string_view> fields = absl::StrSplit(text, '|');
  constexpr size_t kNeedAndOptions = 2;
  if (fields.size() < kNeedAndOptions) return std::nullopt;
  Entry entry{.key = std::string(absl::StripAsciiWhitespace(fields[0]))};
  for (std::string_view word :
       absl::StrSplit(fields[1], absl::ByAnyChar(" \t"), absl::SkipEmpty())) {
    if (word.starts_with("CONFIG_")) entry.options.emplace_back(word);
  }
  return entry;
}

// A line of dcfs/transaction_counts.txt is exactly a case that is not a
// number and two numbers.
std::optional<Entry> TransactionEntry(std::string_view text) {
  constexpr size_t kCaseAndTwoNumbers = 3;
  constexpr size_t kTwoNumbers = 2;
  std::vector<std::string_view> words = Words(text);
  int64_t ignored = 0;
  if (words.size() != kCaseAndTwoNumbers ||
      absl::SimpleAtoi(words[0], &ignored)) {
    return std::nullopt;
  }
  return NumberedEntry(text, kCaseAndTwoNumbers, kTwoNumbers);
}

// A row of test/qemu/guest/*.expected, `BUILD | STEP | METRIC | VALUE`: the
// first three fields are the name. A VALUE that is a number is `number`; any
// other is the `reason` (and `second` is 1), which can only stay the same.
std::optional<Entry> ExpectedEntry(std::string_view text) {
  constexpr size_t kNameFields = 3;
  std::vector<std::string_view> fields = absl::StrSplit(text, " | ");
  if (fields.size() != kNameFields + 1) return std::nullopt;
  Entry entry{.key = absl::StrJoin(fields.begin(), fields.begin() + kNameFields,
                                   " | ")};
  std::string_view value = absl::StripAsciiWhitespace(fields[kNameFields]);
  if (!absl::SimpleAtoi(value, &entry.number)) {
    entry.reason = std::string(value);
    entry.second = 1;
  }
  return entry;
}

std::optional<Entry> ParseLine(Kind kind, std::string_view text) {
  constexpr size_t kBudgetWords = 3;
  constexpr size_t kCountWords = 2;
  switch (kind) {
    case Kind::kBudget:
      return NumberedEntry(text, kBudgetWords);
    case Kind::kCount:
      return NumberedEntry(text, kCountWords);
    case Kind::kTransactions:
      return TransactionEntry(text);
    case Kind::kExpected:
      return ExpectedEntry(text);
    case Kind::kNeeds:
      return NeedsEntry(text);
    case Kind::kOptions:
      return OptionsEntry(text);
    case Kind::kRegex:
    case Kind::kGolden:
      return Entry{.key = std::string(text)};
    case Kind::kBaseline: {
      std::vector<std::string_view> words = absl::StrSplit(
          text.substr(0, text.find(" | ")), ' ', absl::SkipEmpty());
      return Entry{.key = absl::StrJoin(words, " ")};
    }
    default: {
      std::vector<std::string_view> words = absl::StrSplit(
          text, absl::MaxSplits(absl::ByAnyChar(" \t"), 1), absl::SkipEmpty());
      std::string reason;
      if (words.size() > 1) {
        reason = std::string(absl::StripAsciiWhitespace(words[1]));
      }
      return Entry{.key = std::string(words[0]), .reason = std::move(reason)};
    }
  }
}

// The entry a line of a file is, with its text and line number; none for a
// blank line, a comment or a line of no entry. `unread` is set on the line of
// a transaction counts file that cannot be read or repeats a case; `seen`
// counts the lines of each name so far.
std::optional<Entry> ReadLine(Kind kind, std::string_view raw, int line,
                              absl::flat_hash_map<std::string, int> &seen) {
  std::optional<Entry> entry;
  std::string_view text = absl::StripAsciiWhitespace(raw);
  if (text.empty() || text.starts_with('#')) return entry;
  if (kind == Kind::kRegex) text = raw;
  entry = ParseLine(kind, text);
  bool counts = kind == Kind::kTransactions;
  bool unreadable = counts && !entry.has_value();
  if (unreadable) entry = Entry{.key = std::string(Words(text)[0])};
  if (!entry.has_value() || entry->key.empty()) {
    entry.reset();
    return entry;
  }
  int again = seen[entry->key]++;
  if (kind == Kind::kGolden && again > 0) {
    absl::StrAppend(&entry->key, " [", again + 1, "]");
  }
  entry->text = std::string(text);
  entry->line = line;
  entry->unread = unreadable || (counts && again > 0);
  return entry;
}

// The entries of a file, in file order; a later line of the same name
// replaces an earlier one. A regex file's lines are read raw (the runner uses
// them as they are, a trailing space included); a golden's repeated line is
// an entry each time. In a transaction counts file a line that cannot be read
// and a repeated case (the first is kept) go to `unread`, keyed by the line's
// first word.
std::vector<Entry> ReadEntries(Kind kind, std::string_view contents,
                               std::vector<Entry> *unread = nullptr) {
  std::vector<Entry> entries;
  absl::flat_hash_map<std::string, int> seen;
  int line = 0;
  for (std::string_view raw : absl::StrSplit(contents, '\n')) {
    std::optional<Entry> entry = ReadLine(kind, raw, ++line, seen);
    if (!entry.has_value()) continue;
    if (!entry->unread) {
      entries.push_back(*std::move(entry));
    } else if (unread != nullptr) {
      unread->push_back(*std::move(entry));
    }
  }
  return entries;
}

using EntryMap = absl::flat_hash_map<std::string, const Entry *>;

EntryMap Index(const std::vector<Entry> &entries) {
  EntryMap map;
  for (const Entry &entry : entries) map[entry.key] = &entry;
  return map;
}

WeakensFinding Loosening(const FileDiff &file, const Entry &entry,
                         const Entry *before, const Entry *after,
                         std::string_view rule) {
  return WeakensFinding{.kind = WeakensFindingKind::kLoosened,
                        .name = entry.key,
                        .file = file.path,
                        .line = entry.line,
                        .old_text = before == nullptr ? "" : before->text,
                        .new_text = after == nullptr ? "" : after->text,
                        .rule = std::string(rule)};
}

// Lists of tests allowed to fail, not run, be excluded or be slow
// (test/qemu/guest/*.expected_failures, *.excluded, *.slow, *.backing_failures,
// *.backing_divergences, *.expected_divergences, *.notrun,
// third_party/pynfs/baseline.txt) and test/qemu/uml_provides.txt and
// uml_ext_provides.txt: an ADDED entry is a finding (one moved from another
// list is added to this one); a removed one is not, since the test must now
// pass. The raw lines of xfstests.skipped_reasons are regexes, so any ADDED
// or changed line is a finding (a widened regex cannot be told from another). A
// reason is free text, but a *.notrun reason is compared by the runner
// (guest/xfstests_lists.h), so a CHANGED one is a finding. A golden
// (guest/sync_point.golden) is judged like an assertion: any added or removed
// line is a finding.

// A budget raised or removed, a count lowered or removed, going through the
// old entries.
void HeldLessFindings(Kind kind, const FileDiff &file,
                      const std::vector<Entry> &old_entries,
                      const EntryMap &now, std::vector<WeakensFinding> &out) {
  bool budget = kind == Kind::kBudget;
  for (const Entry &was : old_entries) {
    auto at = now.find(was.key);
    const Entry *is = at == now.end() ? nullptr : at->second;
    if (is == nullptr) {
      out.push_back(Loosening(
          file, was, &was, nullptr,
          budget ? "a removed budget line: the cost it held is no longer held"
                 : "a removed count line: the checks it required are no "
                   "longer required"));
    } else if (budget ? is->number > was.number : is->number < was.number) {
      out.push_back(Loosening(
          file, *is, &was, is,
          budget ? "a raised budget: the measured cost may now be higher"
                 : "a lowered count: fewer checks are now required"));
    }
  }
}

// A case of dcfs/transaction_counts.txt (`CASE TRANSACTIONS COMMITS`: the
// exact SQLite transactions and write commits the daemon makes serving that
// request) with a raised number, or removed, going through the old entries.
// A new line that cannot be read as a count (not a case and two numbers, or
// a case already given) is a finding too, and stands for the case it names.
void CountFindings(const FileDiff &file, const std::vector<Entry> &old_entries,
                   const EntryMap &now, const std::vector<Entry> &unread,
                   std::vector<WeakensFinding> &out) {
  absl::flat_hash_set<std::string> unreadable;
  for (const Entry &entry : unread) unreadable.insert(entry.key);
  for (const Entry &was : old_entries) {
    auto at = now.find(was.key);
    const Entry *is = at == now.end() ? nullptr : at->second;
    if (is == nullptr && !unreadable.contains(was.key)) {
      out.push_back(Loosening(
          file, was, &was, nullptr,
          "a removed case: the transactions and commits of this request "
          "are no longer pinned"));
    } else if (is != nullptr &&
               (is->number > was.number || is->second > was.second)) {
      out.push_back(Loosening(
          file, *is, &was, is,
          "a raised count: the daemon may now make more transactions or "
          "commits serving this request"));
    }
  }
  for (const Entry &entry : unread) {
    out.push_back(Loosening(
        file, entry, nullptr, &entry,
        "a line that cannot be read as a count (a case, its transactions "
        "and its commits, each case once): it would drop out of the "
        "comparison"));
  }
}

// Expected numbers (test/qemu/guest/*.expected: what a deterministic guest's
// requests and virtual milliseconds were, per build): a GROWN number (more
// requests, more milliseconds), a changed value that is no number, or a
// removed row is a finding; a shrunk number and an added row (a step or a
// build) are not.
void ExpectedFindings(const FileDiff &file,
                      const std::vector<Entry> &old_entries,
                      const EntryMap &now, std::vector<WeakensFinding> &out) {
  for (const Entry &was : old_entries) {
    auto at = now.find(was.key);
    const Entry *is = at == now.end() ? nullptr : at->second;
    if (is == nullptr) {
      out.push_back(Loosening(file, was, &was, nullptr,
                              "a removed expected row: what it held is no "
                              "longer held"));
    } else if (was.second == 1 || is->second == 1
                   ? was.second != is->second || was.reason != is->reason
                   : is->number > was.number) {
      out.push_back(Loosening(
          file, *is, &was, is,
          "a grown expected number (or a changed value that is no number): "
          "the guest may now do more than it did"));
    }
  }
}

std::string_view AddedRule(Kind kind) {
  switch (kind) {
    case Kind::kNeeds:
      return "an added need row: a claim that keeps the test off an "
             "environment";
    case Kind::kProvided:
      return "an added need that the UML guest is now claimed to provide";
    case Kind::kGolden:
      return "an added or changed golden line: the expected output differs";
    case Kind::kRegex:
      return "an added or changed regex of good reasons for not running (the "
             "runner uses the raw line)";
    default:
      break;
  }
  if (kind == Kind::kBaseline) {
    return "an entry added to a list of failures the runner accepts";
  }
  return "an entry added to a list of tests allowed to fail, not run, be "
         "excluded or be slow";
}

// A need row or a golden line that is gone, going through the old entries.
void RemovedFindings(Kind kind, const FileDiff &file,
                     const std::vector<Entry> &old_entries, const EntryMap &now,
                     std::vector<WeakensFinding> &out) {
  for (const Entry &was : old_entries) {
    if (now.contains(was.key)) continue;
    out.push_back(Loosening(
        file, was, &was, nullptr,
        kind == Kind::kNeeds
            ? "a removed need row: the test may now run where its need was "
              "not provided, or without it"
            : "a removed golden line: the expected output differs"));
  }
}

// A row of the kernel configuration of the needs that is gone or has lost an
// option.
void OptionFindings(const FileDiff &file, const std::vector<Entry> &old_entries,
                    const EntryMap &now, std::vector<WeakensFinding> &out) {
  for (const Entry &was : old_entries) {
    auto at = now.find(was.key);
    const Entry *is = at == now.end() ? nullptr : at->second;
    bool dropped =
        is != nullptr && absl::c_any_of(was.options, [&](const auto &option) {
          return !absl::c_linear_search(is->options, option);
        });
    if (is == nullptr || dropped) {
      out.push_back(Loosening(
          file, was, &was, is,
          is == nullptr
              ? "a removed need row: a kernel is no longer held to its options"
              : "an option dropped from a need: a kernel is held to less"));
    }
  }
}

// An entry added to a list, or (a not-run list) one whose reason changed,
// going through the new entries.
void AddedFindings(Kind kind, const FileDiff &file,
                   const std::vector<Entry> &new_entries, const EntryMap &was,
                   std::vector<WeakensFinding> &out) {
  for (const Entry &is : new_entries) {
    auto at = was.find(is.key);
    if (at == was.end()) {
      out.push_back(Loosening(file, is, nullptr, &is, AddedRule(kind)));
    } else if (kind == Kind::kNotRun && at->second->reason != is.reason) {
      out.push_back(Loosening(
          file, is, at->second, &is,
          "a changed reason of a not-run entry: the runner holds the reason, "
          "and a good reason leaves the test out of a landing's shards"));
    }
  }
}

}  // namespace

bool IsListFile(std::string_view path) { return KindOf(path) != Kind::kNone; }

std::vector<WeakensFinding> ListFindings(
    const FileDiff &file,
    const absl::flat_hash_set<std::string> &added_targets) {
  Kind kind = KindOf(file.path);
  std::vector<WeakensFinding> findings;
  if (kind == Kind::kNone) return findings;
  std::vector<Entry> was = ReadEntries(kind, file.old_contents);
  std::vector<Entry> unread;
  std::vector<Entry> is = ReadEntries(kind, file.new_contents, &unread);
  if (kind == Kind::kTransactions) {
    CountFindings(file, was, Index(is), unread, findings);
  } else if (kind == Kind::kExpected) {
    ExpectedFindings(file, was, Index(is), findings);
  } else if (kind == Kind::kBudget || kind == Kind::kCount) {
    HeldLessFindings(kind, file, was, Index(is), findings);
  } else if (kind == Kind::kOptions) {
    OptionFindings(file, was, Index(is), findings);
  } else {
    if (kind == Kind::kNeeds || kind == Kind::kGolden) {
      RemovedFindings(kind, file, was, Index(is), findings);
    }
    if (kind == Kind::kNeeds) {
      // A row of a test the commit adds keeps it off no environment it ran
      // in before (a new target's attributes are no finding either).
      std::erase_if(is, [&](const Entry &entry) {
        return added_targets.contains(
            entry.key.substr(0, entry.key.find(" | ")));
      });
    }
    AddedFindings(kind, file, is, Index(was), findings);
  }
  return findings;
}

bool ListJudge::Reads(std::string_view path) const { return IsListFile(path); }

std::vector<WeakensFinding> ListJudge::Findings(
    const FileDiff &file,
    const absl::flat_hash_set<std::string> &added_targets) const {
  return ListFindings(file, added_targets);
}

}  // namespace dcfs
