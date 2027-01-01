// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules that every test, and every check of the tree, is run by some job
// of a push or of every night, and that what a job judges is whole.
#ifndef DCFS_TOOLS_CI_WORKFLOW_PUSH_JOBS_H_
#define DCFS_TOOLS_CI_WORKFLOW_PUSH_JOBS_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// The labels of kAfterExtra in the source of the history gate: the checks of
// the tree that the gate runs in the merge queue and `presubmit` runs at night.
// On a fork's pull request the job `history` leaves them to `presubmit` (they
// took 5690 s of its 5805 s).
std::vector<std::string> AfterExtraLabels(std::string_view gate_source);

// The lists of labels that the test driver leaves out of some of its runs,
// by the lists' names in its source; nullopt for a list that is not there.
using LeftOut =
    absl::btree_map<std::string, std::optional<std::vector<std::string>>>;
LeftOut DriverLeftOut(std::string_view driver_source);

// The tags whose tests the driver leaves out of its run of the whole suite,
// or none if its source does not have the query that this check reads.
std::vector<std::string> DriverLeftOutTags(std::string_view driver_source);

// What decides whether `presubmit` runs a check of the tree.
struct TreeCheckRun {
  std::string bazelrc = {};
  // tools/BUILD.bazel.
  std::string build = {};
  std::vector<std::string> labels = {};
  LeftOut left_out = {};
};

// Why `presubmit` would not run every label at night and on a fork's pull
// request.
Problems TreeCheckProblems(const Workflow &ci, const TreeCheckRun &run);

// Why a test would be run by no job: every night `presubmit` runs the small
// and medium tests and `full` the large and enormous ones, and each tag that
// the driver leaves out (`left_out_tags`) has a job of its own.
Problems TestSizeProblems(const Workflow &ci,
                          const std::vector<std::string> &left_out_tags);

// What is wrong with the step that builds what no test needs.
Problems UntestedBuildProblems(const Workflow &ci);

// What is wrong with the base that the coverage job's diff check judges from:
// the last commit of main whose own step passed (tools/last_judged.h). CI runs
// one push at a time and a newer push cancels the pending one, so with
// `github.event.before` the range of a cancelled run was never judged (run
// 51236694270).
Problems JudgedBaseProblems(const Workflow &ci);

// The events of a change on which the coverage job does not run. The history
// gate leaves diff coverage to it on both (Gate::DiffCoverage).
std::vector<std::string> EventsWithoutCoverage(const Workflow &ci);

// The most runners that a run of a push holds at once. GitHub gives the account
// 20 for all its repositories, and queues the jobs beyond them. No pull request
// waits for one: its presubmit runs at BuildBuddy. GitHub runs one push of main
// at a time and drops the older of those that wait, so a shorter run judges
// more of the pushes. This leaves room for the nightly or the weekly run beside
// it. The short jobs take turns ahead of the long ones (`needs:`).
inline constexpr int kRunnersOfAPush = 12;

// Why a run of a push could hold more than kRunnersOfAPush runners.
Problems RunnerProblems(const Workflow &ci);

// The same for the runs that a schedule starts. GitHub starts them hours
// late (seven, 2026-12-22 to 27), so they run beside the pushes of a morning.
inline constexpr int kRunnersOfANight = 5;
inline constexpr int kRunnersOfAWeek = 6;

// Why the nightly or the weekly run could hold more.
Problems ScheduledRunnerProblems(const Workflow &ci);

// Which jobs run on a pull request from a branch of this repository, the merge
// queue's own among them. None may: `//:presubmit` alone judges it
// (buildbuddy.yaml), the push to main runs every job over the same commits, and
// each job would take one of the account's runners.
Problems OwnPullRequestProblems(const Workflow &ci);

// What is wrong with the job `reports`, which alone runs the tools that make
// the badges and the time tables: each is C++, and built in every job it
// cost every job the build. It must wait for each job that uploads an input,
// or that input is silently left out, and must not have the write access of
// `badges`.
Problems ReportsProblems(const Workflow &ci);

// What is wrong with the job `badges` of `workflow`, which has write access.
// It must check out the branch `badges` alone, so that it runs no program of
// the repository; it must take nothing but JSON files from an artifact, which
// jobs with less access write; and it must commit and push only a change,
// since git fails on an empty commit.
Problems BadgesProblems(const Workflow &workflow);

// The steps that run the test driver through the gate without `exec`. The
// runner signals only a step's top process (actions/runner, ProcessInvoker),
// so the test run of a cancelled job would go on as an orphan.
Problems DriverWithoutExec(const Workflow &workflow);

// What is wrong with the place of `presubmit`'s guard against a host Android
// SDK. It fetches every repository of the module graph, so it runs after the
// restores that hold those downloads.
Problems GuardOrderProblems(const Workflow &ci);

// The Debian trees that .bazelrc does not have fetched whole in every
// configuration. A tree that a local action only prefetched is partial on
// disk; Bazel then unpacks it again and deletes it under the actions that
// read it (F1558; CI run 51258327957).
Problems PartialTrees(std::string_view bazelrc);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_PUSH_JOBS_H_
