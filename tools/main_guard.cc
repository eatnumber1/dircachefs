// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The reference-transaction hook (githooks(5)) of the guarded main checkout:

//   main_guard STATE        (one `OLD NEW REFNAME` line per update on stdin)

// Main moves only over a range the history gate passed (tools/history_gate*),
// or to a commit that a fetch found on origin/main, where GitHub's ruleset lets
// in only what passed the same gate there (docs/ci.md, "The presubmit"). Every
// other ref passes.

// `git merge --ff-only` writes the tip's files before main moves, so a hook
// read from the work tree would be the tip's own, and a tip could switch the
// guard off. So the hooks run from copies in GIT_COMMON_DIR/hooks, where
// `install_hooks --guard-main` puts them, this program and the gate. (A refusal
// names that gate: one started from a lane at TIP would be TIP's own.) Once
// main has moved ("committed"), the scripts are refreshed from its new tree.
// The two programs are not tracked, so they stay as installed: the gate builds
// BASE's own to judge, and this program says when its sources have changed.

// Only a non-zero exit in "prepared" aborts the transaction, and there the refs
// are locked: the hook runs no Bazel, since the gate takes minutes and another
// fast-forward would fail on the lock. So the gate runs first, in a lane, and
// records its pass here (`--record-in`); the hook only looks for the record of
// exactly OLD..NEW.

#include <sys/stat.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "re2/re2.h"
#include "tools/git_hook.h"
#include "tools/text_files.h"

