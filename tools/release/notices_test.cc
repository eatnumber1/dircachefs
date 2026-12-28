// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/release/notices.h"

#include <cstddef>
#include <string>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;

constexpr char kRows[] =
    "# a comment\n"
    "abseil-cpp | abseil | abseil-cpp+ | | no NOTICE | a/LICENSE\n"
    "glibc | glibc | - | LGPL-2.1+ | | g/COPYING\n";

TEST(Components, TheRowsAreParsed) {
  absl::StatusOr<std::vector<Component>> rows = ParseComponents(kRows);
  ASSERT_TRUE(rows.ok()) << rows.status();
  ASSERT_EQ(rows->size(), 2u);
  EXPECT_EQ((*rows)[0].sbom_name, "abseil-cpp");
  EXPECT_THAT((*rows)[0].linked_repos, testing::ElementsAre("abseil-cpp+"));
  EXPECT_THAT((*rows)[1].linked_repos, IsEmpty());
  EXPECT_EQ((*rows)[0].licence, "");
  EXPECT_EQ((*rows)[1].licence, "LGPL-2.1+");
  EXPECT_THAT((*rows)[1].texts, testing::ElementsAre("g/COPYING"));
  EXPECT_FALSE(ParseComponents("a | b | c\n").ok());
}

// A fence is longer than any run of backticks in its text, so the text
// cannot close it.
TEST(Fenced, ATextCannotCloseItsFence) {
  EXPECT_EQ(Fenced("plain\n"), "```text\nplain\n```\n");
  EXPECT_EQ(Fenced("a ``` b\n"), "````text\na ``` b\n````\n");
  EXPECT_EQ(Fenced("``````` x"), "````````text\n``````` x\n````````\n");
  EXPECT_EQ(Fenced("no newline"), "```text\nno newline\n```\n");
}

TEST(Notices, TheTextsAreVerbatimInTheirFences) {
  std::vector<Component> rows = *ParseComponents(kRows);
  NoticesInput input{
      .components = rows,
      .versions = {{"abseil-cpp", "1.0"}, {"glibc", "2.41-12+deb13u6"}},
      .repo_licences = {{"abseil-cpp+", "Apache-2.0"}},
      .texts = {{"a/LICENSE", "Apache text ```\n"},
                {"g/COPYING", "LGPL text\n"}},
      .head =
          "head {{VERSION}} glibc {{GLIBC}} "
          "{{GLIBC_UPSTREAM}}\n{{TABLE}}",
      .dcfs_version = "0.2.0-dev"};
  absl::StatusOr<std::string> notices = MakeNotices(input);
  ASSERT_TRUE(notices.ok()) << notices.status();
  EXPECT_THAT(*notices, HasSubstr("head 0.2.0-dev glibc 2.41-12+deb13u6 2.41"));
  EXPECT_THAT(*notices, HasSubstr("| abseil | 1.0 | Apache-2.0; no NOTICE |"));
  EXPECT_THAT(*notices, HasSubstr("````text\nApache text ```\n````\n"));
  EXPECT_THAT(*notices, HasSubstr("```text\nLGPL text\n```\n"));
  // A text that was not passed in, a version and a licence that are not
  // known fail the notices.
  input.texts.erase("g/COPYING");
  EXPECT_FALSE(MakeNotices(input).ok());
  input.texts["g/COPYING"] = "x";
  input.versions.erase("abseil-cpp");
  EXPECT_FALSE(MakeNotices(input).ok());
  input.versions["abseil-cpp"] = "1.0";
  input.repo_licences.clear();
  EXPECT_FALSE(MakeNotices(input).ok());
}

absl::flat_hash_set<std::string> Set(std::vector<std::string> names) {
  return {names.begin(), names.end()};
}

TEST(Check, TheComponentsMatchTheGraphAndTheSbom) {
  std::vector<Component> rows = *ParseComponents(kRows);
  EXPECT_THAT(CheckComponents(rows, Set({"abseil-cpp+"}), Set({"platforms"}),
                              Set({"abseil-cpp", "glibc"})),
              IsEmpty());
}

