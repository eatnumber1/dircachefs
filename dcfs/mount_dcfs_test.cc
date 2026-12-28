// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Step 15.1: the mount.dcfs wrapper's pure parts: the mount(8) helper
// command line, the split of its options into dcfs's and the underlying
// mount's, the exit statuses, the startup report the daemon sends the
// waiting wrapper, and the mountinfo check for a remount. The wrapper's
// behavior as a program is test/qemu/guest/mount_dcfs_test.cc.
#include "dcfs/mount_dcfs.h"

#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)

#include <cerrno>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/flags/commandlineflag.h"
#include "absl/flags/reflection.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "dcfs/exit_status.h"
#include "dcfs/mount_flags.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
using ::testing::Pair;

using Strings = std::vector<std::string>;

// --- mount(8)'s helper command line ----------------------------------------

TEST(ParseHelperArgsTest, SourceMountpointAndOptions) {
  EXPECT_THAT(
      ParseHelperArgs(Strings{"/dev/sdb1", "/data", "-o", "noatime,ro"}),
      IsOkAndHolds(
          AllOf(Field(&HelperArgs::source, "/dev/sdb1"),
                Field(&HelperArgs::mountpoint, "/data"),
                Field(&HelperArgs::options, ElementsAre("noatime", "ro")))));
}