namespace {

using dcfs::GitOutput;
using dcfs::GitSays;

constexpr std::string_view kMain = "refs/heads/main";
constexpr std::string_view kOriginMain = "refs/remotes/origin/main";
constexpr std::string_view kInstall =
    "`tools/bazel run //tools:install_hooks -- --guard-main`";

// Where the guard works.
struct Checkout {
  std::string path;    // PATH, where git is
  std::string common;  // GIT_COMMON_DIR
};

struct Move {
  std::string from;
  std::string to;
};

// An all-zero id is no commit.
bool IsNoCommit(std::string_view id) {
  return id.find_first_not_of('0') == std::string_view::npos;
}

// The moves of main among the updates git writes.
absl::StatusOr<std::vector<Move>> MovesOfMain(std::string_view updates) {
  std::vector<Move> moves;
  for (std::string_view line :
       absl::StrSplit(updates, '\n', absl::SkipEmpty())) {
    std::vector<std::string> words = absl::StrSplit(line, ' ');
    constexpr size_t kWords = 3;
    if (words.size() != kWords) {
      return dcfs::InvalidArgumentErrorBuilder()
             << "not an update of a ref: " << line;
    }
    if (words[2] == kMain) moves.push_back({.from = words[0], .to = words[1]});
  }
  return moves;
}

// Whether `id` is on origin/main and a fetch put origin/main where it is, by
// the last line of its reflog: `git push` and `git update-ref` move it too, and
// so does a fetch with a refspec, from anywhere (`git fetch ../lane
// x:refs/..`). Only the fetches that take origin's own main count. That keeps
// out a mistake, not somebody who writes the reflog's line themselves, who
// could as well write the gate's record.
absl::StatusOr<bool> FetchedFromOrigin(const Checkout &checkout,
                                       const std::string &id) {
  static const absl::NoDestructor<RE2> kPlainFetch(
      "(fetch|pull)( (-q|--quiet|-p|--prune|--ff-only))*( origin( main)?)?: ");
  std::string origin(kOriginMain);
  ASSIGN_OR_RETURN(bool known, GitSays(checkout.path, {"rev-parse", "--verify",
                                                       "--quiet", origin}));
  if (!known) return false;
  ASSIGN_OR_RETURN(
      bool there,
      GitSays(checkout.path, {"merge-base", "--is-ancestor", id, origin}));
  if (!there) return false;
  ASSIGN_OR_RETURN(std::string last,
                   GitOutput(checkout.path, {"log", "-g", "-1", "--format=%gs",
                                             origin, "--"}));
  return RE2::PartialMatch(last, absl::StrCat("^", kPlainFetch->pattern()));
}

absl::StatusOr<bool> GatePassed(const Checkout &checkout, const Move &move) {
  absl::StatusOr<struct stat> record = dcfs::syscalls::stat(absl::StrCat(
      checkout.common, "/dcfs-history-gate/passed/", move.from, "..", move.to));
  if (absl::IsNotFound(record.status())) return false;
  RETURN_IF_ERROR(record.status());
  return true;
}

// Whether the work tree and index equal `id` exactly, with no untracked file
// among them: nothing but the fast-forward is written in the main checkout
// (rule-main-checkout-never-dirty). Measured at "prepared", with git 2.43.0,
// `git merge --ff-only` has already written the new files, so a clean checkout
// equals the new commit here, and an edit, a staged change or a stray file of
// the caller's still shows against it.
absl::StatusOr<bool> IsCleanAt(const Checkout &checkout,
                               const std::string &id) {
  ASSIGN_OR_RETURN(bool files, GitSays(checkout.path, {"diff", "--quiet", id}));
  ASSIGN_OR_RETURN(bool index,
                   GitSays(checkout.path, {"diff", "--cached", "--quiet", id}));
  ASSIGN_OR_RETURN(
      std::string strays,
      GitOutput(checkout.path, {"ls-files", "--others", "--exclude-standard"}));
  return files && index && strays.empty();
}

// Why main may not make `move`; empty if it may.
absl::StatusOr<std::string> WhyRefused(const Checkout &checkout, Move move) {
  if (IsNoCommit(move.to)) {
    return "main is never deleted; fix: do not delete main";
  }
  if (IsNoCommit(move.from)) {
    // A forced update or a creation: the ref tells them apart.
    ASSIGN_OR_RETURN(bool there,
                     GitSays(checkout.path, {"show-ref", "--verify", "--quiet",
                                             std::string(kMain)}));
    if (!there) return "";
    ASSIGN_OR_RETURN(
        move.from, GitOutput(checkout.path, {"rev-parse", std::string(kMain)}));
    absl::StripTrailingAsciiWhitespace(&move.from);
  }
  if (move.from == move.to) return "";
  ASSIGN_OR_RETURN(bool forward,
                   GitSays(checkout.path, {"merge-base", "--is-ancestor",
                                           move.from, move.to}));
  if (!forward) {
    return absl::StrCat(move.to, " does not descend from ", move.from,
                        " (main only fast-forwards); fix: rebase the lane on "
                        "main, then gate again");
  }
  ASSIGN_OR_RETURN(bool judged, GatePassed(checkout, move));
  if (!judged) {
    ASSIGN_OR_RETURN(judged, FetchedFromOrigin(checkout, move.to));
  }
  if (!judged) {
    ASSIGN_OR_RETURN(
        std::string top,
        GitOutput(checkout.path, {"rev-parse", "--show-toplevel"}));
    return absl::StrCat(
        "the history gate has not passed ", move.from, "..", move.to,
        ", nor did a fetch find it on origin/main; fix: if it landed on "
        "GitHub, `git update-ref -d ",
        kOriginMain,
        " && git fetch origin` (a fetch that changes nothing leaves no trace), "
        "else in a lane at ",
        move.to, ", run ", checkout.common, "/hooks/history_gate --record-in ",
        absl::StripTrailingAsciiWhitespace(top), " ", move.from, " ", move.to,
        " first");
  }
  ASSIGN_OR_RETURN(bool clean, IsCleanAt(checkout, move.to));
  if (clean) return "";
  return absl::StrCat(
      "the main checkout is not clean: besides ", move.to,
      "'s files it holds edits, staged changes or untracked files (`git "
      "status`); fix: work in a lane and land only by `git merge --ff-only`; "
      "see docs/rules/process/main-checkout-never-dirty.md");
}

// Puts the scripts of tools/githooks at `id` where git runs them, each in one
// rename.
absl::Status Refresh(const Checkout &checkout, const std::string &id) {
  constexpr mode_t kMode = 0755;
  ASSIGN_OR_RETURN(
      std::string files,
      GitOutput(checkout.path, {"ls-tree", "--full-tree", "--name-only", id,
                                "tools/githooks/"}));
  for (std::string_view file : absl::StrSplit(files, '\n', absl::SkipEmpty())) {
    ASSIGN_OR_RETURN(
        std::string text,
        GitOutput(checkout.path, {"show", absl::StrCat(id, ":", file)}));
    std::string_view name = file.substr(file.rfind('/') + 1);
    std::string staged =
        absl::StrCat(checkout.common, "/hooks/.", name, ".new");
    RETURN_IF_ERROR(
        dcfs::WriteTextFile(staged, text, dcfs::OldText::kReplaced));
    RETURN_IF_ERROR(dcfs::syscalls::chmod(staged, kMode));
    RETURN_IF_ERROR(dcfs::syscalls::rename(
        staged, absl::StrCat(checkout.common, "/hooks/", name)));
  }
  return absl::OkStatus();
}

// Says so if `move` changes the sources of this program: the copy that runs is
// not refreshed.
absl::Status SayIfOld(const Checkout &checkout, const Move &move) {
  if (IsNoCommit(move.from)) return absl::OkStatus();
  ASSIGN_OR_RETURN(
      bool same,
      GitSays(checkout.path, {"diff", "--quiet", move.from, move.to, "--",
                              ":/tools/main_guard.cc", ":/tools/git_hook.*"}));
  if (!same) {
    absl::FPrintF(stderr,
                  "reference-transaction: the guard of main has changed; run "
                  "%s\n",
                  kInstall);
  }
  return absl::OkStatus();
}

absl::StatusOr<int> Run(std::string_view state) {
  ASSIGN_OR_RETURN(auto environment, dcfs::ReadEnvironment());
  ASSIGN_OR_RETURN(std::string updates, dcfs::ReadTextFile("/dev/stdin"));
  ASSIGN_OR_RETURN(std::vector<Move> moves, MovesOfMain(updates));
  Checkout checkout{.path = std::move(environment["PATH"])};
  ASSIGN_OR_RETURN(checkout.common, dcfs::GitCommonDirectory(checkout.path));
  for (const Move &move : moves) {
    if (state == "committed" && !IsNoCommit(move.to)) {
      RETURN_IF_ERROR(Refresh(checkout, move.to));
      RETURN_IF_ERROR(SayIfOld(checkout, move));
    }
    if (state != "prepared") continue;
    ASSIGN_OR_RETURN(std::string why, WhyRefused(checkout, move));
    if (why.empty()) continue;
    // `git merge --ff-only` updates the work tree and the index before main
    // (measured with git 2.43.0), so a refused fast-forward leaves the new
    // files staged on the old commit. A reset would also throw away whatever
    // else is in the checkout, and that may be someone's work, so the advice is
    // docs/rules/process/landing.md's.
    absl::FPrintF(stderr,
                  "reference-transaction: refused to move main: %s\n"
                  "reference-transaction: to put the checkout back at main, "
                  "`git stash` it, check that the stash is only the change, "
                  "and drop it\n",
                  why);
    return 1;
  }
  return 0;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> args =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  if (args.size() != 2) {
    absl::FPrintF(stderr, "usage: main_guard STATE\n");
    return 2;
  }
  absl::StatusOr<int> status = Run(args[1]);
  if (!status.ok()) {
    absl::FPrintF(stderr, "reference-transaction: %s\n",
                  status.status().ToString());
    return 2;
  }
  return *status;
}