// The known-bad cases: a component left out of the notices, and a notice for
// what is not linked.
TEST(Check, AComponentLeftOutOfTheNoticesFails) {
  std::vector<Component> rows = *ParseComponents(kRows);
  EXPECT_THAT(CheckComponents(rows, Set({"abseil-cpp+", "newlib+"}),
                              Set({"platforms"}), Set({"abseil-cpp", "glibc"})),
              UnorderedElementsAre(HasSubstr("newlib+ is linked")));
  EXPECT_THAT(
      CheckComponents(rows, Set({"abseil-cpp+"}), Set({}),
                      Set({"abseil-cpp", "glibc", "llvm-project"})),
      UnorderedElementsAre(HasSubstr("llvm-project is in the shipped")));
}

TEST(Check, ANoticeForWhatIsNotLinkedFails) {
  std::vector<Component> rows = *ParseComponents(kRows);
  EXPECT_THAT(
      CheckComponents(rows, Set({}), Set({}), Set({"abseil-cpp", "glibc"})),
      UnorderedElementsAre(HasSubstr("abseil-cpp has notices")));
}

TEST(Graph, ReposAreReadFromLabels) {
  EXPECT_THAT(
      LinkedRepos("@@abseil-cpp+//absl/base:base\n@@//dcfs:main\n"
                  "@@+http_file+x//file:f\n@@platforms//:p\n"
                  "@@//third_party/linux_uapi:fuse_h\n"),
      testing::UnorderedElementsAre("abseil-cpp+", "+http_file+x", "platforms",
                                    "//third_party/linux_uapi"));
}

// Code we carry from third_party has no repository name: a package of it in
// the graph with no row fails, and a row that names it ties.
TEST(Check, ACarriedThirdPartyPackageNeedsARow) {
  std::vector<Component> rows = *ParseComponents(
      "abseil-cpp | abseil | abseil-cpp+ | | | a/LICENSE\n"
      "kernel | uapi | //third_party/linux_uapi | BSD | | k/fuse.h\n");
  EXPECT_THAT(
      CheckComponents(rows, Set({"abseil-cpp+", "//third_party/linux_uapi"}),
                      Set({}), Set({"abseil-cpp"})),
      IsEmpty());
  EXPECT_THAT(CheckComponents(rows,
                              Set({"abseil-cpp+", "//third_party/linux_uapi",
                                   "//third_party/other"}),
                              Set({}), Set({"abseil-cpp"})),
              UnorderedElementsAre(HasSubstr("//third_party/other is linked")));
}

constexpr char kSbom[] =
    R"({"components": [{"name": "abseil-cpp", "version": "1"},
                       {"name": "glibc", "version": "2"}]})";
constexpr char kTestOnly[] =
    R"({"components": [{"name": "glibc", "version": "9"},
                       {"name": "linux-kernel", "version": "7"}]})";

// The shipped names are the shipped document's, and its version wins.
TEST(Sboms, ShippedIsReadFirstAndKeepsItsNamesAndVersions) {
  absl::StatusOr<Sboms> sboms = ReadSboms(kSbom, kTestOnly);
  ASSERT_TRUE(sboms.ok()) << sboms.status();
  EXPECT_THAT(sboms->shipped_names,
              testing::UnorderedElementsAre("abseil-cpp", "glibc"));
  EXPECT_EQ(sboms->versions.at("glibc"), "2");
  EXPECT_EQ(sboms->versions.at("linux-kernel"), "7");
  EXPECT_FALSE(ReadSboms("not json", kTestOnly).ok());
}

