// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The dcfs mount carries the backing mount's nosuid, nodev and noexec, set
// when the backing mount has them and absent when it has not (russ,
// 2026-12-21: "yes we should mirror the backing's no-suid no-dev and
// no-exec"), not libfuse's forced nosuid,nodev. dcfs reads the flags from
// its clone of the backing mount, which has the mount's flags at clone time
// (kernel_facts_clone_test.cc, TheCloneHasTheSourcesMountFlagsAtCloneTime).
// Observed in the mount table (proc_pid_mountinfo(5): the per-mount options
// are the sixth field).
//
// The mount's whole line is pinned too (MountLineOf), and the mount(2) call
// that makes it, as strace shows it (MountCallOf): who makes the call may
// change, what reaches the kernel and what the table shows may not.

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// guest/init made /mnt.
constexpr std::string_view kMnt = "/mnt";

// The fields of a mountinfo line (proc_pid_mountinfo(5)): the mount point is
// the fifth, the per-mount options the sixth.
constexpr size_t kMountPointField = 4;
constexpr size_t kOptionsField = 5;
// After the `-` that ends the optional fields: fstype, source, super options.
constexpr size_t kSuperOptionsAfterDash = 3;

// The nosuid, nodev and noexec among the per-mount options of the topmost
// mount at `mountpoint`.
absl::StatusOr<std::vector<std::string>> StrictFlagsOf(
    std::string_view mountpoint) {
  absl::StatusOr<std::string> table = ReadMountinfo();
  if (!table.ok()) return table.status();
  std::vector<std::string> flags;
  bool found = false;
  for (std::string_view line : absl::StrSplit(*table, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() <= kOptionsField ||
        fields[kMountPointField] != mountpoint) {
      continue;
    }
    found = true;  // The last such line is the topmost mount.
    flags.clear();
    for (std::string_view option : absl::StrSplit(fields[kOptionsField], ',')) {
      if (option == "nosuid" || option == "nodev" || option == "noexec") {
        flags.emplace_back(option);
      }
    }
  }
  if (!found) {
    return absl::NotFoundError(absl::StrCat("no mount at ", mountpoint));
  }
  return flags;
}

// The super options (the last field of mountinfo) of the topmost mount at
// `mountpoint`: what the kernel took of the options dcfs gave libfuse.
absl::StatusOr<std::vector<std::string>> SuperOptionsOf(
    std::string_view mountpoint) {
  absl::StatusOr<std::string> table = ReadMountinfo();
  if (!table.ok()) return table.status();
  std::vector<std::string> options;
  bool found = false;
  for (std::string_view line : absl::StrSplit(*table, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() <= kOptionsField ||
        fields[kMountPointField] != mountpoint) {
      continue;
    }
    found = true;
    options.clear();
    // The separator `-` ends the optional fields; fstype, source and the
    // super options follow it.
    for (size_t i = kOptionsField + 1;
         i + kSuperOptionsAfterDash < fields.size(); ++i) {
      if (fields[i] != "-") continue;
      for (std::string_view option :
           absl::StrSplit(fields[i + kSuperOptionsAfterDash], ',')) {
        options.emplace_back(option);
      }
    }
  }
  if (!found) {
    return absl::NotFoundError(absl::StrCat("no mount at ", mountpoint));
  }
  return options;
}

// The topmost mount's line at a mount point, as the table shows it (octal
// escapes kept): every field but the ids, the device and the root.
struct MountLine {
  std::string options;  // the per-mount options, the sixth field
  // The optional fields, space separated, each without its peer group's
  // number (`shared:12` is `shared`): the number is the kernel's counter.
  std::string optional = {};
  std::string fstype = {};
  std::string source = {};
  std::string super_options = {};

  friend bool operator==(const MountLine &, const MountLine &) = default;
  friend std::ostream &operator<<(std::ostream &os, const MountLine &line) {
    return os << "options=" << line.options << " optional=[" << line.optional
              << "] fstype=" << line.fstype << " source=" << line.source
              << " super=" << line.super_options;
  }
};

