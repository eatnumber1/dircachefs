// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/sibylfs_report.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"

namespace dcfs {
namespace {

// The exit statuses guest/sibylfs.sh reads (sibylfs_report.h).
constexpr int kFailed = 1;
constexpr int kSuiteInsane = 2;
constexpr int kUnreadable = 3;

constexpr int kAccepted = 0;
constexpr int kNoVerdict = 2;
// The fields of a verdicts line: script, dcfs verdict, backing verdict.
constexpr size_t kVerdictFields = 3;

bool IsLowerLetter(char c) { return c >= 'a' && c <= 'z'; }

std::string Pass(std::string_view name) {
  return absl::StrCat("TEST ", name, " PASS");
}

std::string Fail(std::string_view name, std::string_view reason) {
  return absl::StrCat("TEST ", name, " FAIL (", reason, ")");
}

// The files' lines, without the final newline's empty piece.
std::vector<std::string> Lines(std::string_view file) {
  std::vector<std::string> lines = absl::StrSplit(file, '\n');
  if (!lines.empty() && lines.back().empty()) lines.pop_back();
  return lines;
}

// The scripts of `verdicts` for which `keep` holds, sorted.
template <typename Predicate>
std::vector<std::string> Scripts(const std::vector<SibylfsVerdict> &verdicts,
                                 Predicate keep) {
  std::vector<std::string> scripts;
  for (const SibylfsVerdict &verdict : verdicts) {
    if (keep(verdict)) scripts.push_back(verdict.script);
  }
  absl::c_sort(scripts);
  return scripts;
}

// sibylfs-suite-sane: a run in which the model rejects or cannot judge most
// traces of the backing file system proves nothing, so every dcfs rejection
// would be a backing rejection too. Fails if no script ran, if any trace got
// no verdict (a fs_test_posix that died before it wrote a trace leaves an
// empty file, which the checker cannot parse), or if the model allows fewer
// than half of the backing file system's traces.
bool SuiteSane(std::string_view fstype,
               const std::vector<SibylfsVerdict> &verdicts,
               SibylfsReport &report) {
  size_t total = verdicts.size();
  auto unjudged =
      static_cast<size_t>(absl::c_count_if(verdicts, [](const auto &verdict) {
        return verdict.dcfs == kNoVerdict || verdict.backing == kNoVerdict;
      }));
  auto accepted =
      static_cast<size_t>(absl::c_count_if(verdicts, [](const auto &verdict) {
        return verdict.backing == kAccepted;
      }));
  if (total > 0 && unjudged == 0 && accepted * 2 >= total) {
    report.lines.push_back(Pass("sibylfs-suite-sane"));
    return true;
  }
  report.lines.push_back(Fail(
      "sibylfs-suite-sane",
      absl::StrCat("the model allowed ", accepted, " of ", total, " traces of ",
                   fstype, " directly (", unjudged,
                   " without a verdict): the tooling in the guest is broken, "
                   "so no dcfs rejection can be told apart from it (see "
                   "$SIBYLFS_LOG)")));
  report.failed = true;
  report.suite_insane = true;
  return false;
}

// The scripts of `verdicts` that ran, sorted.
absl::btree_set<std::string> Ran(const std::vector<SibylfsVerdict> &verdicts) {
  absl::btree_set<std::string> ran;
  for (const SibylfsVerdict &verdict : verdicts) ran.insert(verdict.script);
  return ran;
}

// The native run: the model rejects the scripts of this run that the list
// names and no others. A name of the list that did not run says nothing.
void CompareWithListed(const std::vector<SibylfsVerdict> &verdicts,
                       const std::vector<std::string> &listed,
                       SibylfsReport &report) {
  std::vector<std::string> live =
      Scripts(verdicts, [](const auto &verdict) { return verdict.dcfs != 0; });
  absl::btree_set<std::string> ran = Ran(verdicts);
  absl::btree_set<std::string> want;
  for (const std::string &script : listed) {
    if (ran.contains(script)) want.insert(script);
  }
  if (want == absl::btree_set<std::string>(live.begin(), live.end())) {
    report.lines.push_back(Pass("sibylfs-backing-as-listed"));
    return;
  }
  for (const std::string &script : live) {
    report.lines.push_back(absl::StrCat("backing-rejected: ", script));
  }
  report.lines.push_back(
      Fail("sibylfs-backing-as-listed", "not the listed rejections"));
  report.failed = true;
}

std::string SummaryLine(std::string_view fstype,
                        const std::vector<SibylfsVerdict> &verdicts,
                        size_t regressions) {
  size_t dcfs_accepted = 0;
  size_t backing_accepted = 0;
  size_t both_rejected = 0;
  size_t accepted_only_through_dcfs = 0;
  for (const SibylfsVerdict &verdict : verdicts) {
    bool dcfs_ok = verdict.dcfs == kAccepted;
    bool backing_ok = verdict.backing == kAccepted;
    dcfs_accepted += dcfs_ok ? 1 : 0;
    backing_accepted += backing_ok ? 1 : 0;
    both_rejected += !dcfs_ok && !backing_ok ? 1 : 0;
    accepted_only_through_dcfs += dcfs_ok && !backing_ok ? 1 : 0;
  }
  return absl::StrCat(
      "sibylfs.sh: SUMMARY fstype=", fstype, " scripts=", verdicts.size(),
      " dcfs_accepted=", dcfs_accepted, " backing_accepted=", backing_accepted,
      " both_rejected=", both_rejected,
      " accepted_only_through_dcfs=", accepted_only_through_dcfs,
      " rejected_only_through_dcfs=", regressions);
}

// The dcfs run: what dcfs rejects (or cannot judge) and the backing file
// system accepts is a regression unless the expected list names it. An
// expected name of a script that did not run says nothing; one that ran and is
// no regression is reported as no longer needed.
void CompareWithBacking(std::string_view fstype,
                        const std::vector<SibylfsVerdict> &verdicts,
                        const std::vector<std::string> &expected,
                        SibylfsReport &report) {
  std::vector<std::string> regressions =
      Scripts(verdicts, [](const auto &verdict) {
        return verdict.dcfs != kAccepted && verdict.backing == kAccepted;
      });
  report.lines.push_back(SummaryLine(fstype, verdicts, regressions.size()));
  SuiteSane(fstype, verdicts, report);

  std::string expected_path =
      absl::StrCat("/sibylfs/sibylfs.", fstype, ".expected_divergences");
  absl::btree_set<std::string> ran = Ran(verdicts);
  absl::btree_set<std::string> expected_set(expected.begin(), expected.end());
  for (const std::string &script : expected) {
    if (ran.contains(script) && !absl::c_binary_search(regressions, script)) {
      report.lines.push_back(absl::StrCat(
          "info: ", script, " is no longer rejected through dcfs; consider ",
          "removing it from ", expected_path));
    }
  }
  std::vector<std::string> unexpected;
  for (const std::string &script : regressions) {
    if (!expected_set.contains(script)) unexpected.push_back(script);
  }
  if (unexpected.empty()) {
    report.lines.push_back(Pass("sibylfs-no-regressions"));
    return;
  }
  report.lines.push_back(absl::StrCat("sibylfs.sh: rejected through dcfs, ",
                                      "accepted on ", fstype, ", and not in ",
                                      expected_path, ":"));
  for (const std::string &script : unexpected) {
    report.lines.push_back(absl::StrCat("dcfs-rejected: ", script));
  }
  report.lines.push_back(
      Fail("sibylfs-no-regressions",
           absl::StrCat(unexpected.size(), " script(s), see above")));
  report.failed = true;
}

}  // namespace

std::vector<std::string> ListedScripts(std::string_view file) {
  std::vector<std::string> scripts;
  for (std::string &line : Lines(file)) {
    if (!line.empty() && IsLowerLetter(line[0])) {
      scripts.push_back(std::move(line));
    }
  }
  return scripts;
}

std::vector<std::string> ExpectedScripts(std::string_view file) {
  absl::btree_set<std::string> scripts;
  for (std::string &line : Lines(file)) {
    if (!line.empty() && line[0] != '#') scripts.insert(std::move(line));
  }
  return {scripts.begin(), scripts.end()};
}

absl::StatusOr<std::vector<SibylfsVerdict>> ParseVerdicts(
    std::string_view file) {
  std::vector<SibylfsVerdict> verdicts;
  for (const std::string &line : Lines(file)) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    SibylfsVerdict verdict;
    if (fields.size() != kVerdictFields ||
        !absl::SimpleAtoi(fields[1], &verdict.dcfs) ||
        !absl::SimpleAtoi(fields[2], &verdict.backing)) {
      return absl::InvalidArgumentError(
          absl::StrCat("not '<script> <dcfs> <backing>': '", line, "'"));
    }
    verdict.script = std::string(fields[0]);
    verdicts.push_back(std::move(verdict));
  }
  return verdicts;
}

