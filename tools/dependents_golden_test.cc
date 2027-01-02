// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The direct dependents of a target against the list of those allowed: $GRAPH
// is a genquery of them (one of //dcfs:backing_syscalls_users, :flock_users,
// :fd_raw_users, :mutex_users and :whole_file_users) and $GOLDEN the list, one
// label a line, where `#` starts a comment. A new dependent is a deliberate
// edit of the list; $MESSAGE says why the target has one. $NEVER_ALLOWED holds
// labels, separated by spaces, that the list may not gain.
#include <algorithm>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

using Labels = absl::btree_set<std::string>;

// The labels of a genquery's output or of a golden. A genquery may print a
// label with the `@` of the main repository.
Labels LabelsOf(std::string_view text) {
  Labels labels;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line.substr(0, line.find('#')));
    line.remove_prefix(std::min(line.find_first_not_of('@'), line.size()));
    if (!line.empty()) labels.emplace(line);
  }
  return labels;
}

// Empty when `graph` is `golden`; else a line for each label only one of them
// has (`+` the graph, `-` the golden), and `message`.
std::string Problem(const Labels &graph, const Labels &golden,
                    std::string_view message) {
  if (graph == golden) return "";
  std::vector<std::string> added;
  std::vector<std::string> removed;
  std::ranges::set_difference(graph, golden, std::back_inserter(added));
  std::ranges::set_difference(golden, graph, std::back_inserter(removed));
  std::string problem;
  for (const std::string &label : added) {
    absl::StrAppend(&problem, "+", label, "\n");
  }
  for (const std::string &label : removed) {
    absl::StrAppend(&problem, "-", label, "\n");
  }
  return absl::StrCat(problem, message);
}

TEST(LabelsOfTest, CommentsSpaceAndRepositoryMarksAreNoLabels) {
  EXPECT_THAT(LabelsOf("# a comment\n\n  //b:b  # why\n@//a:a\n@@//c:c\n@\n"),
              ElementsAre("//a:a", "//b:b", "//c:c"));
}

class DependentsGoldenTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string graph,
                         ReadFileToString(RequiredVariable("GRAPH")));
    ASSERT_OK_AND_ASSIGN(std::string golden,
                         ReadFileToString(RequiredVariable("GOLDEN")));
    graph_ = LabelsOf(graph);
    golden_ = LabelsOf(golden);
    message_ = RequiredVariable("MESSAGE");
    ASSERT_THAT(golden_, Not(IsEmpty()));
  }

  Labels graph_;
  Labels golden_;
  std::string message_;
};

TEST_F(DependentsGoldenTest, TheDependentsAreTheGoldens) {
  EXPECT_EQ(Problem(graph_, golden_, message_), "");
}

TEST_F(DependentsGoldenTest, TheGoldenDoesNotAllowThese) {
  std::vector<std::string> never =
      absl::StrSplit(RequiredVariable("NEVER_ALLOWED"), ' ');
  ASSERT_THAT(never, Not(Contains(IsEmpty())));
  for (const std::string &label : never) {
    EXPECT_THAT(golden_, Not(Contains(label)));
  }
}

TEST_F(DependentsGoldenTest, OneMoreDependentIsNamedWithTheReason) {
  graph_.insert("//dcfs:one_more");
  EXPECT_EQ(Problem(graph_, golden_, message_),
            absl::StrCat("+//dcfs:one_more\n", message_));
  EXPECT_THAT(message_, HasSubstr(absl::StrCat("a deliberate edit of ",
                                               RequiredVariable("GOLDEN"))));
}

TEST_F(DependentsGoldenTest, ALineTakenFromTheGoldenIsNamed) {
  std::string first = *golden_.begin();
  golden_.erase(golden_.begin());
  EXPECT_THAT(
      Problem(graph_, golden_, message_),
      AllOf(HasSubstr(absl::StrCat("+", first, "\n")), EndsWith(message_)));
}

TEST_F(DependentsGoldenTest, ALineTheGraphLacksIsNamed) {
  golden_.insert("//dcfs:gone");
  EXPECT_THAT(Problem(graph_, golden_, message_),
              AllOf(HasSubstr("-//dcfs:gone\n"), EndsWith(message_)));
}

}  // namespace
}  // namespace dcfs