absl::StatusOr<MountLine> MountLineOf(std::string_view mountpoint) {
  absl::StatusOr<std::string> table = ReadMountinfo();
  if (!table.ok()) return table.status();
  std::optional<MountLine> found;
  for (std::string_view line : absl::StrSplit(*table, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() <= kOptionsField ||
        fields[kMountPointField] != mountpoint) {
      continue;
    }
    MountLine parsed{.options = std::string(fields[kOptionsField])};
    std::vector<std::string_view> tags;
    size_t i = kOptionsField + 1;
    for (; i < fields.size() && fields[i] != "-"; ++i) {
      tags.push_back(fields[i].substr(0, fields[i].find(':')));
    }
    if (i + kSuperOptionsAfterDash >= fields.size()) {
      return absl::InternalError(absl::StrCat("a short line: ", line));
    }
    parsed.optional = absl::StrJoin(tags, " ");
    parsed.fstype = std::string(fields[i + 1]);
    parsed.source = std::string(fields[i + 2]);
    parsed.super_options = std::string(fields[i + kSuperOptionsAfterDash]);
    found = std::move(parsed);  // The last such line is the topmost mount.
  }
  if (!found.has_value()) {
    return absl::NotFoundError(absl::StrCat("no mount at ", mountpoint));
  }
  return *std::move(found);
}

// The super options of every dcfs mount here: the daemon is root, and dcfs
// always asks for default_permissions and allow_other.
constexpr std::string_view kSuperRw =
    "rw,user_id=0,group_id=0,default_permissions,allow_other";

// The optional fields of a mount at /mnt: none, the guest's tree is private
// (observed).
constexpr std::string_view kOptional;

// SOURCE bound onto itself with `flags` (a MS_NOSUID, ... mask): a backing
// mount of its own, which dcfs's clone shows.
void BindBackingWith(const std::string &src, uint64_t flags) {
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(BackingMount(src.c_str(), src, nullptr, MS_BIND, nullptr),
              IsOk());
  ASSERT_THAT(BackingMount(nullptr, src, nullptr, MS_REMOUNT | MS_BIND | flags,
                           nullptr),
              IsOk());
}

// A backing mount with `flags`, then a dcfs mount over it that mount(8)'s
// `generic_flags` ask more of: the dcfs mount has `expected` (in the order
// the table shows them: nosuid, nodev, noexec), and the rest of its line is
// every dcfs mount's.
void ExpectMirrored(std::string_view name, uint64_t flags,
                    const std::vector<std::string> &generic_flags,
                    const std::vector<std::string> &expected) {
  std::string src = absl::StrCat(TestTmp(), "/", name);
  BindBackingWith(src, flags);
  {
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<DaemonMount> mount,
        StartDcfsMount({.source = src,
                        .mountpoint = std::string(kMnt),
                        .cache_db = absl::StrCat(TestTmp(), "/", name, ".db"),
                        .generic_flags = generic_flags}));
    std::vector<std::string> options = {"rw"};
    options.insert(options.end(), expected.begin(), expected.end());
    options.emplace_back("relatime");
    EXPECT_THAT(MountLineOf(kMnt), absl_testing::IsOkAndHolds(MountLine{
                                       .options = absl::StrJoin(options, ","),
                                       .optional = std::string(kOptional),
                                       .fstype = "fuse.dcfs",
                                       .source = src,
                                       .super_options = std::string(kSuperRw)}))
        << name;
    EXPECT_THAT(mount->Unmount(), IsOk());
  }
  EXPECT_THAT(BackingUmount2(src, 0), IsOk());
}

// dcfs asks for default_permissions (the kernel checks the permissions from
// the attributes dcfs reports) and allow_other (every user may reach the
// mount): the kernel shows both among the super options, after the ids of
// the daemon's user and group, root's.
TEST(MountFlagsMirrorTest, TheMountKeepsDefaultPermissionsAndAllowOther) {
  std::string src = absl::StrCat(TestTmp(), "/mine");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = src,
                      .mountpoint = std::string(kMnt),
                      .cache_db = absl::StrCat(TestTmp(), "/mine.db")}));
  EXPECT_THAT(SuperOptionsOf(kMnt),
              absl_testing::IsOkAndHolds(
                  testing::ElementsAreArray(absl::StrSplit(kSuperRw, ','))));
  EXPECT_THAT(mount->Unmount(), IsOk());
}

