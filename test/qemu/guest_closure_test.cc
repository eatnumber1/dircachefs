// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of guest_closure.h: which scripts a guest script needs and what
// the archive of a test's scripts holds, over made up scripts.
#include "test/qemu/guest_closure.h"

#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/cpio_newc.h"

namespace dcfs::guest_closure {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

TEST(Names, SourcedRunAndPassedOnFilesAreNamed) {
  Texts texts = {{"a.sh", ""}, {"b.sh", ""}, {"c.sh", ""}, {"d.sh", ""}};
  EXPECT_THAT(Names(". \"$(dirname \"$0\")/a.sh\"\n"
                    "sh /tests/b.sh \"$1\"\n"
                    "run \"$dir/c.sh\" x\n",
                    texts),
              ElementsAre("a.sh", "b.sh", "c.sh"));
}

TEST(Names, ACommentLineNamesNothing) {
  Texts texts = {{"a.sh", ""}, {"b.sh", ""}};
  EXPECT_THAT(Names("# see a.sh\n\t# and b.sh\n", texts), IsEmpty());
}

TEST(Names, AWordThatOnlyStartsWithAFileNameIsNotIt) {
  Texts texts = {{"xfstests.sh", ""}, {"lib.sh", ""}};
  EXPECT_THAT(Names("awk -f xfstests.shard.awk\n. my_lib.sh2\n", texts),
              IsEmpty());
}

TEST(Closures, AreTransitiveAndLeaveOutTheScriptItself) {
  Texts texts = {{"top.sh", ". lib.sh\n. mid.sh\n"},
                 {"mid.sh", ". lib.sh\n. base.sh\n"},
                 {"lib.sh", "echo lib\n"},
                 {"base.sh", "echo base\n"},
                 {"init", ". /tests/lib.sh\n"}};
  EXPECT_THAT(Closures(texts),
              UnorderedElementsAre(
                  Pair("top.sh", ElementsAre("base.sh", "lib.sh", "mid.sh")),
                  Pair("mid.sh", ElementsAre("base.sh", "lib.sh")),
                  Pair("lib.sh", IsEmpty()), Pair("base.sh", IsEmpty())));
}

TEST(Closures, SurviveScriptsThatNameEachOther) {
  Texts texts = {{"a.sh", ". b.sh\n"}, {"b.sh", ". a.sh\n. a.sh\n"}};
  EXPECT_THAT(Closures(texts),
              UnorderedElementsAre(Pair("a.sh", ElementsAre("b.sh")),
                                   Pair("b.sh", ElementsAre("a.sh"))));
}

// What guest/init names, as the real one does: an image script, and one each
// for RAM disks and a systemd image.
Texts Guest() {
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

const std::vector<std::string> kImage = {"cost_lib.sh"};

TEST(ScriptsFor, HoldsTheScriptAndWhatItNeedsLessTheImage) {
  absl::StatusOr<Scripts> scripts =
      ScriptsFor(Guest(), "cancel.sh", false, false, kImage);
  ASSERT_THAT(scripts, IsOk());
  EXPECT_THAT(scripts->list, ElementsAre("cancel.sh", "cost_lib.sh", "lib.sh"));
  EXPECT_EQ(scripts->archive,
            cpio::ScriptsArchive({{"cancel.sh",
                                   ". \"$(dirname \"$0\")/lib.sh\"\n"
                                   ". cost_lib.sh\n"},
                                  {"lib.sh", "echo lib\n"}}));
}

TEST(ScriptsFor, AddsWhatInitAddsForRamDisksAndASystemdImage) {
  absl::StatusOr<Scripts> ram =
      ScriptsFor(Guest(), "idle.sh", true, false, kImage);
  ASSERT_THAT(ram, IsOk());
  EXPECT_THAT(ram->list, ElementsAre("idle.sh", "lib.sh", "ramdisk_lib.sh"));
  absl::StatusOr<Scripts> systemd =
      ScriptsFor(Guest(), "idle.sh", false, true, kImage);
  ASSERT_THAT(systemd, IsOk());
  EXPECT_THAT(
      systemd->list,
      ElementsAre("idle.sh", "lib.sh", "systemd_install.sh", "systemd_run.sh"));
}

// A systemd test whose program is a binary in the image has no script: the
// archive holds what guest/init adds for the image, and what that needs.
TEST(ScriptsFor, ATestWithNoScriptHoldsWhatTheSystemdImageNeeds) {
  absl::StatusOr<Scripts> systemd =
      ScriptsFor(Guest(), "", false, true, kImage);
  ASSERT_THAT(systemd, IsOk());
  EXPECT_THAT(systemd->list,
              ElementsAre("lib.sh", "systemd_install.sh", "systemd_run.sh"));
}

// Bazel keys a test on the digest of the archive: a change to a script the
// test does not need must not change the archive or the list.
TEST(ScriptsFor, DoesNotChangeWhenAScriptItDoesNotNeedDoes) {
  Texts changed = Guest();
  changed["idle.sh"] = ". lib.sh\n# a new comment\necho fault_lib.sh\n";
  changed["fault_lib.sh"] = "echo new\n";
  absl::StatusOr<Scripts> before =
      ScriptsFor(Guest(), "cancel.sh", false, false, kImage);
  absl::StatusOr<Scripts> after =
      ScriptsFor(changed, "cancel.sh", false, false, kImage);
  ASSERT_THAT(before, IsOk());
  ASSERT_THAT(after, IsOk());
  EXPECT_EQ(before->archive, after->archive);
  EXPECT_EQ(before->list, after->list);
}

TEST(ScriptsFor, ChangesWhenAScriptItNeedsDoes) {
  Texts changed = Guest();
  changed["lib.sh"] = "echo another lib\n";
  EXPECT_NE(ScriptsFor(Guest(), "cancel.sh", false, false, kImage)->archive,
            ScriptsFor(changed, "cancel.sh", false, false, kImage)->archive);
}

TEST(ScriptsFor, RefusesWhatItCannotMake) {
  Texts init_names_more = Guest();
  init_names_more["init"] += ". /tests/lib.sh\n";
  EXPECT_THAT(ScriptsFor(init_names_more, "cancel.sh", false, false, kImage),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("guest/init names")));
  Texts image_needs = Guest();
  image_needs["cost_lib.sh"] = ". lib.sh\n";
  EXPECT_THAT(ScriptsFor(image_needs, "cancel.sh", false, false, kImage),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("cost_lib.sh")));
  Texts no_init = Guest();
  no_init.erase("init");
  EXPECT_THAT(ScriptsFor(no_init, "cancel.sh", false, false, kImage),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("guest/init")));
  EXPECT_THAT(ScriptsFor(Guest(), "nothere.sh", false, false, kImage),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("nothere.sh")));
  EXPECT_THAT(ScriptsFor(Guest(), "init", false, false, kImage),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("init")));
}

}  // namespace
}  // namespace dcfs::guest_closure