// The tool's own refusal: a component of the shipped SBOM with no row, and a
// linked package of third_party with no row.
TEST(CheckInputsTest, TheToolRefusesWhatTheNoticesWouldLeaveOut) {
  std::vector<Component> rows =
      *ParseComponents("abseil-cpp | abseil | abseil-cpp+ | | | a/LICENSE\n");
  constexpr char kLicences[] =
      R"({"decl": {}, "exempt": {"@@platforms": "x"}})";
  Sboms sboms = *ReadSboms(kSbom, kTestOnly);
  EXPECT_THAT(CheckInputs(rows, "@@abseil-cpp+//a:b\n", kLicences, sboms),
              UnorderedElementsAre(HasSubstr("glibc is in the shipped SBOM")));
  EXPECT_THAT(CheckInputs(rows, "@@abseil-cpp+//a:b\n@@//third_party/x:y\n",
                          kLicences, sboms),
              testing::Contains(HasSubstr("//third_party/x is linked")));
  EXPECT_THAT(CheckInputs(rows, "@@abseil-cpp+//a:b\n", "not json", sboms),
              testing::SizeIs(1));
}

// The real files: the notices' components are what the real link graph and
// the real shipped SBOM hold, both ways.
TEST(RealFiles, TheComponentsMatchTheLinkGraph) {
  absl::StatusOr<std::string> components =
      ReadFileToString(RequiredVariable("COMPONENTS"));
  absl::StatusOr<std::string> graph =
      ReadFileToString(RequiredVariable("LINKED_DEPS"));
  absl::StatusOr<std::string> licences =
      ReadFileToString(RequiredVariable("LICENSES"));
  absl::StatusOr<std::string> sbom =
      ReadFileToString(RequiredVariable("SHIPPED_SBOM"));
  ASSERT_TRUE(components.ok() && graph.ok() && licences.ok() && sbom.ok());
  absl::StatusOr<std::vector<Component>> rows = ParseComponents(*components);
  ASSERT_TRUE(rows.ok()) << rows.status();
  auto build_only = ExemptRepos(*licences);
  auto versions = SbomVersions(*sbom);
  ASSERT_TRUE(build_only.ok() && versions.ok());
  absl::flat_hash_set<std::string> names;
  for (const auto &[name, version] : *versions) names.insert(name);
  absl::flat_hash_set<std::string> linked = LinkedRepos(*graph);
  EXPECT_THAT(CheckComponents(*rows, linked, *build_only, names), IsEmpty());

  // Known bad: the same files with one component left out of the notices
  // fail, whichever it is (what the link graph holds, or only the SBOM).
  for (std::size_t left_out = 0; left_out < rows->size(); ++left_out) {
    std::vector<Component> fewer = *rows;
    std::string name = fewer[left_out].sbom_name;
    fewer.erase(fewer.begin() + static_cast<std::ptrdiff_t>(left_out));
    if (name == "dcfs") continue;  // not a dependency
    EXPECT_FALSE(CheckComponents(fewer, linked, *build_only, names).empty())
        << name << " left out of components.txt passed";
  }
}

// Each refusal of a malformed input, with its text.
TEST(Refusals, AMalformedRowIsRefusedNamingWhatIsMissing) {
  for (std::string_view row : {" | abseil | abseil-cpp+ | | | a\n",
                               "abseil-cpp | | abseil-cpp+ | | | a\n",
                               "abseil-cpp | abseil | | | | a\n"}) {
    EXPECT_THAT(ParseComponents(row).status().ToString(),
                HasSubstr("lacks its name, display name or linked"))
        << row;
  }
  EXPECT_THAT(ParseComponents("a | b\n").status().ToString(),
              HasSubstr("columns, not"));
}

TEST(Refusals, AnSbomThatCannotBeReadIsRefused) {
  EXPECT_THAT(SbomVersions("not json").status().ToString(),
              HasSubstr("is not JSON"));
  EXPECT_THAT(SbomVersions("{}").status().ToString(),
              HasSubstr("has no components"));
  EXPECT_THAT(
      SbomVersions(R"({"components": [{"version": "1"}]})").status().ToString(),
      HasSubstr("no name or no version"));
  EXPECT_THAT(
      SbomVersions(R"({"components": [{"name": "a"}]})").status().ToString(),
      HasSubstr("no name or no version"));
  // Either document of the two is refused.
  EXPECT_FALSE(ReadSboms(kSbom, "{}").ok());
}