// `ro`: the mount and its superblock are read-only.
TEST(MountFlagsMirrorTest, ReadOnlyShowsOnTheMountAndItsSuperblock) {
  std::string src = absl::StrCat(TestTmp(), "/ro");
  BindBackingWith(src, 0);
  {
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<DaemonMount> mount,
        StartDcfsMount({.source = src,
                        .mountpoint = std::string(kMnt),
                        .cache_db = absl::StrCat(TestTmp(), "/ro.db"),
                        .flags = {"ro"}}));
    EXPECT_THAT(MountLineOf(kMnt),
                absl_testing::IsOkAndHolds(MountLine{
                    .options = "ro,relatime",
                    .optional = std::string(kOptional),
                    .fstype = "fuse.dcfs",
                    .source = src,
                    .super_options = absl::StrCat("ro", kSuperRw.substr(2))}));
    EXPECT_THAT(mount->Unmount(), IsOk());
  }
  EXPECT_THAT(BackingUmount2(src, 0), IsOk());
}

// The source is SOURCE as written, a comma and a backslash included; the
// table escapes the backslash and the space (proc_pid_mountinfo(5)).
TEST(MountFlagsMirrorTest, TheSourceIsSourceAsWritten) {
  std::string src = absl::StrCat(TestTmp(), "/a,b\\c d");
  BindBackingWith(src, 0);
  {
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<DaemonMount> mount,
        StartDcfsMount({.source = src,
                        .mountpoint = std::string(kMnt),
                        .cache_db = absl::StrCat(TestTmp(), "/odd.db")}));
    EXPECT_THAT(MountLineOf(kMnt),
                absl_testing::IsOkAndHolds(MountLine{
                    .options = "rw,relatime",
                    .optional = std::string(kOptional),
                    .fstype = "fuse.dcfs",
                    .source = absl::StrCat(TestTmp(), "/a,b\\134c\\040d"),
                    .super_options = std::string(kSuperRw)}));
    EXPECT_THAT(mount->Unmount(), IsOk());
  }
  EXPECT_THAT(BackingUmount2(src, 0), IsOk());
}

// The daemon's FUSE mount(2) in `trace`, strace's log of a daemon traced for
// mount alone: the call without strace's pid, with the device's descriptor
// number in the data as `fd=#` (which number it gets is not the kernel's to
// see).
absl::StatusOr<std::string> MountCallOf(std::string_view trace) {
  for (std::string_view line : absl::StrSplit(trace, '\n')) {
    size_t call = line.find("mount(");
    if (call == std::string_view::npos ||
        !absl::StrContains(line, "\"fuse.dcfs\"")) {
      continue;
    }
    std::string found(line.substr(call));
    size_t fd = found.find("fd=");
    size_t end = fd == std::string::npos ? fd : found.find(',', fd);
    if (end == std::string::npos) {
      return absl::InternalError(absl::StrCat("no fd= in ", found));
    }
    found.replace(fd, end - fd, "fd=#");
    return found;
  }
  return absl::NotFoundError(absl::StrCat("no FUSE mount in:\n", trace));
}

