// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What guest/sibylfs.h and guest/sibylfs_accounts.h say of texts, on the host.
// The programs themselves are sibylfs_run_test's.
#include "test/qemu/guest/sibylfs.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/sibylfs_accounts.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::IsEmpty;

auto Is(SibylfsVerdict verdict, std::string_view reason) {
  return AllOf(Field("verdict", &SibylfsResult::verdict, verdict),
               Field("reason", &SibylfsResult::reason, reason));
}

TEST(ReadSibylfsCheckTest, TheVerdictIsALineOfItsOwn) {
  EXPECT_THAT(ReadSibylfsCheck("x\n# trace accepted\n"),
              Is(SibylfsVerdict::kAllowed, ""));
  EXPECT_THAT(ReadSibylfsCheck("# trace not accepted\n"),
              Is(SibylfsVerdict::kRejected, ""));
  EXPECT_THAT(ReadSibylfsCheck("not # trace accepted\n"),
              Is(SibylfsVerdict::kNone, "not # trace accepted\n"));
}

TEST(ReadSibylfsCheckTest, ARejectionHasTheFirstObjection) {
  EXPECT_THAT(ReadSibylfsCheck("# Error: 6: RV_none\n"
                               "#   unexpected results: RV_none\n"
                               "#   allowed are only: EEXIST\n"
                               "#   unexpected results: EPERM\n"
                               "# trace not accepted\n"),
              Is(SibylfsVerdict::kRejected,
                 "#   unexpected results: RV_none #   allowed are only: "
                 "EEXIST"));
  EXPECT_THAT(ReadSibylfsCheck("# trace not accepted\nunexpected results"),
              Is(SibylfsVerdict::kRejected, "unexpected results"));
}

// The suite's archive in small: a script written by hand at the top and two in
// a directory, seven generated ones, one for the checker alone and a copy.
absl::StatusOr<std::vector<std::string>> Chosen(std::string_view selection) {
  std::vector<std::string> members = {"suite-0123/", "suite-0123/test-suite/"};
  for (std::string_view name :
       {"README.md", "open/", "open/g5-int.trace", "open/g1-int.trace",
        "open/g2-int.trace", "open/g3-int.trace", "open/g4-int.trace",
        "open/g0-int.trace", "open/adhoc_a-int.trace", "open/adhoc_b-int.trace",
        "adhoc_c-int.trace", "open/g6-check-int.trace",
        "open.tmpl/adhoc_a-int.trace", "open/readme.txt"}) {
    members.push_back(absl::StrCat("suite-0123/test-suite/", name));
  }
  return SibylfsScripts(members, selection);
}

TEST(SibylfsScriptsTest, AdhocIsEachScriptWrittenByHandOnce) {
  EXPECT_THAT(
      Chosen("adhoc"),
      IsOkAndHolds(ElementsAre("adhoc_c-int.trace", "open/adhoc_a-int.trace",
                               "open/adhoc_b-int.trace")));
}

TEST(SibylfsScriptsTest, APartIsEveryNthGeneratedScript) {
  EXPECT_THAT(Chosen("1/3"), IsOkAndHolds(ElementsAre("open/g1-int.trace",
                                                      "open/g4-int.trace")));
  EXPECT_THAT(Chosen("00/3"), IsOkAndHolds(ElementsAre("open/g0-int.trace",
                                                       "open/g3-int.trace")));
}

TEST(SibylfsScriptsTest, ThePartsTogetherAreEveryScript) {
  EXPECT_THAT(Chosen("adhoc,0/3,1/3,2/3"),
              IsOkAndHolds(ElementsAre(
                  "adhoc_c-int.trace", "open/adhoc_a-int.trace",
                  "open/adhoc_b-int.trace", "open/g0-int.trace",
                  "open/g1-int.trace", "open/g2-int.trace", "open/g3-int.trace",
                  "open/g4-int.trace", "open/g5-int.trace")));
}

TEST(SibylfsScriptsTest, AnyOtherSelectionIsRefused) {
  for (std::string_view selection :
       {"", "adhoc_", "all", "16/16", "0/0", "1/0", "a/b", "1/", "/3", "-1/3",
        "1/2/3", "adhoc,16/16", "adhoc,,0/16", ",adhoc", "adhoc,", "adhoc 0/16",
        "0/16x", "6/7"}) {
    EXPECT_THAT(Chosen(selection), StatusIs(absl::StatusCode::kInvalidArgument))
        << selection;
  }
}