SibylfsReport MakeSibylfsReport(SibylfsMode mode, std::string_view fstype,
                                const std::vector<SibylfsVerdict> &verdicts,
                                const std::vector<std::string> &listed,
                                const std::vector<std::string> &expected) {
  SibylfsReport report;
  if (mode == SibylfsMode::kDcfs) {
    CompareWithBacking(fstype, verdicts, expected, report);
  } else if (SuiteSane(fstype, verdicts, report)) {
    CompareWithListed(verdicts, listed, report);
  }
  return report;
}

absl::StatusOr<SibylfsReport> ReportFromTexts(std::string_view mode,
                                              std::string_view fstype,
                                              std::string_view verdicts_text,
                                              std::string_view listed_text,
                                              std::string_view expected_text) {
  if (mode != "native" && mode != "dcfs") {
    return absl::InvalidArgumentError("the mode is native or dcfs");
  }
  absl::StatusOr<std::vector<SibylfsVerdict>> verdicts =
      ParseVerdicts(verdicts_text);
  if (!verdicts.ok()) return verdicts.status();
  return MakeSibylfsReport(
      mode == "native" ? SibylfsMode::kNative : SibylfsMode::kDcfs, fstype,
      *verdicts, ListedScripts(listed_text), ExpectedScripts(expected_text));
}

int SibylfsExitStatus(const absl::StatusOr<SibylfsReport> &report) {
  if (!report.ok()) return kUnreadable;
  if (report->suite_insane) return kSuiteInsane;
  return report->failed ? kFailed : 0;
}

}  // namespace dcfs