// The daemon started under strace, tracing mount(2) with whole strings, on a
// backing mount with `backing_flags`; returns the trace once the daemon has
// ended (unmounted, or failed to start: `mounts` says which is expected).
absl::StatusOr<std::string> TraceMount(std::string_view name,
                                       uint64_t backing_flags,
                                       std::vector<std::string> flags,
                                       std::vector<std::string> generic_flags,
                                       bool mounts) {
  std::string src = absl::StrCat(TestTmp(), "/", name);
  BindBackingWith(src, backing_flags);
  std::string bin = absl::StrCat(TestTmp(), "/", name, "_bin");
  RETURN_IF_ERROR(Mkdir(bin));
  std::string helper = absl::StrCat(bin, "/mount.dcfs");
  RETURN_IF_ERROR(syscalls::symlink(kDcfsBinary, helper));
  std::string log = absl::StrCat(TestTmp(), "/", name, ".strace");
  absl::StatusOr<std::unique_ptr<DaemonMount>> mount = StartDcfsMount(
      {.source = src,
       .mountpoint = std::string(kMnt),
       .cache_db = absl::StrCat(TestTmp(), "/", name, ".db"),
       .flags = std::move(flags),
       .generic_flags = std::move(generic_flags),
       .run_under = {"/usr/bin/strace", "-f", "-qq", "-s", "4096", "-e",
                     "trace=mount", "-o", log, "--", helper}});
  if (mounts) {
    if (!mount.ok()) return mount.status();
    RETURN_IF_ERROR((*mount)->Unmount());
  } else if (mount.ok()) {
    return absl::InternalError("the mount was expected to fail");
  }
  RETURN_IF_ERROR(BackingUmount2(src, 0));
  return ReadFileToString(log);
}

// What reaches the kernel: the source, the type, the flags (the mirrored
// ones, and read-only for `ro`) and the data, in this order: dcfs's own
// options, then the device, the root's type and the daemon's ids.
TEST(MountFlagsMirrorTest, TheMountCallIsExactlyThis) {
  struct Case {
    std::string_view name;
    uint64_t backing_flags;
    std::vector<std::string> flags = {};
    std::vector<std::string> generic_flags = {};
    std::string_view flag_word;
  };
  for (const Case &c : {
           Case{.name = "call_plain", .backing_flags = 0, .flag_word = "0"},
           Case{.name = "call_ro",
                .backing_flags = 0,
                .flags = {"ro"},
                .flag_word = "MS_RDONLY"},
           Case{.name = "call_strict",
                .backing_flags = MS_NOSUID | MS_NODEV | MS_NOEXEC,
                .flag_word = "MS_NOSUID|MS_NODEV|MS_NOEXEC"},
           Case{.name = "call_ask",
                .backing_flags = MS_NODEV,
                .generic_flags = {"nosuid"},
                .flag_word = "MS_NOSUID|MS_NODEV"},
       }) {
    ASSERT_OK_AND_ASSIGN(std::string trace, TraceMount(c.name, c.backing_flags,
                                                       c.flags, c.generic_flags,
                                                       /*mounts=*/true));
    EXPECT_THAT(MountCallOf(trace),
                absl_testing::IsOkAndHolds(absl::StrCat(
                    "mount(\"", TestTmp(), "/", c.name,
                    "\", \"/mnt\", \"fuse.dcfs\", ", c.flag_word,
                    ", \"default_permissions,allow_other,fd=#,rootmode=40000,"
                    "user_id=0,group_id=0\") = 0")))
        << c.name;
  }
}

// dcfs always opens /dev/fuse: libfuse's FUSE_KERN_DEVICE is not honoured
// (russ, 2026-12-22: "We should not have this knob. Just open /dev/fuse
// unconditionally."). A start of the daemon `name` with FUSE_KERN_DEVICE set
// to `device` (unset when nullopt) and the dcfs flags `flags`.
absl::StatusOr<std::unique_ptr<DaemonMount>> StartWithDevice(
    std::string_view name, std::optional<std::string_view> device,
    std::vector<std::string> flags = {}) {
  std::string src = absl::StrCat(TestTmp(), "/", name);
  RETURN_IF_ERROR(Mkdir(src));
  std::string bin = absl::StrCat(TestTmp(), "/", name, "_bin");
  RETURN_IF_ERROR(Mkdir(bin));
  std::string helper = absl::StrCat(bin, "/mount.dcfs");
  RETURN_IF_ERROR(syscalls::symlink(kDcfsBinary, helper));
  // strace(1) -E sets the variable for the daemon alone.
  std::vector<std::string> run_under = {"/usr/bin/strace", "-qq", "-e",
                                        "trace=none"};
  if (device.has_value()) {
    run_under.emplace_back("-E");
    run_under.push_back(absl::StrCat("FUSE_KERN_DEVICE=", *device));
  }
  run_under.emplace_back("--");
  run_under.push_back(helper);
  return StartDcfsMount({.source = src,
                         .mountpoint = std::string(kMnt),
                         .cache_db = absl::StrCat(TestTmp(), "/", name, ".db"),
                         .flags = std::move(flags),
                         .run_under = std::move(run_under)});
}

