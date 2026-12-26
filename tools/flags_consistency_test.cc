// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs/main.cc's flags, mount.dcfs's options and the manual agree. The check
// itself is tried on canned files first, each missing what one part of it asks
// for.
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

using Names = absl::btree_set<std::string>;

// What the one group of `pattern` matches in `text`.
Names FindAll(std::string_view text, const RE2 &pattern) {
  Names names;
  std::string name;
  while (RE2::FindAndConsume(&text, pattern, &name)) names.insert(name);
  return names;
}

// Adds a problem for each of `names` that is not in `known`.
void Require(const Names &names, const Names &known, std::string_view problem,
             std::vector<std::string> &problems) {
  for (const std::string &name : names) {
    if (!known.contains(name)) {
      problems.push_back(absl::StrCat(name, ": ", problem));
    }
  }
}

// Where the texts of main.cc, docs/manual.md and mount_dcfs.cc disagree.
std::vector<std::string> Problems(std::string_view main_cc,
                                  std::string_view manual,
                                  std::string_view mount_dcfs_cc) {
  std::string flags_section;
  std::string options_section;
  std::string settable_table;
  if (!RE2::PartialMatch(manual, R"((?ms)^### Flags\n(.*?)^#{1,3} )",
                         &flags_section)) {
    return {"docs/manual.md has no Flags section"};
  }
  if (!RE2::PartialMatch(manual, R"((?ms)^### Options\n(.*?)^#{1,3} )",
                         &options_section)) {
    return {"docs/manual.md has no Options section"};
  }
  if (!RE2::PartialMatch(mount_dcfs_cc,
                         R"((?s)kSettableFlags\[\] = \{(.*?)\};)",
                         &settable_table)) {
    return {"mount_dcfs.cc has no kSettableFlags"};
  }
  RE2 row(R"((?m)^\| `dcfs\.(\w+)`)");
  Names in_flags_table = FindAll(flags_section, row);
  Names settable = FindAll(settable_table, R"re("(\w+)")re");
  // The names the wrapper compares, and those of its table.
  Names options = FindAll(mount_dcfs_cc, R"re(name == "(\w+)")re");
  options.insert(settable.begin(), settable.end());
  // Refused, not an option.
  options.erase("allow_other");
  if (options.empty()) return {"mount_dcfs.cc has no options"};

  // main.cc defines no flag today; this is the guard for the next one. The
  // manual's entries are not all main.cc's (the logging flags are Abseil's), so
  // only this direction is checked.
  Names defined = FindAll(main_cc, R"(ABSL_FLAG\(\s*[^,]+,\s*(\w+),)");
  std::vector<std::string> problems;
  Require(defined, in_flags_table,
          "in main.cc, not in the manual; fix: add a `dcfs.NAME` row to the "
          "Flags table in docs/manual.md",
          problems);
  Require(defined, settable,
          "ABSL_FLAG in main.cc, not settable in mount_dcfs.cc; fix: add the "
          "name to kSettableFlags[] in dcfs/mount_dcfs.cc",
          problems);
  Names documented = in_flags_table;
  documented.merge(FindAll(options_section, row));
  documented.merge(FindAll(flags_section, R"((?m)^- `dcfs\.(\w+)`)"));
  Require(options, documented,
          "in mount_dcfs.cc, not in the manual; fix: add a `dcfs.NAME` row to "
          "the Options or Flags table in docs/manual.md",
          problems);
  return problems;
}

using List = std::vector<std::string_view>;

std::string MainCc(const List &flags) {
  std::string text;
  for (std::string_view flag : flags) {
    absl::StrAppend(&text, "ABSL_FLAG(std::string, ", flag, ", \"\", \"\");\n");
  }
  return text;
}

std::string Rows(const List &names) {
  std::string text;
  for (std::string_view name : names) {
    absl::StrAppend(&text, "| `dcfs.", name, "` | string | help |\n");
  }
  return text;
}

std::string Manual(const List &flags) {
  return absl::StrCat("# dcfs\n\n### Options\n\n", Rows({"fstype"}),
                      "\n### Flags\n\n", Rows(flags), "\n## Next\n");
}