TEST(SibylfsListedTest, CommentsAreNoScripts) {
  EXPECT_THAT(SibylfsListed("# why\n#\n\na-int.trace\nb/c-int.trace\n"),
              ElementsAre("a-int.trace", "b/c-int.trace"));
}

SibylfsResult Allowed() { return {.verdict = SibylfsVerdict::kAllowed}; }

SibylfsResult Rejected(std::string reason = "") {
  return {.verdict = SibylfsVerdict::kRejected, .reason = std::move(reason)};
}

TEST(SibylfsUnexpectedTest, ARejectionThatIsNotListedAndAMissingVerdictAre) {
  SibylfsResults results = {
      {"a", {}},
      {"b", Rejected("below")},
      {"c", Rejected("known")},
      {"d", Rejected("new")},
      {"e", Allowed()},
      {"f", Allowed()},
      {"g", Allowed()},
      {"h", Allowed()},
  };
  EXPECT_THAT(SibylfsUnexpected(results, {{"a", "b"}}, {{"c", "e", "z"}}),
              ElementsAre("no verdict: a: ", "rejected: d: new"));
  EXPECT_THAT(SibylfsNowAllowed(results, {{"c", "e", "z"}}), ElementsAre("e"));
}

TEST(SibylfsUnexpectedTest, FewerThanHalfAllowedIsNoRun) {
  SibylfsResults results = {{"a", Rejected()}, {"b", Allowed()}};
  std::vector<std::string> listed = {"a", "c"};
  EXPECT_THAT(SibylfsUnexpected(results, listed, {}), IsEmpty());
  results["c"] = Rejected();
  EXPECT_THAT(SibylfsUnexpected(results, listed, {}),
              ElementsAre("only 1 of 3 scripts are allowed"));
  EXPECT_THAT(SibylfsUnexpected({}, {}, {}),
              ElementsAre("only 0 of 0 scripts are allowed"));
}

// `accounts` after the commands, one a line.
absl::StatusOr<Accounts> After(Accounts accounts, std::string_view commands) {
  for (std::string_view command : absl::StrSplit(commands, '\n')) {
    std::vector<std::string> argv = absl::StrSplit(command, ' ');
    absl::StatusOr<Accounts> changed = ChangeAccounts(accounts, argv);
    if (!changed.ok()) return changed;
    accounts = *changed;
  }
  return accounts;
}

auto Have(std::string_view passwd, std::string_view group) {
  return AllOf(Field("passwd", &Accounts::passwd, passwd),
               Field("group", &Accounts::group, group));
}

const Accounts &Root() {
  static const absl::NoDestructor<Accounts> kRoot(Accounts{
      .passwd =
          "root:x:0:0:root:/:/bin/sh\nnobody:x:65534:65534::/:/bin/false\n",
      .group = "root:x:0:\nnobody:x:65534:\n"});
  return *kRoot;
}

TEST(ChangeAccountsTest, AUserHasItsShellAndAGroupOfItsOwn) {
  EXPECT_THAT(After(Root(), "groupadd g\nuseradd -s /bin/false u"),
              IsOkAndHolds(Have(
                  absl::StrCat(Root().passwd, "u:x:1001:1001::/:/bin/false\n"),
                  absl::StrCat(Root().group, "g:x:1000:\nu:x:1001:\n"))));
}

TEST(ChangeAccountsTest, UsersJoinAGroupInTheirOrder) {
  EXPECT_THAT(After(Root(), "groupadd g\nadduser u g\nadduser v g"),
              IsOkAndHolds(Have(Root().passwd,
                                absl::StrCat(Root().group, "g:x:1000:u,v\n"))));
}

TEST(ChangeAccountsTest, WhatIsDeletedIsGone) {
  EXPECT_THAT(After(Root(),
                    "groupadd g\nuseradd -s /bin/false u\n"
                    "userdel u\ngroupdel g"),
              IsOkAndHolds(Have(Root().passwd, Root().group)));
}

TEST(ChangeAccountsTest, WhatCannotBeDoneIsAnError) {
  for (std::string_view command :
       {"useradd -s /bin/false root", "groupadd root"}) {
    EXPECT_THAT(After(Root(), command),
                StatusIs(absl::StatusCode::kAlreadyExists))
        << command;
  }
  EXPECT_THAT(After(Root(), "adduser root g"),
              StatusIs(absl::StatusCode::kNotFound));
  for (std::string_view command :
       {"", "usermod u", "useradd u", "useradd -m /bin/false u", "adduser u",
        "userdel", "groupadd", "groupdel"}) {
    EXPECT_THAT(After(Root(), command),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << command;
  }
}

}  // namespace
}  // namespace dcfs