// The variable names a device that is not there: the start succeeds, the
// mount is made through /dev/fuse.
TEST(MountFlagsMirrorTest, AMissingDeviceInTheVariableIsIgnored) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartWithDevice("varmissing",
                      absl::StrCat(TestTmp(), "/no-fuse-device")));
  EXPECT_THAT(MountLineOf(kMnt), IsOk());
  EXPECT_THAT(syscalls::stat(kMnt), IsOk());
  EXPECT_THAT(mount->Unmount(), IsOk());
}

// An empty variable is ignored as well.
TEST(MountFlagsMirrorTest, AnEmptyDeviceInTheVariableIsIgnored) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartWithDevice("varempty", ""));
  EXPECT_THAT(MountLineOf(kMnt), IsOk());
  EXPECT_THAT(syscalls::stat(kMnt), IsOk());
  EXPECT_THAT(mount->Unmount(), IsOk());
}

constexpr std::string_view kDevFuse = "/dev/fuse";
constexpr std::string_view kDevFuseAway = "/dev/fuse.away";

// A start with the guest's /dev/fuse moved away for its length (the real
// condition: no FUSE device node), with the dcfs flags `flags`. The node is
// put back before the result is returned.
absl::StatusOr<std::unique_ptr<DaemonMount>> StartWithoutDevNode(
    std::string_view name, std::vector<std::string> flags = {}) {
  RETURN_IF_ERROR(syscalls::rename(kDevFuse, kDevFuseAway));
  absl::Cleanup restore = [] {
    EXPECT_THAT(syscalls::rename(kDevFuseAway, kDevFuse), IsOk());
  };
  return StartWithDevice(name, std::nullopt, std::move(flags));
}

// A missing /dev/fuse fails the start (exit 32, a failed mount) naming the
// device and the errno, and mounts nothing.
TEST(MountFlagsMirrorTest, ANodeMissingFromDevFailsTheStartAndIsNamed) {
  EXPECT_THAT(
      StartWithoutDevNode("nonode"),
      absl_testing::StatusIs(
          testing::_,
          testing::AllOf(
              testing::HasSubstr("opening the FUSE device \"/dev/fuse\""),
              testing::HasSubstr("ENOENT"),
              testing::HasSubstr("exited with status 32 "))));
  EXPECT_THAT(MountLineOf(kMnt),
              absl_testing::StatusIs(absl::StatusCode::kNotFound));
}

// A device that cannot be opened is not the kernel refusing context=:
// the error names the device and says nothing of the context.
TEST(MountFlagsMirrorTest, AMissingNodeIsNotBlamedOnTheContext) {
  EXPECT_THAT(
      StartWithoutDevNode("nonodectx", {"context=system_u:object_r:t:s0"}),
      absl_testing::StatusIs(
          testing::_,
          testing::AllOf(testing::HasSubstr("/dev/fuse"),
                         testing::Not(testing::HasSubstr("context=")))));
  EXPECT_THAT(MountLineOf(kMnt),
              absl_testing::StatusIs(absl::StatusCode::kNotFound));
}

// The kernel's refusal of the mount says what was mounted where, and the
// errno: here EINVAL, the guest's kernel refusing the unknown `context`
// option, which the error then names.
TEST(MountFlagsMirrorTest, ARefusedMountSaysWhereAndWhy) {
  std::string src = absl::StrCat(TestTmp(), "/refused");
  ASSERT_THAT(Mkdir(src), IsOk());
  EXPECT_THAT(
      StartDcfsMount({.source = src,
                      .mountpoint = std::string(kMnt),
                      .cache_db = absl::StrCat(TestTmp(), "/refused.db"),
                      .flags = {"context=system_u:object_r:t:s0"}}),
      absl_testing::StatusIs(
          testing::_,
          testing::AllOf(testing::HasSubstr(absl::StrCat(
                             "mounting ", src, " at /mnt (fuse.dcfs)")),
                         testing::HasSubstr("EINVAL"),
                         testing::HasSubstr("the mount was made with context="),
                         testing::HasSubstr("exited with status 32 "))));
}

