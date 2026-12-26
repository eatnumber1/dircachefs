// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/workflow_edits.h"

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/test_environment.h"

namespace dcfs {

std::string FileOf(std::string_view variable) {
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable(variable));
  if (!text.ok()) {
    ADD_FAILURE() << variable << ": " << text.status();
    return "";
  }
  return *std::move(text);
}

Workflow WorkflowOf(std::string_view variable) {
  Workflow workflow = ParseWorkflow(FileOf(variable));
  EXPECT_FALSE(workflow.steps.empty()) << variable;
  return workflow;
}

std::string EditedFrom(std::string_view text, std::string_view from,
                       const Edit &edit) {
  size_t start = text.find(from);
  size_t at = start == std::string_view::npos
                  ? start
                  : text.find(edit.old_text, start);
  if (at == std::string_view::npos) {
    ADD_FAILURE() << "not in the text: " << edit.old_text;
    return std::string(text);
  }
  return absl::StrCat(text.substr(0, at), edit.new_text,
                      text.substr(at + edit.old_text.size()));
}

std::string Edited(std::string_view text, const Edit &edit) {
  return EditedFrom(text, "", edit);
}

Workflow CiEditedFrom(std::string_view job, const Edit &edit) {
  return ParseWorkflow(
      EditedFrom(FileOf(kCi), absl::StrCat("\n  ", job, ":\n"), edit));
}

std::string StepText(std::string_view text, std::string_view name) {
  std::string first = absl::StrCat("      - name: ", name, "\n");
  size_t start = text.find(first);
  if (start == std::string_view::npos) {
    ADD_FAILURE() << "no step " << name;
    return "";
  }
  size_t end = start + first.size();
  while (absl::StartsWith(text.substr(end), "        ")) {
    end = text.find('\n', end) + 1;
  }
  return std::string(text.substr(start, end - start));
}

std::string WithoutStep(std::string_view text, std::string_view name) {
  return Edited(text, {.old_text = StepText(text, name), .new_text = ""});
}

std::string WithStepAfter(std::string_view text, std::string_view name,
                          std::string_view after) {
  std::string moved = StepText(text, name);
  std::string before = StepText(text, after);
  return Edited(WithoutStep(text, name),
                {.old_text = before, .new_text = absl::StrCat(before, moved)});
}

}  // namespace dcfs
