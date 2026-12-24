// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of guest_closure.h: which scripts a guest script needs and what
// the archive of a test's scripts holds, over made up scripts.
#include "test/qemu/guest_closure.h"

#include <string>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/cpio_newc.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

TEST(Names, SourcedRunAndPassedOnFilesAreNamed) {
  GuestClosureTexts texts = {
      {"a.sh", ""}, {"b.sh", ""}, {"c.sh", ""}, {"d.sh", ""}};
  EXPECT_THAT(GuestClosureNames(". \"$(dirname \"$0\")/a.sh\"\n"
                                "sh /tests/b.sh \"$1\"\n"
                                "run \"$dir/c.sh\" x\n",
                                texts),
              ElementsAre("a.sh", "b.sh", "c.sh"));
}

TEST(Names, ACommentLineNamesNothing) {
  GuestClosureTexts texts = {{"a.sh", ""}, {"b.sh", ""}};
  EXPECT_THAT(GuestClosureNames("# see a.sh\n\t# and b.sh\n", texts),
              IsEmpty());
}

TEST(Names, AWordThatOnlyStartsWithAFileNameIsNotIt) {
  GuestClosureTexts texts = {{"xfstests.sh", ""}, {"lib.sh", ""}};
  EXPECT_THAT(
      GuestClosureNames("awk -f xfstests.shard.awk\n. my_lib.sh2\n", texts),
      IsEmpty());
}

TEST(Closures, AreTransitiveAndLeaveOutTheScriptItself) {
  GuestClosureTexts texts = {{"top.sh", ". lib.sh\n. mid.sh\n"},
                             {"mid.sh", ". lib.sh\n. base.sh\n"},
                             {"lib.sh", "echo lib\n"},
                             {"base.sh", "echo base\n"},
                             {"init", ". /tests/lib.sh\n"}};
  EXPECT_THAT(GuestClosures(texts),
              UnorderedElementsAre(
                  Pair("top.sh", ElementsAre("base.sh", "lib.sh", "mid.sh")),
                  Pair("mid.sh", ElementsAre("base.sh", "lib.sh")),
                  Pair("lib.sh", IsEmpty()), Pair("base.sh", IsEmpty())));
}

TEST(Closures, SurviveScriptsThatNameEachOther) {
  GuestClosureTexts texts = {{"a.sh", ". b.sh\n"},
                             {"b.sh", ". a.sh\n. a.sh\n"}};
  EXPECT_THAT(GuestClosures(texts),
              UnorderedElementsAre(Pair("a.sh", ElementsAre("b.sh")),
                                   Pair("b.sh", ElementsAre("a.sh"))));
}

// What guest/init names, as the real one does: an image script, and one each
// for RAM disks and a systemd image.
GuestClosureTexts Guest() {
  return {{"init",
           ". /tests/cost_lib.sh\n. /tests/ramdisk_lib.sh\n"
           "sh /tests/systemd_install.sh\n"},
          {"cost_lib.sh", "echo cost\n"},
          {"ramdisk_lib.sh", "echo ram\n"},
          {"systemd_install.sh", "ExecStart=/tests/systemd_run.sh\n"},
          {"systemd_run.sh", ". /tests/lib.sh\n"},
          {"lib.sh", "echo lib\n"},
          {"cancel.sh", ". \"$(dirname \"$0\")/lib.sh\"\n. cost_lib.sh\n"},
          {"idle.sh", ". lib.sh\n"}};
}

const absl::NoDestructor<std::vector<std::string>> kImage(
    std::vector<std::string>{"cost_lib.sh"});

TEST(ScriptsFor, HoldsTheScriptAndWhatItNeedsLessTheImage) {
  absl::StatusOr<GuestClosureScripts> scripts =
      GuestClosureScriptsFor(Guest(), "cancel.sh", false, false, (*kImage));
  ASSERT_THAT(scripts, IsOk());
  EXPECT_THAT(scripts->list, ElementsAre("cancel.sh", "cost_lib.sh", "lib.sh"));
  EXPECT_EQ(scripts->archive,
            ScriptsArchive({{"cancel.sh",
                             ". \"$(dirname \"$0\")/lib.sh\"\n"
                             ". cost_lib.sh\n"},
                            {"lib.sh", "echo lib\n"}}));
}

