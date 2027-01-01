// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the tests of the workflow checks share: the real files, and copies of
// them with one thing broken.
#ifndef DCFS_TOOLS_CI_WORKFLOW_WORKFLOW_EDITS_H_
#define DCFS_TOOLS_CI_WORKFLOW_WORKFLOW_EDITS_H_

#include <string>
#include <string_view>

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// The variables that name the files the tests read.
inline constexpr std::string_view kCi = "CI_WORKFLOW";
inline constexpr std::string_view kRotation = "ROTATION_WORKFLOW";
inline constexpr std::string_view kBackfill = "BACKFILL_WORKFLOW";
inline constexpr std::string_view kRedundantTests = "REDUNDANT_TESTS_WORKFLOW";
inline constexpr std::string_view kPresubmit = "PRESUBMIT_WORKFLOW";
inline constexpr std::string_view kPrepare = "PREPARE";
inline constexpr std::string_view kBazelrc = "BAZELRC";

// The contents of the file that `variable` names. A test failure if it
// cannot be read.
std::string FileOf(std::string_view variable);

// The workflow that `variable` names. A test failure if it has no step.
Workflow WorkflowOf(std::string_view variable);

// One replacement in a text.
struct Edit {
  std::string_view old_text;
  std::string_view new_text;
};

// `text` with the first `edit.old_text` replaced. A test failure if it is
// not there: the test would then not break what it means to.
std::string Edited(std::string_view text, const Edit &edit);

// The same, from the first `from` of `text` on.
std::string EditedFrom(std::string_view text, std::string_view from,
                       const Edit &edit);

// ci.yml with `edit` made in the job `job` or after it.
Workflow CiEditedFrom(std::string_view job, const Edit &edit);

// The step `name` of a workflow's text: its first line and those indented
// under it. A test failure, and "", if there is none.
std::string StepText(std::string_view text, std::string_view name);

// `text` without its first step `name`.
std::string WithoutStep(std::string_view text, std::string_view name);

// `text` with its first step `name` moved to follow its first step `after`,
// which comes later.
std::string WithStepAfter(std::string_view text, std::string_view name,
                          std::string_view after);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_WORKFLOW_EDITS_H_