std::string MountDcfsCc(const List &options, const List &settable) {
  std::string text;
  for (std::string_view option : options) {
    absl::StrAppend(&text, "  if (name == \"", option, "\") {}\n");
  }
  absl::StrAppend(&text, "constexpr std::string_view kSettableFlags[] = {\n");
  for (std::string_view flag : settable) {
    absl::StrAppend(&text, "  \"", flag, "\",\n");
  }
  absl::StrAppend(&text, "};\n");
  return text;
}

TEST(FlagsConsistencyTest, FilesThatAgreeHaveNoProblem) {
  EXPECT_THAT(
      Problems(MainCc({"source", "cache_db"}), Manual({"source", "cache_db"}),
               MountDcfsCc({"fstype", "allow_other"}, {"source", "cache_db"})),
      IsEmpty());
}

TEST(FlagsConsistencyTest, AFlagMissingFromTheManualIsAProblem) {
  EXPECT_THAT(Problems(MainCc({"source", "cache_db"}), Manual({"source"}),
                       MountDcfsCc({"fstype"}, {"source", "cache_db"})),
              Contains("cache_db: in main.cc, not in the manual; fix: add a "
                       "`dcfs.NAME` row to the Flags table in docs/manual.md"));
}

// The manual's Flags section also lists Abseil's logging flags, which main.cc
// does not define.
TEST(FlagsConsistencyTest, AManualFlagThatMainDoesNotDefineIsNoProblem) {
  EXPECT_THAT(Problems(MainCc({"source"}), Manual({"source", "v"}),
                       MountDcfsCc({"fstype"}, {"source"})),
              IsEmpty());
}

TEST(FlagsConsistencyTest, AFlagTheWrapperCannotSetIsAProblem) {
  EXPECT_THAT(
      Problems(MainCc({"source", "extra"}), Manual({"source", "extra"}),
               MountDcfsCc({"fstype"}, {"source"})),
      ElementsAre("extra: ABSL_FLAG in main.cc, not settable in "
                  "mount_dcfs.cc; fix: add the name to kSettableFlags[] in "
                  "dcfs/mount_dcfs.cc"));
}

TEST(FlagsConsistencyTest, AWrapperOptionMissingFromTheManualIsAProblem) {
  EXPECT_THAT(Problems(MainCc({"source"}), Manual({"source"}),
                       MountDcfsCc({"fstype", "newopt"}, {"source"})),
              ElementsAre("newopt: in mount_dcfs.cc, not in the manual; fix: "
                          "add a `dcfs.NAME` row to the Options or Flags "
                          "table in docs/manual.md"));
}

TEST(FlagsConsistencyTest, AFileWithoutWhatIsReadIsAProblem) {
  std::string wrapper = MountDcfsCc({"fstype"}, {"source"});
  EXPECT_THAT(Problems("", "### Options\n## Next\n", wrapper),
              ElementsAre("docs/manual.md has no Flags section"));
  EXPECT_THAT(Problems("", "### Flags\n## Next\n", wrapper),
              ElementsAre("docs/manual.md has no Options section"));
  EXPECT_THAT(Problems("", Manual({}), ""),
              ElementsAre("mount_dcfs.cc has no kSettableFlags"));
  EXPECT_THAT(Problems("", Manual({}), MountDcfsCc({}, {})),
              ElementsAre("mount_dcfs.cc has no options"));
}

TEST(FlagsConsistencyTest, TheTreesFilesAgree) {
  ASSERT_OK_AND_ASSIGN(std::string main_cc,
                       ScriptReadFile(ScriptPathFromEnv("MAIN_CC")));
  ASSERT_OK_AND_ASSIGN(std::string manual,
                       ScriptReadFile(ScriptPathFromEnv("MANUAL")));
  ASSERT_OK_AND_ASSIGN(std::string mount_dcfs_cc,
                       ScriptReadFile(ScriptPathFromEnv("MOUNT_DCFS_CC")));
  EXPECT_THAT(Problems(main_cc, manual, mount_dcfs_cc), IsEmpty());
}

}  // namespace
}  // namespace dcfs