TEST(ScriptsFor, AddsWhatInitAddsForRamDisksAndASystemdImage) {
  absl::StatusOr<GuestClosureScripts> ram =
      GuestClosureScriptsFor(Guest(), "idle.sh", true, false, (*kImage));
  ASSERT_THAT(ram, IsOk());
  EXPECT_THAT(ram->list, ElementsAre("idle.sh", "lib.sh", "ramdisk_lib.sh"));
  absl::StatusOr<GuestClosureScripts> systemd =
      GuestClosureScriptsFor(Guest(), "idle.sh", false, true, (*kImage));
  ASSERT_THAT(systemd, IsOk());
  EXPECT_THAT(
      systemd->list,
      ElementsAre("idle.sh", "lib.sh", "systemd_install.sh", "systemd_run.sh"));
}

// A systemd test whose program is a binary in the image has no script: the
// archive holds what guest/init adds for the image, and what that needs.
TEST(ScriptsFor, ATestWithNoScriptHoldsWhatTheSystemdImageNeeds) {
  absl::StatusOr<GuestClosureScripts> systemd =
      GuestClosureScriptsFor(Guest(), "", false, true, (*kImage));
  ASSERT_THAT(systemd, IsOk());
  EXPECT_THAT(systemd->list,
              ElementsAre("lib.sh", "systemd_install.sh", "systemd_run.sh"));
}

// Bazel keys a test on the digest of the archive: a change to a script the
// test does not need must not change the archive or the list.
TEST(ScriptsFor, DoesNotChangeWhenAScriptItDoesNotNeedDoes) {
  GuestClosureTexts changed = Guest();
  changed["idle.sh"] = ". lib.sh\n# a new comment\necho fault_lib.sh\n";
  changed["fault_lib.sh"] = "echo new\n";
  absl::StatusOr<GuestClosureScripts> before =
      GuestClosureScriptsFor(Guest(), "cancel.sh", false, false, (*kImage));
  absl::StatusOr<GuestClosureScripts> after =
      GuestClosureScriptsFor(changed, "cancel.sh", false, false, (*kImage));
  ASSERT_THAT(before, IsOk());
  ASSERT_THAT(after, IsOk());
  EXPECT_EQ(before->archive, after->archive);
  EXPECT_EQ(before->list, after->list);
}

TEST(ScriptsFor, ChangesWhenAScriptItNeedsDoes) {
  GuestClosureTexts changed = Guest();
  changed["lib.sh"] = "echo another lib\n";
  EXPECT_NE(
      GuestClosureScriptsFor(Guest(), "cancel.sh", false, false, (*kImage))
          ->archive,
      GuestClosureScriptsFor(changed, "cancel.sh", false, false, (*kImage))
          ->archive);
}

TEST(ScriptsFor, RefusesWhatItCannotMake) {
  GuestClosureTexts init_names_more = Guest();
  init_names_more["init"] += ". /tests/lib.sh\n";
  EXPECT_THAT(GuestClosureScriptsFor(init_names_more, "cancel.sh", false, false,
                                     (*kImage)),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("guest/init names")));
  GuestClosureTexts image_needs = Guest();
  image_needs["cost_lib.sh"] = ". lib.sh\n";
  EXPECT_THAT(
      GuestClosureScriptsFor(image_needs, "cancel.sh", false, false, (*kImage)),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               HasSubstr("cost_lib.sh")));
  GuestClosureTexts no_init = Guest();
  no_init.erase("init");
  EXPECT_THAT(
      GuestClosureScriptsFor(no_init, "cancel.sh", false, false, (*kImage)),
      StatusIs(absl::StatusCode::kNotFound, HasSubstr("guest/init")));
  EXPECT_THAT(
      GuestClosureScriptsFor(Guest(), "nothere.sh", false, false, (*kImage)),
      StatusIs(absl::StatusCode::kNotFound, HasSubstr("nothere.sh")));
  EXPECT_THAT(GuestClosureScriptsFor(Guest(), "init", false, false, (*kImage)),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("init")));
}