TEST(Refusals, ALicensesFileThatCannotBeReadIsRefused) {
  EXPECT_THAT(LicenceDecls("not json").status().ToString(),
              HasSubstr("has no `decl`"));
  EXPECT_THAT(LicenceDecls("{}").status().ToString(),
              HasSubstr("has no `decl`"));
  EXPECT_THAT(LicenceDecls(R"({"decl": {"@@a": 1}})").status().ToString(),
              HasSubstr("is no string"));
  EXPECT_THAT(*LicenceDecls(R"({"decl": {}})"), IsEmpty());
  EXPECT_THAT(ExemptRepos("not json").status().ToString(),
              HasSubstr("has no `exempt`"));
  EXPECT_THAT(ExemptRepos("{}").status().ToString(),
              HasSubstr("has no `exempt`"));
  EXPECT_THAT(RepoLicences("{}").status().ToString(),
              HasSubstr("has no `decl`"));
}

TEST(Refusals, OnlyAWholeRepositoryIsAnExemptionOrARepositoryLicence) {
  EXPECT_THAT(*ExemptRepos(R"({"exempt": {"@@a": "x", "//p:q": "y",
                                         "@@b//c": "z"}})"),
              UnorderedElementsAre("a"));
  absl::flat_hash_map<std::string, std::string> repos = *RepoLicences(
      R"({"decl": {"@@abseil-cpp+": "Apache-2.0", "//p:q": "MIT"}})");
  EXPECT_THAT(repos, testing::UnorderedElementsAre(
                         testing::Pair("abseil-cpp+", "Apache-2.0")));
}

TEST(Refusals, ALabelWithNoPackageIsNoRepository) {
  EXPECT_THAT(LinkedRepos("@@nopackage\n@@a+//p:q\n"),
              UnorderedElementsAre("a+"));
}

TEST(Notices, DcfsTakesItsOwnVersionAndAGapIsNamed) {
  std::vector<Component> rows =
      *ParseComponents("dcfs | dcfs | //dcfs | PolyForm | | \n");
  NoticesInput input{.components = rows,
                     .head = "{{VERSION}}|{{GLIBC}}|{{TABLE}}",
                     .dcfs_version = "0.2.0-dev"};
  absl::StatusOr<std::string> notices = MakeNotices(input);
  ASSERT_TRUE(notices.ok()) << notices.status();
  EXPECT_THAT(*notices, HasSubstr("0.2.0-dev||"));
  EXPECT_THAT(*notices, HasSubstr("| dcfs | 0.2.0-dev | PolyForm | none |"));
}

// The kernel's FUSE header comes with fusewire, so no SBOM of ours has it.
TEST(Notices, TheFuseHeaderNamesItsOwnVersion) {
  NoticesInput input{
      .components = *ParseComponents("k | fuse.h | k+ | BSD | | a, k/fuse.h\n"),
      .texts = {{"a", "x"},
                {"k/fuse.h",
                 "#define FUSE_KERNEL_VERSION 7\n\n"
                 "/** Minor */\n#define FUSE_KERNEL_MINOR_VERSION 46\n"}},
      .head = "{{TABLE}}",
      .dcfs_version = "0.2.0-dev"};
  absl::StatusOr<std::string> notices = MakeNotices(input);
  ASSERT_TRUE(notices.ok()) << notices.status();
  EXPECT_THAT(*notices, HasSubstr("| fuse.h | protocol 7.46 | BSD |"));
}

TEST(Notices, AFenceEndsWithANewline) {
  EXPECT_EQ(Fenced(""), "```text\n```\n");
  EXPECT_EQ(Fenced("a"), "```text\na\n```\n");
  EXPECT_EQ(Fenced("a\n"), "```text\na\n```\n");
}

}  // namespace
}  // namespace dcfs