// A comma inside double quotes is part of the option, as libmount and the
// kernel's SELinux parser read it (security/selinux/hooks.c,
// selinux_sb_eat_lsm_opts): the MLS range of a context= label has one.
TEST(ParseHelperArgsTest, ACommaInDoubleQuotesIsPartOfTheOption) {
  EXPECT_THAT(
      ParseHelperArgs(
          Strings{"/dev/sdb1", "/data", "-o", R"(context="a:s0:c1,c2",ro)"}),
      IsOkAndHolds(Field(&HelperArgs::options,
                         ElementsAre(R"(context="a:s0:c1,c2")", "ro"))));
  // Only a quote right after the `=` opens one: a quote inside a value (a
  // cache path with one) is the value's, and its commas still split. mount(8)
  // drops such an option and the rest of the line before the helper runs
  // (mount_libmount_options_test), so this is for a direct call.
  EXPECT_THAT(
      ParseHelperArgs(
          Strings{"/dev/sdb1", "/data", "-o", R"(cache_db=/c/a"b,foreground)"}),
      IsOkAndHolds(Field(&HelperArgs::options,
                         ElementsAre(R"(cache_db=/c/a"b)", "foreground"))));
}

// Only the first `=` of an option is its name's end: a quote after a later one
// is the value's, and an option may end at its `=`.
TEST(ParseHelperArgsTest, TheEdgesOfTheOptionSplit) {
  EXPECT_THAT(
      ParseHelperArgs(Strings{"/dev/sdb1", "/data", "-o",
                              R"(cache_db=/c/a="b,foreground)"}),
      IsOkAndHolds(Field(&HelperArgs::options,
                         ElementsAre(R"(cache_db=/c/a="b)", "foreground"))));
  EXPECT_THAT(
      ParseHelperArgs(Strings{"/dev/sdb1", "/data", "-o", "ro,context="}),
      IsOkAndHolds(Field(&HelperArgs::options, ElementsAre("ro", "context="))));
}

// A quote that opens a value and never closes would swallow the options after
// it without a word: a usage error that names the option.
TEST(ParseHelperArgsTest, AnUnterminatedQuoteIsAUsageError) {
  absl::StatusOr<HelperArgs> parsed = ParseHelperArgs(
      Strings{"/dev/sdb1", "/data", "-o", R"(ro,context="a,foreground)"});
  EXPECT_THAT(parsed,
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("Option context:"),
                             HasSubstr("double quote is never closed"))));
  EXPECT_EQ(ExitStatusFor(parsed.status()), 1);
}

TEST(SplitHelperOptionsTest, AQuotedContextLosesItsQuotes) {
  EXPECT_THAT(
      SplitHelperOptions(Strings{R"(context="a:s0:c1,c2")"}),
      IsOkAndHolds(Field(&HelperOptions::context, Optional(Eq("a:s0:c1,c2")))));
  EXPECT_THAT(
      SplitHelperOptions(Strings{R"(context="")"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("needs a label")));
  // Only a pair of quotes around the whole value is dropped; a quote left
  // inside is the label's, which ChooseContext refuses.
  for (std::string_view odd : {R"("a)", R"(a")", R"(")"}) {
    EXPECT_THAT(SplitHelperOptions(Strings{absl::StrCat("context=", odd)}),
                IsOkAndHolds(Field(&HelperOptions::context, Optional(Eq(odd)))))
        << odd;
  }
}

TEST(ParseHelperArgsTest, OptionsMayComeBeforeThePositionals) {
  EXPECT_THAT(
      ParseHelperArgs(Strings{"-o", "ro", "UUID=aaaa", "/data"}),
      IsOkAndHolds(AllOf(Field(&HelperArgs::source, "UUID=aaaa"),
                         Field(&HelperArgs::mountpoint, "/data"),
                         Field(&HelperArgs::options, ElementsAre("ro")))));
}

TEST(ParseHelperArgsTest, RepeatedOptionsAccumulateInOrder) {
  EXPECT_THAT(
      ParseHelperArgs(Strings{"s", "m", "-o", "a,b", "-o", "c"}),
      IsOkAndHolds(Field(&HelperArgs::options, ElementsAre("a", "b", "c"))));
}

TEST(ParseHelperArgsTest, SingleLetterFlagsMayBeGrouped) {
  EXPECT_THAT(
      ParseHelperArgs(Strings{"s", "m", "-sfnv"}),
      IsOkAndHolds(AllOf(
          Field(&HelperArgs::sloppy, true), Field(&HelperArgs::fake, true),
          Field(&HelperArgs::no_mtab, true), Field(&HelperArgs::verbose, 1))));
  EXPECT_THAT(ParseHelperArgs(Strings{"s", "m", "-v", "-v"}),
              IsOkAndHolds(Field(&HelperArgs::verbose, 2)));
}

TEST(ParseHelperArgsTest, NamespaceTakesAnArgument) {
  EXPECT_THAT(ParseHelperArgs(Strings{"s", "m", "-N", "/proc/1/ns/mnt"}),
              IsOkAndHolds(Field(&HelperArgs::mount_namespace,
                                 Optional(Eq("/proc/1/ns/mnt")))));
}

TEST(ParseHelperArgsTest, AnEmptyOptionOfTheListIsLeftOut) {
  EXPECT_THAT(
      ParseHelperArgs(Strings{"-o", "ro,,nofail", "src", "mnt"}),
      IsOkAndHolds(Field(&HelperArgs::options, ElementsAre("ro", "nofail"))));
}

TEST(ParseHelperArgsTest, AttachedOptionArgument) {
  EXPECT_THAT(
      ParseHelperArgs(Strings{"s", "m", "-oro,sync"}),
      IsOkAndHolds(Field(&HelperArgs::options, ElementsAre("ro", "sync"))));
}

TEST(ParseHelperArgsTest, VersionNeedsNoPositionals) {
  EXPECT_THAT(ParseHelperArgs(Strings{"-V"}),
              IsOkAndHolds(Field(&HelperArgs::version, true)));
}

TEST(ParseHelperArgsTest, MissingMountpointIsAUsageError) {
  EXPECT_THAT(
      ParseHelperArgs(Strings{"/dev/sdb1"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("MOUNTPOINT")));
  EXPECT_THAT(
      ParseHelperArgs(Strings{}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("SOURCE")));
}

TEST(ParseHelperArgsTest, ExtraPositionalIsAUsageError) {
  EXPECT_THAT(ParseHelperArgs(Strings{"a", "b", "c"}),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("c")));
}

TEST(ParseHelperArgsTest, UnknownFlagAndMissingArgumentAreUsageErrors) {
  EXPECT_THAT(ParseHelperArgs(Strings{"s", "m", "-x"}),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("-x")));
  EXPECT_THAT(ParseHelperArgs(Strings{"-x", "s", "m"}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("Unknown option -x")));
  EXPECT_THAT(ParseHelperArgs(Strings{"s", "m", "-o"}),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("-o")));
  EXPECT_THAT(ParseHelperArgs(Strings{"s", "m", "-N"}),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("-N")));
}

// --- the option split (decision 6) -----------------------------------------

TEST(SplitHelperOptionsTest, TheOptionsThatAreNotItsOwnStayNative) {
  EXPECT_THAT(SplitHelperOptions(Strings{"rw", "nofail", "foreground"}),
              IsOkAndHolds(AllOf(Field(&HelperOptions::native_options,
                                       ElementsAre("rw", "nofail")),
                                 Field(&HelperOptions::foreground, true))));
}

TEST(SplitHelperOptionsTest, RemountRoSetsReadOnly) {
  EXPECT_THAT(SplitHelperOptions(Strings{"remount", "ro"}),
              IsOkAndHolds(AllOf(
                  Field(&HelperOptions::read_only, true),
                  Field(&HelperOptions::native_options, ElementsAre("ro")))));
}

// russ, 2026-12-21: "the mount helper may apply mount's generic flags to
// make our mount stricter, yes." A first mount takes nosuid, nodev and
// noexec, and suid, dev and exec, as requests (the last of each wins, as
// libmount's and the kernel's order does); they are no option of an
// underlying mount to refuse.
TEST(SplitHelperOptionsTest, TheGenericFlagsAreRequests) {
  absl::StatusOr<HelperOptions> split =
      SplitHelperOptions(Strings{"nosuid", "dev", "noexec", "cache_db=/c.db"});
  ASSERT_THAT(split, absl_testing::IsOk());
  EXPECT_EQ(split->mount_flags.nosuid, FlagRequest::kStricter);
  EXPECT_EQ(split->mount_flags.nodev, FlagRequest::kLooser);
  EXPECT_EQ(split->mount_flags.noexec, FlagRequest::kStricter);
  EXPECT_THAT(split->native_options, IsEmpty());

  absl::StatusOr<HelperOptions> last =
      SplitHelperOptions(Strings{"nosuid", "suid", "exec", "noexec"});
  ASSERT_THAT(last, absl_testing::IsOk());
  EXPECT_EQ(last->mount_flags.nosuid, FlagRequest::kLooser);
  EXPECT_EQ(last->mount_flags.nodev, FlagRequest::kUnasked);
  EXPECT_EQ(last->mount_flags.noexec, FlagRequest::kStricter);
}

// What libmount adds for `user` is stricter flags, which are requests too.
TEST(SplitHelperOptionsTest, WhatLibmountAddsForUserIsStricter) {
  absl::StatusOr<HelperOptions> split =
      SplitHelperOptions(Strings{"rw", "user", "noexec", "nosuid", "nodev"});
  ASSERT_THAT(split, absl_testing::IsOk());
  EXPECT_EQ(split->mount_flags.nosuid, FlagRequest::kStricter);
  EXPECT_EQ(split->mount_flags.nodev, FlagRequest::kStricter);
  EXPECT_EQ(split->mount_flags.noexec, FlagRequest::kStricter);
}

// A remount changes only ro and rw: the flags, like every option that is not
// dcfs's own, are ignored with the warning.
TEST(SplitHelperOptionsTest, ARemountIgnoresTheGenericFlags) {
  absl::StatusOr<HelperOptions> split =
      SplitHelperOptions(Strings{"remount", "nosuid", "exec"});
  ASSERT_THAT(split, absl_testing::IsOk());
  EXPECT_THAT(split->native_options, ElementsAre("nosuid", "exec"));
  EXPECT_EQ(split->mount_flags.nosuid, FlagRequest::kUnasked);
  EXPECT_EQ(split->mount_flags.noexec, FlagRequest::kUnasked);
}

// The last of ro and rw wins on a first mount, as the kernel applies them
// (vfs_parse_sb_flag); ro is no option to refuse.
TEST(SplitHelperOptionsTest, TheLastOfRoAndRwWinsOnAFirstMount) {
  std::pair<Strings, bool> cases[] = {
      {{}, false},          {{"ro"}, true},        {{"rw"}, false},
      {{"rw", "ro"}, true}, {{"ro", "rw"}, false},
  };
  for (const auto &[options, read_only] : cases) {
    EXPECT_THAT(SplitHelperOptions(options),
                IsOkAndHolds(AllOf(Field(&HelperOptions::read_only, read_only),
                                   Field(&HelperOptions::native_options,
                                         Not(Contains("ro"))))))
        << absl::StrJoin(options, ",");
  }
}

TEST(SplitHelperOptionsTest, AnUnknownOptionNamesItself) {
  for (std::string_view option : {"bogus", "bogus=1", "cache_dbs=/c.db"}) {
    EXPECT_THAT(
        SplitHelperOptions(Strings{std::string(option), "cache_db=/c.db"}),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 HasSubstr(absl::StrCat("Unknown option ", option, " "))));
  }
}

// dcfs's options had a prefix, `dcfs.`, up to 0.3.0. russ, 2026-12-26: "Let's
// drop it", and "No need to make the old names special cases."
TEST(SplitHelperOptionsTest, ANameWithTheOldPrefixIsUnknown) {
  for (std::string_view option :
       {"dcfs.cache_db=/c.db", "dcfs.ro", "dcfs.foreground",
        "dcfs.mountpoints=a", "dcfs.context=a:b:c", "dcfs.v=1"}) {
    absl::StatusOr<HelperOptions> split =
        SplitHelperOptions(Strings{std::string(option)});
    EXPECT_THAT(
        split,
        StatusIs(absl::StatusCode::kInvalidArgument,
                 HasSubstr(absl::StrCat("Unknown option ", option, " "))));
    EXPECT_EQ(ExitStatusFor(split.status()), 1);
  }
}

// How long the kernel keeps what it cached is no longer a setting (it never
// expires), so an fstab line that still names one of the old timeouts is
// refused as unknown, a usage error, and noticed.
TEST(SplitHelperOptionsTest, TheRemovedTimeoutsAreUnknownOptions) {
  constexpr std::string_view kOldLines[] = {"attr_timeout_sec=3600",
                                            "entry_timeout_sec=3600"};
  for (std::string_view option : kOldLines) {
    SCOPED_TRACE(option);
    absl::StatusOr<HelperOptions> split =
        SplitHelperOptions(Strings{std::string(option)});
    EXPECT_THAT(split,
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr(absl::StrCat("Unknown option ", option))));
    EXPECT_EQ(ExitStatusFor(split.status()), 1);
  }
}

TEST(SplitHelperOptionsTest, FlagsKeepTheirValuesInOrder) {
  EXPECT_THAT(SplitHelperOptions(
                  Strings{"v=2", "vmodule=backing=1", "stderrthreshold=0"}),
              IsOkAndHolds(Field(
                  &HelperOptions::flags,
                  ElementsAre(Pair("v", "2"), Pair("vmodule", "backing=1"),
                              Pair("stderrthreshold", "0")))));
}

// Step 15.8: dcfs always mounts with allow_other (the kernel enforces the mode
// bits with default_permissions, so the option only lets other users reach the
// mount). Naming it is refused, as a usage error, so stale lines are noticed.
TEST(SplitHelperOptionsTest, AllowOtherIsRefusedAsRedundant) {
  absl::StatusOr<HelperOptions> split =
      SplitHelperOptions(Strings{"allow_other"});
  EXPECT_THAT(split, StatusIs(absl::StatusCode::kInvalidArgument,
                              AllOf(HasSubstr("always allows other users"),
                                    HasSubstr("remove"))));
  EXPECT_EQ(ExitStatusFor(split.status()), 1);
}

// libmount puts the mount's own allow_other (it is in every dcfs mount's
// options now) into the options of a remount: that is not a line that names
// it, and not a native option to warn about.
TEST(SplitHelperOptionsTest, ARemountMayCarryAllowOther) {
  absl::StatusOr<HelperOptions> split =
      SplitHelperOptions(Strings{"remount", "ro", "allow_other"});
  ASSERT_THAT(split, IsOk());
  EXPECT_TRUE(split->remount);
  EXPECT_TRUE(split->read_only);
  EXPECT_THAT(split->native_options, ElementsAre("ro"));
  // The order does not matter.
  EXPECT_THAT(SplitHelperOptions(Strings{"allow_other", "remount"}), IsOk());
  // Anywhere else it is still refused.
  EXPECT_THAT(SplitHelperOptions(Strings{"allow_other", "ro"}),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(SplitHelperOptionsTest, ValuedFlagWithoutValueIsAnError) {
  EXPECT_THAT(SplitHelperOptions(Strings{"stderrthreshold"}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("stderrthreshold")));
}

TEST(SplitHelperOptionsTest, ABooleanTakesOnlyItsFourValues) {
  std::pair<std::string_view, bool> cases[] = {
      {"foreground", true},        {"foreground=1", true},
      {"foreground=true", true},   {"foreground=0", false},
      {"foreground=false", false},
  };
  for (const auto &[option, foreground] : cases) {
    EXPECT_THAT(SplitHelperOptions(Strings{std::string(option)}),
                IsOkAndHolds(Field(&HelperOptions::foreground, foreground)))
        << option;
  }
}

TEST(SplitHelperOptionsTest, CacheDbNeedsAValue) {
  EXPECT_THAT(SplitHelperOptions(Strings{"cache_db"}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cache_db needs a path")));
  EXPECT_THAT(SplitHelperOptions(Strings{"cache_db="}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cache_db= needs a path")));
}

TEST(SplitHelperOptionsTest, ForegroundIsABooleanToo) {
  EXPECT_THAT(SplitHelperOptions(Strings{"foreground=maybe"}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("foreground=maybe takes 0, 1, true or "
                                 "false")));
}

TEST(SplitHelperOptionsTest, AnEmptyOptionIsSkipped) {
  EXPECT_THAT(SplitHelperOptions(Strings{"", "foreground", ""}),
              IsOkAndHolds(Field(&HelperOptions::foreground, true)));
}

// russ, 2026-12-21: "We should get rid of the pass-through and just have a
// dcfs.context=." fuse_opt is an unknown option now, a usage error:
// an fstab line that still has one is noticed, not passed to libfuse.
TEST(SplitHelperOptionsTest, FuseOptIsAnUnknownOption) {
  for (std::string_view option :
       {"fuse_opt=max_read=65536", "fuse_opt=suid", "fuse_opt="}) {
    SCOPED_TRACE(option);
    absl::StatusOr<HelperOptions> split =
        SplitHelperOptions(Strings{std::string(option)});
    EXPECT_THAT(
        split,
        StatusIs(absl::StatusCode::kInvalidArgument,
                 AllOf(HasSubstr(absl::StrCat("Unknown option ", option)),
                       HasSubstr("context,"), Not(HasSubstr("fuse_opt, ")))));
    EXPECT_EQ(ExitStatusFor(split.status()), 1);
  }
}

// context=VALUE is the label of the dcfs mount, the one mount option a
// user may give (russ, 2026-12-21: "Ok to context= as the one approved
// setting, and refusing the other three.").
TEST(SplitHelperOptionsTest, ContextIsTheLabelOfTheMount) {
  EXPECT_THAT(SplitHelperOptions(Strings{"context=system_u:object_r:t:s0"}),
              IsOkAndHolds(Field(&HelperOptions::context,
                                 Optional(Eq("system_u:object_r:t:s0")))));
  EXPECT_THAT(SplitHelperOptions(Strings{"cache_db=/c.db"}),
              IsOkAndHolds(Field(&HelperOptions::context, Eq(std::nullopt))));
  for (std::string_view empty : {"context", "context="}) {
    EXPECT_THAT(SplitHelperOptions(Strings{std::string(empty)}),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr(absl::StrCat(empty, " needs a label"))))
        << empty;
  }
}

// A remount cannot change the label (selinux_sb_remount: "unable to change
// security options during remount"), and libmount merges fstab's options
// into every remount: it is ignored with the warning, as the native options
// are.
TEST(SplitHelperOptionsTest, ARemountIgnoresTheContext) {
  absl::StatusOr<HelperOptions> split =
      SplitHelperOptions(Strings{"remount", "context=system_u:object_r:t"});
  ASSERT_THAT(split, absl_testing::IsOk());
  EXPECT_THAT(UnhonoredNativeOptions(*split),
              ElementsAre("context=system_u:object_r:t"));
  absl::StatusOr<HelperOptions> first =
      SplitHelperOptions(Strings{"context=system_u:object_r:t"});
  ASSERT_THAT(first, absl_testing::IsOk());
  EXPECT_THAT(UnhonoredNativeOptions(*first), IsEmpty());
}

TEST(SplitHelperOptionsTest, MountpointsAccumulate) {
  EXPECT_THAT(SplitHelperOptions(Strings{"mountpoints=.snapraid",
                                         "mountpoints=snapraid-ignore"}),
              IsOkAndHolds(Field(&HelperOptions::mountpoints,
                                 ElementsAre(".snapraid", "snapraid-ignore"))));
}

// A mountpoint is one name of SOURCE's root: no path, nothing that is not
// a name there.
TEST(SplitHelperOptionsTest, AMountpointIsANameOfTheRoot) {
  for (std::string_view bad :
       {"mountpoints", "mountpoints=", "mountpoints=/srv/raw/.snapraid",
        "mountpoints=a/b", "mountpoints=.", "mountpoints=..",
        "mountpoints=a/"}) {
    EXPECT_THAT(SplitHelperOptions(Strings{std::string(bad)}),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("a name in SOURCE's root")))
        << bad;
  }
}

TEST(SplitHelperOptionsTest, CacheDb) {
  EXPECT_THAT(SplitHelperOptions(Strings{"cache_db=/cache/a.db"}),
              IsOkAndHolds(Field(&HelperOptions::cache_db,
                                 Optional(Eq("/cache/a.db")))));
}

// dcfs names no database itself: an fstab line that asks it to is refused as
// a usage error that lists cache_db.
TEST(SplitHelperOptionsTest, CacheDirIsAnUnknownOption) {
  constexpr std::string_view kOption = "cache_dir=/var/cache/dcfs";
  absl::StatusOr<HelperOptions> split =
      SplitHelperOptions(Strings{std::string(kOption)});
  EXPECT_THAT(
      split, StatusIs(absl::StatusCode::kInvalidArgument,
                      AllOf(HasSubstr(absl::StrCat("Unknown option ", kOption)),
                            HasSubstr("cache_db"))));
  EXPECT_EQ(ExitStatusFor(split.status()), 1);
}

// The underlying mount is made by the administrator; dcfs makes no mount of its
// own, and a remount cannot change it: say so rather than drop `ro` and mount
// read-write.
TEST(SplitHelperOptionsTest, BindRefusesNativeOptionsNamingThem) {
  EXPECT_THAT(SplitHelperOptions(Strings{"vers=4.2", "noatime"}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("vers=4.2"), HasSubstr("noatime"),
                             HasSubstr("dcfs does not make"))));
  EXPECT_THAT(SplitHelperOptions(Strings{"ro"}),
              IsOkAndHolds(Field(&HelperOptions::read_only, true)));
}

// libmount hands a helper rw or ro, and what fstab said (nofail, _netdev,
// noauto, defaults, user options, x-systemd.*): dcfs takes those silently, so
// an fstab line for it and the README's example work.
TEST(SplitHelperOptionsTest, BindAcceptsWhatLibmountAdds) {
  EXPECT_THAT(
      SplitHelperOptions(Strings{"rw", "defaults", "nofail", "_netdev",
                                 "noauto", "auto", "user", "users", "owner",
                                 "group", "nouser", "x-systemd.requires=/mnt/a",
                                 "cache_db=/c.db"}),
      IsOkAndHolds(Field(&HelperOptions::cache_db, Optional(Eq("/c.db")))));
}

TEST(SplitHelperOptionsTest, BindStillRefusesOthersByName) {
  EXPECT_THAT(SplitHelperOptions(Strings{"rw", "ro", "nofail", "noatime"}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("noatime"), Not(HasSubstr("nofail")),
                             Not(HasSubstr("rw")), Not(HasSubstr("ro,")))));
}

// libmount merges fstab's options into a remount, so a native option there
// is what the line always had, not a request: ignored (main.cc logs a
// warning naming UnhonoredNativeOptions).
TEST(SplitHelperOptionsTest, RemountAcceptsNativeOptions) {
  absl::StatusOr<HelperOptions> options =
      SplitHelperOptions(Strings{"remount", "vers=4.2", "noatime", "nofail"});
  ASSERT_THAT(options, absl_testing::IsOk());
  EXPECT_THAT(UnhonoredNativeOptions(*options),
              ElementsAre("vers=4.2", "noatime"));
}

// util-linux 2.41 puts `ro` in a remount's option string: the kernel parses it
// as the VFS read-only flag (vfs_parse_sb_flag, fs/fs_context.c, v6.18), not
// as an option of the underlying mount, so it is not reported as one;
// `noatime` still is.
TEST(SplitHelperOptionsTest, RemountDoesNotCountVfsReadOnlyAsNative) {
  absl::StatusOr<HelperOptions> only_ro =
      SplitHelperOptions(Strings{"remount", "ro", "nofail"});
  ASSERT_THAT(only_ro, absl_testing::IsOk());
  EXPECT_THAT(UnhonoredNativeOptions(*only_ro), IsEmpty());
  absl::StatusOr<HelperOptions> with_noatime =
      SplitHelperOptions(Strings{"remount", "ro", "noatime"});
  ASSERT_THAT(with_noatime, absl_testing::IsOk());
  EXPECT_THAT(UnhonoredNativeOptions(*with_noatime), ElementsAre("noatime"));
}

// The last of a remount's ro and rw wins, as the kernel applies them in order
// (vfs_parse_sb_flag sets or clears SB_RDONLY).
TEST(SplitHelperOptionsTest, RemountRoAndRwSetReadOnlyLastWins) {
  std::pair<Strings, bool> cases[] = {
      {{"remount"}, false},
      {{"remount", "ro"}, true},
      {{"remount", "ro", "noatime"}, true},
      {{"remount", "rw"}, false},
      {{"remount", "ro", "rw"}, false},
      {{"remount", "rw", "ro"}, true},
  };
  for (const auto &[options, read_only] : cases) {
    EXPECT_THAT(SplitHelperOptions(options),
                IsOkAndHolds(Field(&HelperOptions::read_only, read_only)))
        << absl::StrJoin(options, ",");
  }
}

// Without an fstab line libmount gives a remount the mount's own options, of
// which dcfs knows some; and dcfs's own from fstab are nothing to warn about.
TEST(SplitHelperOptionsTest, ARemountWarnsOfNoOptionOfDcfs) {
  absl::StatusOr<HelperOptions> split = SplitHelperOptions(
      Strings{"remount", "rw", "user_id=0", "allow_other", "bogus",
              "cache_db=/c.db", "foreground", "mountpoints=a", "v=1"});
  ASSERT_THAT(split, IsOk());
  EXPECT_THAT(UnhonoredNativeOptions(*split),
              ElementsAre("user_id=0", "bogus"));
}

TEST(SplitHelperOptionsTest, RemountIsRecognizedAndNotPassedOn) {
  EXPECT_THAT(SplitHelperOptions(Strings{"remount", "ro", "noatime"}),
              IsOkAndHolds(AllOf(Field(&HelperOptions::remount, true),
                                 Field(&HelperOptions::native_options,
                                       ElementsAre("ro", "noatime")))));
}

// --- exit statuses and the startup report ----------------------------------

// The daemon's end after its session loop: a session that ended exits 0; a
// loop stopped by a failed device read or a refused
// INIT is a failure (MountHelperMain exits with ExitStatusFor of it).
TEST(DaemonOutcomeTest, AnEndedSessionExitsZero) {
  EXPECT_THAT(DaemonOutcome(absl::OkStatus(), ""), IsOkAndHolds(0));
}

TEST(DaemonOutcomeTest, AFailedDeviceReadIsAFailure) {
  absl::Status failed =
      ProducedErrnoToStatus(EIO, "fuse_session_receive_buf failed");
  absl::StatusOr<int> outcome = DaemonOutcome(failed, "");
  EXPECT_THAT(outcome, StatusIs(failed.code(), HasSubstr("failed")));
  EXPECT_EQ(ExitStatusFor(outcome.status()), 32);
}

TEST(DaemonOutcomeTest, ARefusedInitSaysWhy) {
  absl::Status refused = ProducedErrnoToStatus(EPROTO, "refused");
  EXPECT_THAT(DaemonOutcome(refused, "default_permissions is required"),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("dcfs refused the kernel's FUSE_INIT: "
                                 "default_permissions is required")));
  // With no ERROR to say why, the loop's own status.
  EXPECT_THAT(DaemonOutcome(refused, ""),
              StatusIs(refused.code(), HasSubstr("refused")));
}

// mount(8) takes a helper's status verbatim and 1 means "incorrect
// invocation or permissions": 1 for usage and non-root, 32 for a failed start.
TEST(ExitStatusTest, UsageAndPermissionRefusalsExitOne) {
  EXPECT_EQ(ExitStatusFor(MarkUsageError(absl::InvalidArgumentError("x"))), 1);
  EXPECT_EQ(ExitStatusFor(MarkUsageError(absl::PermissionDeniedError("x"))), 1);
  EXPECT_EQ(ExitStatusFor(ParseHelperArgs(Strings{"only-source"}).status()), 1);
  EXPECT_EQ(ExitStatusFor(SplitHelperOptions(Strings{"bogus"}).status()), 1);
  EXPECT_EQ(ExitStatusFor(ApplyFlagOption("minloglevel", "soon")), 1);
}

// By origin, not by code: a failed start whose cause is an errno that maps to
// InvalidArgument, PermissionDenied or Unimplemented (EINVAL from mount(2),
// EACCES, ENOSYS) is still a failed start.
TEST(ExitStatusTest, AFailedStartExits32WhateverItsCode) {
  EXPECT_EQ(ExitStatusFor(absl::FailedPreconditionError("x")), 32);
  EXPECT_EQ(ExitStatusFor(absl::InternalError("x")), 32);
  EXPECT_EQ(ExitStatusFor(absl::NotFoundError("x")), 32);
  EXPECT_EQ(ExitStatusFor(absl::InvalidArgumentError("EINVAL from mount")), 32);
  EXPECT_EQ(ExitStatusFor(absl::PermissionDeniedError("EACCES")), 32);
  EXPECT_EQ(ExitStatusFor(absl::UnimplementedError("ENOSYS")), 32);
}

TEST(ExitStatusTest, NativeMountFailureKeepsItsOwnStatus) {
  // Not kMountExitFailure: what mount(8) says is passed on.
  constexpr int kMountsOwn = 33;
  absl::Status failed = NativeMountError(kMountsOwn, "mount: wrong fs type");
  EXPECT_THAT(failed, StatusIs(absl::StatusCode::kFailedPrecondition,
                               HasSubstr("wrong fs type")));
  EXPECT_EQ(ExitStatusFor(failed), kMountsOwn);
  EXPECT_EQ(ExitStatusFor(NativeMountError(1, "x")), 1);
  // 256 is no exit status: the parent would read it as 0, a success.
  EXPECT_EQ(ExitStatusFor(NativeMountError(256, "x")), 32);
}

TEST(StartupReportTest, ReadyRoundTrips) {
  StartupReport report = DecodeStartupReport(EncodeStartupReport(
      StartupReport{.ready = true, .exit_status = 0, .message = ""}));
  EXPECT_TRUE(report.ready);
  EXPECT_EQ(report.exit_status, 0);
}

TEST(StartupReportTest, FailureCarriesStatusAndMessage) {
  StartupReport report = DecodeStartupReport(EncodeStartupReport(
      StartupReport{.ready = false,
                    .exit_status = kMountExitFailure,
                    .message = "Cache database /c.db is in use\nsecond line"}));
  EXPECT_FALSE(report.ready);
  EXPECT_EQ(report.exit_status, 32);
  EXPECT_EQ(report.message, "Cache database /c.db is in use\nsecond line");
}

// A daemon that died before reporting closes its end with nothing written.
TEST(StartupReportTest, NothingReceivedIsAFailure) {
  StartupReport report = DecodeStartupReport("");
  EXPECT_FALSE(report.ready);
  EXPECT_EQ(report.exit_status, 32);
  EXPECT_THAT(report.message, HasSubstr("before it was ready"));
}

TEST(StartupReportTest, GarbageIsAFailureNotAReady) {
  StartupReport report = DecodeStartupReport("Z");
  EXPECT_FALSE(report.ready);
  EXPECT_EQ(report.exit_status, 32);
}

// Warnings the daemon sent while starting come before its report, each whole
// (a newline or a NUL in one is kept), in the order sent; a report that ends
// after them is a daemon that died before reporting.
TEST(StartupReportTest, WarningsComeBeforeTheReport) {
  std::string odd = "a\nb";
  odd.push_back('\0');
  odd += 'c';
  std::string bytes =
      absl::StrCat(EncodeStartupWarning("the daemon's log is lost"),
                   EncodeStartupWarning(odd),
                   EncodeStartupReport({.ready = true, .message = ""}));
  StartupReport report = DecodeStartupReport(bytes);
  EXPECT_TRUE(report.ready);
  EXPECT_THAT(report.warnings, ElementsAre("the daemon's log is lost", odd));
  StartupReport died =
      DecodeStartupReport(EncodeStartupWarning("the daemon's log is lost"));
  EXPECT_FALSE(died.ready);
  EXPECT_TRUE(died.unreported);
  EXPECT_THAT(died.message, HasSubstr("before it was ready"));
  EXPECT_THAT(died.warnings, ElementsAre("the daemon's log is lost"));
  // A warning cut short is unintelligible, not a warning; so is one with no
  // length, or a length that is no number.
  for (std::string_view garbled : {"W9:short", "Wshort", "Wx:short", "Wx:R"}) {
    StartupReport cut = DecodeStartupReport(garbled);
    EXPECT_FALSE(cut.ready) << garbled;
    EXPECT_THAT(cut.message, HasSubstr("unintelligible")) << garbled;
  }
}

// --- remount ---------------------------------------------------------------

constexpr char kMountinfo[] =
    "26 1 8:1 / / rw,relatime shared:1 - ext4 /dev/vda rw\n"
    "40 26 0:35 / /data rw,nosuid,nodev,relatime shared:9 - fuse.dcfs "
    "/dev/vdb rw,user_id=0\n"
    "41 26 0:36 / /plain rw,nosuid,nodev - fuse.sshfs h:/x rw\n"
    "42 26 0:37 / /with\\040space rw - fuse.dcfs UUID=aaaa rw\n";

bool IsDcfsMount(std::string_view mountpoint) {
  return RemountFlags(kMountinfo, mountpoint, false).has_value();
}

TEST(RemountFlagsTest, OnlyAFuseDcfsMountAtThatMountpointHasFlags) {
  EXPECT_TRUE(IsDcfsMount("/data"));
  EXPECT_FALSE(IsDcfsMount("/plain"));
  EXPECT_FALSE(IsDcfsMount("/"));
  EXPECT_FALSE(IsDcfsMount("/nothing"));
  EXPECT_FALSE(IsDcfsMount("/dat"));
}

TEST(RemountFlagsTest, DecodesEscapedMountpoints) {
  EXPECT_TRUE(IsDcfsMount("/with space"));
}

TEST(RemountFlagsTest, KeepsThePerMountFlagsAndTogglesReadOnly) {
  constexpr char kInfo[] =
      "40 26 0:35 / /data rw,nosuid,nodev,noatime shared:9 - fuse.dcfs "
      "/dev/vdb rw\n";
  std::optional<unsigned long> rw = RemountFlags(kInfo, "/data", false);
  ASSERT_TRUE(rw.has_value());
  EXPECT_EQ(*rw, MS_REMOUNT | MS_NOSUID | MS_NODEV | MS_NOATIME);
  std::optional<unsigned long> ro = RemountFlags(kInfo, "/data", true);
  ASSERT_TRUE(ro.has_value());
  EXPECT_EQ(*ro, MS_REMOUNT | MS_NOSUID | MS_NODEV | MS_NOATIME | MS_RDONLY);
}

TEST(RemountFlagsTest, NotADcfsMountHasNoFlags) {
  EXPECT_EQ(RemountFlags(kMountinfo, "/plain", true), std::nullopt);
  EXPECT_EQ(RemountFlags(kMountinfo, "/nothing", true), std::nullopt);
}

// The superblock's state, not the mount's: a remount to read-only syncs
// only a read-write superblock (RemountDcfs).
TEST(SuperblockReadOnlyTest, ReadsTheSuperOptions) {
  constexpr char kInfo[] =
      "40 26 0:35 / /rw rw shared:9 - fuse.dcfs /dev/vdb rw,user_id=0\n"
      "41 26 0:36 / /ro rw - fuse.dcfs /dev/vdc ro,user_id=0\n"
      "42 26 0:37 / /bind ro - fuse.dcfs /dev/vdd rw\n"
      "43 26 0:38 / /short rw - fuse.dcfs\n"
      "44 26 0:39 / /nameless rw - tmpfs  ro\n";
  EXPECT_FALSE(SuperblockReadOnly(kInfo, "/rw"));
  EXPECT_TRUE(SuperblockReadOnly(kInfo, "/ro"));
  EXPECT_TRUE(SuperblockReadOnly(kInfo, "/nameless"));  // Mounted from "".
  EXPECT_FALSE(SuperblockReadOnly(kInfo, "/bind"));
  // No super options (no kernel's line), or no mount: read-write.
  EXPECT_FALSE(SuperblockReadOnly(kInfo, "/short"));
  EXPECT_FALSE(SuperblockReadOnly(kInfo, "/nothing"));
}

// What a failed read-only remount leaves: the mount read-only by its own
// flag stays so (RemountDcfs).
TEST(MountReadOnlyTest, ReadsThePerMountOptions) {
  constexpr char kInfo[] =
      "40 26 0:35 / /ro ro,nosuid,nodev,noatime - fuse.dcfs /dev/vdb rw\n"
      "41 26 0:36 / /rw rw,nosuid - fuse.dcfs /dev/vdc ro\n";
  EXPECT_TRUE(MountReadOnly(kInfo, "/ro"));
  EXPECT_FALSE(MountReadOnly(kInfo, "/rw"));
  EXPECT_FALSE(MountReadOnly(kInfo, "/nothing"));
}

// A remount keeps every per-mount flag it can name: nosymfollow and the
// atime mode included, which a remount that names any atime flag would
// otherwise reset to relatime (path_mount).
TEST(RemountFlagsTest, KeepsNosymfollowAndTheAtimeMode) {
  constexpr char kInfo[] =
      "40 26 0:35 / /strict rw,nodiratime,nosymfollow - fuse.dcfs a rw\n"
      "41 26 0:36 / /rel rw,relatime - fuse.dcfs b rw\n";
  EXPECT_THAT(RemountFlags(kInfo, "/strict", true),
              Optional(uint64_t{MS_REMOUNT | MS_NODIRATIME | MS_STRICTATIME |
                                MS_NOSYMFOLLOW | MS_RDONLY}));
  EXPECT_THAT(RemountFlags(kInfo, "/rel", false),
              Optional(uint64_t{MS_REMOUNT | MS_RELATIME}));
}

TEST(MountHelperNameTest, BothNamesMountHasIt) {
  EXPECT_TRUE(IsMountHelperName("mount.dcfs"));
  EXPECT_TRUE(IsMountHelperName("mount.fuse.dcfs"));
  EXPECT_FALSE(IsMountHelperName("dcfs"));
  EXPECT_FALSE(IsMountHelperName("fsck.dcfs"));
  EXPECT_FALSE(IsMountHelperName(""));
}

// The flag options are Abseil flags of the binary, found by name. The
// stand-in is Abseil's own `minloglevel` flag: a test file defines no flag
// (the real ones are main.cc's), and FlagSaver puts the value back.
TEST(ApplyFlagOptionTest, SetsAKnownFlagAndRefusesABadValue) {
  absl::FlagSaver saver;
  const absl::CommandLineFlag *flag = absl::FindCommandLineFlag("minloglevel");
  ASSERT_NE(flag, nullptr);
  EXPECT_THAT(ApplyFlagOption("minloglevel", "2"), absl_testing::IsOk());
  EXPECT_EQ(flag->CurrentValue(), "2");
  EXPECT_THAT(ApplyFlagOption("minloglevel", "soon"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("minloglevel=soon")));
  EXPECT_EQ(flag->CurrentValue(), "2");
}

TEST(ApplyFlagOptionTest, AnUnknownFlagIsAnInternalError) {
  EXPECT_THAT(ApplyFlagOption("no_such_flag", "1"),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("no_such_flag")));
}

TEST(ParseHelperArgsTest, SubtypeFlagTakesAnArgumentAndIsIgnored) {
  EXPECT_THAT(ParseHelperArgs(Strings{"s", "m", "-t", "dcfs"}),
              IsOkAndHolds(Field(&HelperArgs::source, "s")));
}

// Step 15.6b: umount.fuse.dcfs and umount.fuse, the helpers umount(8) runs.
TEST(UmountHelperNameTest, BothNamesLibmountMayLookFor) {
  EXPECT_TRUE(IsUmountHelperName("umount.fuse.dcfs"));
  EXPECT_TRUE(IsUmountHelperName("umount.fuse"));
  EXPECT_FALSE(IsUmountHelperName("umount.dcfs"));
  EXPECT_FALSE(IsUmountHelperName("mount.dcfs"));
  EXPECT_FALSE(IsUmountHelperName("umount"));
  EXPECT_FALSE(IsUmountHelperName(""));
}

TEST(ParseUmountArgsTest, TheTargetAndWhatTheInnerUmountGets) {
  EXPECT_THAT(ParseUmountArgs(Strings{"/data"}),
              IsOkAndHolds(AllOf(Field(&UmountArgs::target, "/data"),
                                 Field(&UmountArgs::lazy, false),
                                 Field(&UmountArgs::other_namespace, false),
                                 Field(&UmountArgs::forwarded, IsEmpty()))));
  // Everything but the target goes on, in order, arguments with their option.
  EXPECT_THAT(
      ParseUmountArgs(
          Strings{"-n", "/data", "-f", "-t", "fuse.dcfs", "-c", "-Ofoo", "-q"}),
      IsOkAndHolds(AllOf(Field(&UmountArgs::target, "/data"),
                         Field(&UmountArgs::forwarded,
                               ElementsAre("-n", "-f", "-t", "fuse.dcfs", "-c",
                                           "-Ofoo", "-q")))));
}

TEST(ParseUmountArgsTest, LazyAndNamespaceChangeWhatTheHelperDoes) {
  EXPECT_THAT(
      ParseUmountArgs(Strings{"-lf", "/data"}),
      IsOkAndHolds(AllOf(Field(&UmountArgs::lazy, true),
                         Field(&UmountArgs::forwarded, ElementsAre("-lf")))));
  EXPECT_THAT(ParseUmountArgs(Strings{"--lazy", "/data"}),
              IsOkAndHolds(Field(&UmountArgs::lazy, true)));
  EXPECT_THAT(ParseUmountArgs(Strings{"-N", "/proc/1/ns/mnt", "/data"}),
              IsOkAndHolds(AllOf(Field(&UmountArgs::other_namespace, true),
                                 Field(&UmountArgs::target, "/data"),
                                 Field(&UmountArgs::forwarded,
                                       ElementsAre("-N", "/proc/1/ns/mnt")))));
  EXPECT_THAT(ParseUmountArgs(Strings{"--namespace", "123", "/data"}),
              IsOkAndHolds(AllOf(Field(&UmountArgs::other_namespace, true),
                                 Field(&UmountArgs::forwarded,
                                       ElementsAre("--namespace", "123")))));
  EXPECT_THAT(ParseUmountArgs(Strings{"--namespace=123", "/data"}),
              IsOkAndHolds(Field(&UmountArgs::other_namespace, true)));
  // Long options with an argument in the next word keep it with them.
  EXPECT_THAT(ParseUmountArgs(Strings{"--types", "fuse.dcfs", "/data"}),
              IsOkAndHolds(AllOf(Field(&UmountArgs::target, "/data"),
                                 Field(&UmountArgs::forwarded,
                                       ElementsAre("--types", "fuse.dcfs")))));
  EXPECT_THAT(ParseUmountArgs(Strings{"--force", "/data"}),
              IsOkAndHolds(AllOf(
                  Field(&UmountArgs::verbose, false),
                  Field(&UmountArgs::other_namespace, false),
                  Field(&UmountArgs::forwarded, ElementsAre("--force")))));
  // An argument in the option's own word leaves the next word alone.
  EXPECT_THAT(ParseUmountArgs(Strings{"-tfuse.dcfs", "/data"}),
              IsOkAndHolds(AllOf(
                  Field(&UmountArgs::target, "/data"),
                  Field(&UmountArgs::forwarded, ElementsAre("-tfuse.dcfs")))));
}

// -v, which util-linux passes to a umount.<type> helper under `umount -v`
// (libmount's exec_helper), makes the helper say what it does; it also goes
// on to the inner umount.
TEST(ParseUmountArgsTest, TheLongOptionsThatTakeAWordTakeIt) {
  EXPECT_THAT(ParseUmountArgs(Strings{"--types", "fuse.dcfs", "/data"}),
              IsOkAndHolds(AllOf(Field(&UmountArgs::target, "/data"),
                                 Field(&UmountArgs::forwarded,
                                       ElementsAre("--types", "fuse.dcfs")))));
  EXPECT_THAT(ParseUmountArgs(Strings{"--test-opts", "ro", "/data"}),
              IsOkAndHolds(AllOf(Field(&UmountArgs::target, "/data"),
                                 Field(&UmountArgs::forwarded,
                                       ElementsAre("--test-opts", "ro")))));
  // With no word left there is nothing to take.
  EXPECT_THAT(ParseUmountArgs(Strings{"/data", "--namespace"}),
              IsOkAndHolds(AllOf(
                  Field(&UmountArgs::other_namespace, true),
                  Field(&UmountArgs::forwarded, ElementsAre("--namespace")))));
}

TEST(ParseUmountArgsTest, VerboseIsTheHelpersAndTheInnerUmounts) {
  EXPECT_THAT(ParseUmountArgs(Strings{"/data"}),
              IsOkAndHolds(Field(&UmountArgs::verbose, false)));
  EXPECT_THAT(
      ParseUmountArgs(Strings{"/data", "-v"}),
      IsOkAndHolds(AllOf(Field(&UmountArgs::verbose, true),
                         Field(&UmountArgs::forwarded, ElementsAre("-v")))));
  EXPECT_THAT(ParseUmountArgs(Strings{"-nv", "/data"}),
              IsOkAndHolds(Field(&UmountArgs::verbose, true)));
  EXPECT_THAT(ParseUmountArgs(Strings{"--verbose", "/data"}),
              IsOkAndHolds(AllOf(
                  Field(&UmountArgs::verbose, true),
                  Field(&UmountArgs::forwarded, ElementsAre("--verbose")))));
  // The argument of -t is not a bundle of options.
  EXPECT_THAT(ParseUmountArgs(Strings{"-t", "fuse.vdcfs", "/data"}),
              IsOkAndHolds(Field(&UmountArgs::verbose, false)));
}

TEST(ParseUmountArgsTest, VersionNeedsNoTarget) {
  EXPECT_THAT(ParseUmountArgs(Strings{"-V"}),
              IsOkAndHolds(Field(&UmountArgs::version, true)));
}

TEST(ParseUmountArgsTest, MistakesAreUsageErrors) {
  for (const Strings &bad :
       {Strings{}, Strings{"-f"}, Strings{"/data", "/other"}, Strings{"-t"},
        Strings{"/data", "-N"}}) {
    absl::StatusOr<UmountArgs> parsed = ParseUmountArgs(bad);
    ASSERT_FALSE(parsed.ok()) << bad.size();
    EXPECT_EQ(ExitStatusFor(parsed.status()), 1);
  }
}

TEST(TopmostMountEntryTest, DeviceAndTypeOfTheTopmostMount) {
  EXPECT_THAT(TopmostMountEntry(kMountinfo, "/plain"),
              Optional(AllOf(Field(&MountEntry::device, "0:36"),
                             Field(&MountEntry::fstype, "fuse.sshfs"))));
  EXPECT_THAT(TopmostMountEntry(kMountinfo, "/"),
              Optional(Field(&MountEntry::fstype, "ext4")));
  EXPECT_EQ(TopmostMountEntry(kMountinfo, "/nothing"), std::nullopt);
}

TEST(MountDeviceOfFuseDcfsTest, TheDeviceOfTheTopmostDcfsMountAtThePath) {
  EXPECT_EQ(MountDeviceOfFuseDcfs(kMountinfo, "/data"), "0:35");
  EXPECT_EQ(MountDeviceOfFuseDcfs(kMountinfo, "/with space"), "0:37");
  EXPECT_EQ(MountDeviceOfFuseDcfs(kMountinfo, "/plain"), std::nullopt);
  EXPECT_EQ(MountDeviceOfFuseDcfs(kMountinfo, "/"), std::nullopt);
  EXPECT_EQ(MountDeviceOfFuseDcfs(kMountinfo, "/nothing"), std::nullopt);
  constexpr char kStacked[] =
      "40 26 0:35 / /data rw - fuse.dcfs /dev/vdb rw\n"
      "50 26 0:41 / /data rw - fuse.dcfs /dev/vdc rw\n";
  EXPECT_EQ(MountDeviceOfFuseDcfs(kStacked, "/data"), "0:41");
}

TEST(DaemonLockPathTest, OneFilePerFuseDevice) {
  EXPECT_EQ(DaemonLockPath("0:35"), "/run/dcfs/0_35.lock");
  EXPECT_EQ(DaemonLockPath("0:35", "/tmp/x"), "/tmp/x/0_35.lock");
}

}  // namespace
}  // namespace dcfs