// Row F2007: the rare helpers a guest's scripts name are the ones its image
// holds, and neither more nor fewer.
const absl::NoDestructor<absl::btree_set<std::string>> kRare(
    absl::btree_set<std::string>{"golden_expand", "dcfs_bench"});

TEST(Helpers, AreNamedByACodeLineOnly) {
  GuestClosureTexts texts = {
      {"a.sh", "# golden_expand is not run here\nBENCH=/bin/dcfs_bench\n"},
      {"b.sh", "echo my_golden_expand2\n"}};
  EXPECT_THAT(GuestHelpersNamed(texts, {"a.sh", "b.sh"}, (*kRare)),
              UnorderedElementsAre("dcfs_bench"));
}

TEST(Helpers, AScriptNamingOneTheImageLacksIsRefusedWithTheFix) {
  GuestClosureTexts texts = {{"a.sh", "/bin/golden_expand x\n"}};
  absl::Status status = CheckGuestHelpers(texts, {"a.sh"}, (*kRare), {});
  EXPECT_THAT(status, StatusIs(absl::StatusCode::kFailedPrecondition,
                               HasSubstr("name golden_expand")));
  EXPECT_THAT(status.ToString(), HasSubstr("fix: add golden_expand"));
  EXPECT_THAT(status.ToString(), HasSubstr("guest_helpers.bzl"));
}

TEST(Helpers, OneNoScriptNamesIsRefusedWithTheFix) {
  GuestClosureTexts texts = {{"a.sh", "echo hi\n"}};
  absl::Status status =
      CheckGuestHelpers(texts, {"a.sh"}, (*kRare), {"golden_expand"});
  EXPECT_THAT(status, StatusIs(absl::StatusCode::kFailedPrecondition,
                               HasSubstr("none of its scripts")));
  EXPECT_THAT(status.ToString(), HasSubstr("fix: delete golden_expand"));
}

TEST(Helpers, ANameBuiltFromAVariableIsRefusedUnlessTheLineSaysWhy) {
  GuestClosureTexts texts = {{"a.sh", "\"/bin/$tool\" x\n"}};
  EXPECT_THAT(CheckGuestHelpers(texts, {"a.sh"}, (*kRare), {}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("built from a variable")));
  texts["a.sh"] = "\"/bin/$tool\" x # helper-name-ok: a shim\n";
  EXPECT_THAT(CheckGuestHelpers(texts, {"a.sh"}, (*kRare), {}), IsOk());
}

TEST(Helpers, TheRightSetPasses) {
  GuestClosureTexts texts = {{"a.sh", "/bin/golden_expand x\n"}};
  EXPECT_THAT(CheckGuestHelpers(texts, {"a.sh"}, (*kRare), {"golden_expand"}),
              IsOk());
}

TEST(Helpers, AreInTheArchiveUnderBin) {
  GuestClosureTexts texts = Guest();
  absl::StatusOr<GuestClosureScripts> with = GuestClosureScriptsFor(
      texts, "cancel.sh", false, false, (*kImage), {{"dcfs_bench", "ELF"}});
  ASSERT_THAT(with, IsOk());
  absl::StatusOr<GuestClosureScripts> without =
      GuestClosureScriptsFor(texts, "cancel.sh", false, false, (*kImage));
  ASSERT_THAT(without, IsOk());
  EXPECT_THAT(with->archive, HasSubstr("bin/dcfs_bench"));
  EXPECT_THAT(without->archive, ::testing::Not(HasSubstr("bin/dcfs_bench")));
  EXPECT_THAT(with->list, ElementsAre("cancel.sh", "cost_lib.sh", "lib.sh"));
}

}  // namespace
}  // namespace dcfs
