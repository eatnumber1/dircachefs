// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/sibylfs.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/guest/sibylfs_accounts.h"

namespace dcfs {
namespace {

// What is above the scripts' names in the paths of the suite's archive.
constexpr std::string_view kAboveScripts = "/test-suite/";

// The scripts "K/N" stands for, or the ones written by hand.
struct Part {
  bool by_hand = false;
  uint64_t first = 0;
  uint64_t every = 0;
};

absl::StatusOr<std::vector<Part>> ReadSelection(std::string_view selection) {
  std::vector<Part> parts;
  for (std::string_view word : absl::StrSplit(selection, ',')) {
    if (word == "adhoc") {
      parts.push_back({.by_hand = true});
      continue;
    }
    std::vector<std::string_view> numbers = absl::StrSplit(word, '/');
    Part part;
    // SimpleAtoi would take a sign and white space too.
    if (numbers.size() != 2 ||
        !absl::c_all_of(numbers[0], absl::ascii_isdigit) ||
        !absl::c_all_of(numbers[1], absl::ascii_isdigit) ||
        !absl::SimpleAtoi(numbers[0], &part.first) ||
        !absl::SimpleAtoi(numbers[1], &part.every) ||
        part.first >= part.every) {
      return InvalidArgumentErrorBuilder()
             << "'" << selection
             << "' is not a list of 'adhoc' and K/N with K below N";
    }
    parts.push_back(part);
  }
  return parts;
}

// The script's name if the archive's `member` is one that fs_test_posix runs,
// else empty: not the one the checker alone reads, and not the copies of the
// scripts written by hand in the .tmpl directories they came from.
std::string_view ScriptName(std::string_view member) {
  if (!absl::EndsWith(member, "-int.trace") ||
      absl::EndsWith(member, "-check-int.trace") ||
      absl::StrContains(member, ".tmpl/")) {
    return "";
  }
  size_t at = member.find(kAboveScripts);
  if (at == std::string_view::npos) return "";
  return member.substr(at + kAboveScripts.size());
}

bool WrittenByHand(std::string_view script) {
  std::vector<std::string_view> path = absl::StrSplit(script, '/');
  return absl::StartsWith(path.back(), "adhoc_");
}

// Runs a program of the guest to its end: its standard output. An error if it
// fails.
absl::StatusOr<std::string> Output(const std::string &program,
                                   const std::vector<std::string> &argv) {
  ASSIGN_OR_RETURN(ProgramRun run, RunProgram(program, argv, Capture::kStdout));
  if (run.wait_status != 0) {
    return InternalErrorBuilder()
           << absl::StrJoin(argv, " ") << ": wait status " << run.wait_status;
  }
  return std::move(run.output);
}

}  // namespace

SibylfsResult ReadSibylfsCheck(std::string_view output) {
  std::vector<std::string_view> lines = absl::StrSplit(output, '\n');
  if (absl::c_linear_search(lines, "# trace accepted")) {
    return {.verdict = SibylfsVerdict::kAllowed};
  }
  if (!absl::c_linear_search(lines, "# trace not accepted")) {
    return {.verdict = SibylfsVerdict::kNone, .reason = std::string(output)};
  }
  SibylfsResult result = {.verdict = SibylfsVerdict::kRejected};
  // The objection is on two lines: "... unexpected results: X", and "allowed
  // are only: Y".
  auto line = absl::c_find_if(lines, [](std::string_view text) {
    return absl::StrContains(text, "unexpected results");
  });
  if (line == lines.end()) return result;
  result.reason = std::string(absl::StripAsciiWhitespace(*line));
  if (++line != lines.end()) {
    absl::StrAppend(&result.reason, " ", absl::StripAsciiWhitespace(*line));
  }
  return result;
}

absl::StatusOr<std::vector<std::string>> SibylfsScripts(
    std::span<const std::string> members, std::string_view selection) {
  ASSIGN_OR_RETURN(std::vector<Part> parts, ReadSelection(selection));
  std::vector<std::string> scripts;
  for (std::string_view member : members) {
    std::string_view name = ScriptName(member);
    if (!name.empty()) scripts.emplace_back(name);
  }
  absl::c_sort(scripts);
  std::vector<std::string> selected;
  uint64_t generated = 0;
  for (std::string &script : scripts) {
    bool by_hand = WrittenByHand(script);
    uint64_t index = by_hand ? 0 : generated++;
    if (absl::c_any_of(parts, [&](const Part &part) {
          if (by_hand || part.by_hand) return by_hand && part.by_hand;
          return index % part.every == part.first;
        })) {
      selected.push_back(std::move(script));
    }
  }
  if (selected.empty()) {
    return InvalidArgumentErrorBuilder()
           << "'" << selection << "' selects no script of the suite";
  }
  return selected;
}

std::vector<std::string> SibylfsListed(std::string_view list) {
  std::vector<std::string> scripts;
  for (std::string_view line : absl::StrSplit(list, '\n', absl::SkipEmpty())) {
    if (line[0] != '#') scripts.emplace_back(line);
  }
  return scripts;
}

std::vector<std::string> SibylfsUnexpected(
    const SibylfsResults &results, std::span<const std::string> rejected_below,
    std::span<const std::string> rejected) {
  absl::btree_set<std::string_view> listed(rejected_below.begin(),
                                           rejected_below.end());
  listed.insert(rejected.begin(), rejected.end());
  std::vector<std::string> unexpected;
  size_t allowed = 0;
  for (const auto &[script, result] : results) {
    switch (result.verdict) {
      case SibylfsVerdict::kAllowed:
        ++allowed;
        break;
      case SibylfsVerdict::kRejected:
        if (listed.contains(script)) break;
        unexpected.push_back(
            absl::StrCat("rejected: ", script, ": ", result.reason));
        break;
      case SibylfsVerdict::kNone:
        unexpected.push_back(
            absl::StrCat("no verdict: ", script, ": ", result.reason));
        break;
    }
  }
  if (allowed * 2 < results.size() || results.empty()) {
    unexpected.push_back(absl::StrCat("only ", allowed, " of ", results.size(),
                                      " scripts are allowed"));
  }
  return unexpected;
}

std::vector<std::string> SibylfsNowAllowed(
    const SibylfsResults &results, std::span<const std::string> listed) {
  std::vector<std::string> allowed;
  for (const std::string &script : listed) {
    auto result = results.find(script);
    if (result != results.end() &&
        result->second.verdict == SibylfsVerdict::kAllowed) {
      allowed.push_back(script);
    }
  }
  return allowed;
}

SibylfsSuite SibylfsInGuest() {
  constexpr std::string_view kData = "/test/data/";
  return {.posix = absl::StrCat(kData, "fs_test_posix"),
          .check = absl::StrCat(kData, "fs_test_check"),
          .accounts = absl::StrCat(kData, "sibylfs_accounts"),
          .archive = absl::StrCat(kData, "test_suite"),
          .work = "/tmp/sibylfs"};
}

absl::Status PrepareSibylfs(const SibylfsSuite &suite) {
  RETURN_IF_ERROR(MakeDirectory(suite.work));
  RETURN_IF_ERROR(MakeDirectory(absl::StrCat(suite.work, "/tmp")));
  RETURN_IF_ERROR(MakeDirectory("/etc"));
  for (std::string_view command : kSibylfsAccountCommands) {
    RETURN_IF_ERROR(
        syscalls::symlink(suite.accounts, absl::StrCat("/bin/", command)));
  }
  return ForgetSibylfsAccounts();
}

absl::StatusOr<SibylfsResult> RunSibylfsScript(const SibylfsSuite &suite,
                                               const std::string &script,
                                               const std::string &root) {
  // The verdict is the trace's: a script that ends the process early has a
  // status of its own, and a trace.
  std::vector<std::string> run = {"fs_test_posix",
                                  "-arch",
                                  "linux",
                                  "-r",
                                  root,
                                  "-tmp",
                                  absl::StrCat(suite.work, "/tmp"),
                                  script};
  ASSIGN_OR_RETURN(ProgramRun posix,
                   RunProgram(suite.posix, run, Capture::kStdout));
  RemoveAll(root);
  // Such a script leaves its users behind, and the next could not make them.
  RETURN_IF_ERROR(ForgetSibylfsAccounts());
  std::string trace = absl::StrCat(suite.work, "/trace");
  RETURN_IF_ERROR(WriteStringToFile(trace, posix.output));
  std::vector<std::string> check = {"fs_test_check", "-arch", "linux", "--root",
                                    trace};
  ASSIGN_OR_RETURN(ProgramRun checked,
                   RunProgram(suite.check, check, Capture::kOutput));
  return ReadSibylfsCheck(checked.output);
}

absl::StatusOr<SibylfsResults> RunSibylfs(const SibylfsSuite &suite,
                                          std::string_view selection,
                                          std::string_view directory) {
  RETURN_IF_ERROR(PrepareSibylfs(suite));
  ASSIGN_OR_RETURN(std::string listing,
                   Output("/bin/tar", {"tar", "-tzf", suite.archive}));
  std::vector<std::string> members = absl::StrSplit(listing, '\n');
  ASSIGN_OR_RETURN(std::vector<std::string> scripts,
                   SibylfsScripts(members, selection));
  RETURN_IF_ERROR(
      Output("/bin/tar", {"tar", "-xzf", suite.archive, "-C", suite.work})
          .status());
  // Every member is below the one directory that the archive holds.
  std::vector<std::string_view> path = absl::StrSplit(members.front(), '/');
  std::string above =
      absl::StrCat(suite.work, "/", path.front(), kAboveScripts);
  SibylfsResults results;
  for (std::string &script : scripts) {
    std::string root = absl::StrCat(directory, "/w", results.size());
    ASSIGN_OR_RETURN(
        SibylfsResult result,
        RunSibylfsScript(suite, absl::StrCat(above, script), root));
    results.emplace(std::move(script), std::move(result));
  }
  absl::PrintF("sibylfs: %d scripts ran\n", results.size());
  return results;
}

}  // namespace dcfs