// context= reaches the kernel as one option, in double quotes, its
// commas and backslash as written (the kernel's option parser keeps a quoted
// value whole); the guest's kernel, without SELinux, refuses it.
TEST(MountFlagsMirrorTest, TheContextReachesTheKernelAsWritten) {
  ASSERT_OK_AND_ASSIGN(
      std::string trace,
      TraceMount("call_context", 0,
                 {R"(context="system_u:object_r:dcfs\t:s0:c1,c2")"}, {},
                 /*mounts=*/false));
  EXPECT_THAT(MountCallOf(trace),
              absl_testing::IsOkAndHolds(absl::StrCat(
                  "mount(\"", TestTmp(),
                  "/call_context\", \"/mnt\", \"fuse.dcfs\", 0, "
                  "\"default_permissions,allow_other,"
                  "context=\\\"system_u:object_r:dcfs\\\\t:s0:c1,c2\\\","
                  "fd=#,rootmode=40000,user_id=0,group_id=0\") = -1 EINVAL "
                  "(Invalid argument)")));
}

TEST(MountFlagsMirrorTest, ABackingWithNoneGivesNone) {
  ExpectMirrored("plain", 0, {}, {});
}

TEST(MountFlagsMirrorTest, ABackingWithAllThreeGivesAllThree) {
  ExpectMirrored("strict", MS_NOSUID | MS_NODEV | MS_NOEXEC, {},
                 {"nosuid", "nodev", "noexec"});
}

TEST(MountFlagsMirrorTest, AMixedBackingGivesTheSameMix) {
  ExpectMirrored("mixed", MS_NODEV | MS_NOEXEC, {}, {"nodev", "noexec"});
  ExpectMirrored("suidonly", MS_NOSUID, {}, {"nosuid"});
}

// russ, 2026-12-21: "the mount helper may apply mount's generic flags to
// make our mount stricter, yes." A permissive backing, a stricter request:
// the dcfs mount has the request's flags, and the backing's where it is
// stricter than the request.
TEST(MountFlagsMirrorTest, AStricterRequestOnAPermissiveBacking) {
  ExpectMirrored("ask", 0, {"nosuid", "noexec"}, {"nosuid", "noexec"});
  ExpectMirrored("askmore", MS_NODEV, {"nosuid", "noexec"},
                 {"nosuid", "nodev", "noexec"});
}

// A request for suid, dev or exec cannot loosen the backing's: where the
// backing has the flag, the helper refuses it by name and mounts nothing;
// where it has not, the request is the backing's own.
TEST(MountFlagsMirrorTest, ALooserRequestIsRefusedByName) {
  std::string src = absl::StrCat(TestTmp(), "/loose");
  BindBackingWith(src, MS_NOSUID);
  absl::StatusOr<std::unique_ptr<DaemonMount>> mount =
      StartDcfsMount({.source = src,
                      .mountpoint = std::string(kMnt),
                      .cache_db = absl::StrCat(TestTmp(), "/loose.db"),
                      .generic_flags = {"suid"}});
  // A usage error (exit 1), not a failed mount (32), and refused before any
  // state is touched: no cache database was made.
  EXPECT_THAT(mount,
              absl_testing::StatusIs(
                  testing::_,
                  testing::AllOf(testing::HasSubstr("suid is refused"),
                                 testing::HasSubstr("exited with status 1 "))));
  EXPECT_EQ(StatusToErrno(BackingFstatat(DirFd::kCwd,
                                         absl::StrCat(TestTmp(), "/loose.db"))
                              .status()),
            ENOENT);
  EXPECT_THAT(StrictFlagsOf(kMnt),
              absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(BackingUmount2(src, 0), IsOk());
  ExpectMirrored("looseok", 0, {"suid", "dev", "exec"}, {});
}

}  // namespace
}  // namespace dcfs
