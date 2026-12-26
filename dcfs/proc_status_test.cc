// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/proc_status.h"

#include <linux/capability.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/process.h"
#include "bedrock/testonly/thread_at_fsuid.h"
#include "fusewire/proc_dir.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
using ::testing::UnorderedElementsAreArray;

// The lines of a status file that matter, as the kernel prints them, among
// lines that do not.
constexpr char kStatus[] =
    "Name:\tsh\n"
    "Uid:\t1000\t1001\t1002\t1003\n"
    "Gid:\t2000\t2001\t2002\t2003\n"
    "FDSize:\t64\n"
    "Groups:\t10 2000 \n"
    "CapInh:\t0000000000000000\n"
    "CapPrm:\t000001ffffffffff\n"
    "CapEff:\t0000000000000010\n";

TEST(ProcStatusTest, ParsesTheFilesystemUidGroupsAndEffectiveCapabilities) {
  ASSERT_OK_AND_ASSIGN(ProcCredentials parsed, ParseProcStatus(kStatus));
  EXPECT_EQ(parsed.fsuid, 1003u);
  EXPECT_THAT(parsed.groups, ElementsAre(10u, 2000u));
  EXPECT_EQ(parsed.cap_effective.ToKernel(), uint64_t{1} << CAP_FSETID);
}

TEST(ProcStatusTest, AnEmptyGroupsLineIsNoGroups) {
  ASSERT_OK_AND_ASSIGN(ProcCredentials parsed,
                       ParseProcStatus("Uid:\t0\t0\t0\t0\nGroups:\t\n"
                                       "CapEff:\t000001ffffffffff\n"));
  EXPECT_THAT(parsed.groups, IsEmpty());
  EXPECT_EQ(parsed.cap_effective.ToKernel(), uint64_t{0x000001ffffffffff});
}

// Whatever the kernel would never write is refused as an invalid argument,
// each line on its own.
TEST(ProcStatusTest, WhatIsNotAStatusFileIsRefused) {
  std::string uid = "Uid:\t0\t0\t0\t0\n";
  std::string groups = "Groups:\t0\n";
  std::string cap = "CapEff:\t0\n";
  for (const std::string &status : {
           absl::StrCat(groups, cap),                     // no Uid
           absl::StrCat(uid, cap),                        // no Groups
           absl::StrCat(uid, groups),                     // no CapEff
           absl::StrCat("Uid:\t0\t0\t0\n", groups, cap),  // three uids
           absl::StrCat(uid, "Groups:\twheel\n", cap),    // not a gid
           absl::StrCat(uid, groups, "CapEff:\tzz\n"),    // not hex
       }) {
    EXPECT_THAT(ParseProcStatus(status),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << status;
  }
}

// The test runs as the guest's root, in the init user namespace.
TEST(ProcStatusTest, ReadsThisProcess) {
  std::vector<gid_t> groups(64);
  ASSERT_OK_AND_ASSIGN(
      int n,
      syscalls::getgroups(static_cast<int>(groups.size()), groups.data()));
  groups.resize(static_cast<size_t>(n));
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  ASSERT_OK_AND_ASSIGN(ProcCredentials read,
                       proc.ReadCredentials(syscalls::getpid()));
  EXPECT_EQ(read.fsuid, 0u);
  EXPECT_THAT(read.groups, UnorderedElementsAreArray(groups));
  EXPECT_TRUE(read.cap_effective.Has(CAP_FSETID));
  EXPECT_THAT(proc.SharesMyUserNamespace(syscalls::getpid()),
              IsOkAndHolds(true));
  EXPECT_THAT(InInitUserNamespace(), IsOkAndHolds(true));
}

// kthreadd is thread 2 of the guest. A task's name may hold a parenthesis and
// what looks like the fields after it.
TEST(ProcStatusTest, TellsAKernelThread) {
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  constexpr pid_t kKthreadd = 2;
  EXPECT_THAT(proc.IsKernelThread(kKthreadd), IsOkAndHolds(true));
  EXPECT_THAT(proc.IsKernelThread(syscalls::getpid()), IsOkAndHolds(false));
  EXPECT_THAT(ProcDir().IsKernelThread(kKthreadd), Not(IsOk()));
  EXPECT_THAT(IsKernelThreadStat("7 (a) S 1 1 1 0 -1 2097152) S 1 1 1 0 -1 64"),
              IsOkAndHolds(false));
  EXPECT_THAT(IsKernelThreadStat("7 (a) S 1 1 1 0 -1"), Not(IsOk()));
  EXPECT_THAT(IsKernelThreadStat("7 (a) S 1 1 1 0 -1 x"), Not(IsOk()));
  EXPECT_THAT(IsKernelThreadStat("7"), Not(IsOk()));
}

// A filesystem uid other than 0 drops the filesystem capabilities, CAP_FSETID
// among them, from the effective set (security/commoncap.c:cap_task_fix_setuid
// (Linux v7.3-rc7)), and /proc shows both, for another thread of this
// process.
TEST(ProcStatusTest, ReadsAThreadThatDroppedCapFsetid) {
  ThreadAtFsuid thread(kThreadFsuid, CapFsetid::kDropped);
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  ASSERT_OK_AND_ASSIGN(ProcCredentials read,
                       proc.ReadCredentials(thread.tid()));
  EXPECT_EQ(read.fsuid, kThreadFsuid);
  EXPECT_FALSE(read.cap_effective.Has(CAP_FSETID));
  EXPECT_THAT(proc.SharesMyUserNamespace(thread.tid()), IsOkAndHolds(true));
}

// A thread that exited has no /proc entry. The kernel hands pids out
// cyclically (alloc_pid's idr_alloc_cyclic, kernel/pid.c:262 (Linux
// v7.3-rc7)), so the joined thread's tid names no task for the rest of the
// test.
TEST(ProcStatusTest, AThreadThatExitedIsUnreadable) {
  std::promise<pid_t> tid;
  std::thread thread([&] { tid.set_value(syscalls::gettid()); });
  pid_t gone = tid.get_future().get();
  JoinUntilGone(thread, gone);
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  EXPECT_THAT(proc.ReadCredentials(gone), Not(IsOk()));
  EXPECT_THAT(proc.SharesMyUserNamespace(gone), Not(IsOk()));
}

// The NSpid line's pids, one per pid namespace from the reader's down; none
// at all, the line absent, is a kernel without pid namespaces. Only a line
// that starts with "NSpid:" is it: the command in Name: may hold the text.
TEST(ProcStatusTest, ParsesTheNsPidLine) {
  EXPECT_THAT(ParseNsPids("Name:\tsh\nNSpid:\t312\n"),
              IsOkAndHolds(Optional(ElementsAre(312u))));
  EXPECT_THAT(ParseNsPids("NStgid:\t1\t2\nNSpid:\t312\t312\n"),
              IsOkAndHolds(Optional(ElementsAre(312u, 312u))));
  EXPECT_THAT(ParseNsPids("Name:\tsh\nPid:\t312\n"),
              IsOkAndHolds(std::nullopt));
  EXPECT_THAT(ParseNsPids("NSpid:\n"), IsOkAndHolds(Optional(IsEmpty())));
  EXPECT_THAT(ParseNsPids("Name:\tNSpid:\t7\nNSpid:\t312\n"),
              IsOkAndHolds(Optional(ElementsAre(312u))));
  EXPECT_THAT(ParseNsPids("Name:\tNSpid:\t7\n"), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(ParseNsPids("NSpid:\tthree\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// The ids of a user namespace's map file that are ids of the reader's
// namespace ("inside outside count", user_namespaces(7)): the outside column.
TEST(ProcStatusTest, AnIdMapMapsTheOutsideIdsOfItsRanges) {
  constexpr char kMap[] =
      "         0          0          1\n      2000       2000          1\n";
  EXPECT_THAT(IdMapMaps(kMap, 0), IsOkAndHolds(true));
  EXPECT_THAT(IdMapMaps(kMap, 2000), IsOkAndHolds(true));
  EXPECT_THAT(IdMapMaps(kMap, 1), IsOkAndHolds(false));
  EXPECT_THAT(IdMapMaps(kMap, 2001), IsOkAndHolds(false));
  constexpr char kShifted[] = "0 100000 65536\n";
  EXPECT_THAT(IdMapMaps(kShifted, 100000), IsOkAndHolds(true));
  EXPECT_THAT(IdMapMaps(kShifted, 165535), IsOkAndHolds(true));
  EXPECT_THAT(IdMapMaps(kShifted, 165536), IsOkAndHolds(false));
  EXPECT_THAT(IdMapMaps(kShifted, 0), IsOkAndHolds(false));
  // The init namespace's own map, to the last id.
  constexpr char kInit[] = "0 0 4294967295\n";
  EXPECT_THAT(IdMapMaps(kInit, 4294967294u), IsOkAndHolds(true));
  EXPECT_THAT(IdMapMaps("", 0), IsOkAndHolds(false));
  EXPECT_THAT(IdMapMaps("0 zero 1\n", 0), Not(IsOk()));
  EXPECT_THAT(IdMapMaps("0 0\n", 0), Not(IsOk()));
}

// The line of an overlayfs with "idmapped" among its mount's own options: not
// among its superblock's, which may name a directory so, nor of another type.
TEST(ProcStatusTest, FindsAnIdmappedOverlayInAMountTable) {
  constexpr char kPlain[] =
      "22 1 0:5 / / rw,relatime - ext4 /dev/vda rw\n"
      "31 22 0:40 / /m rw,relatime shared:7 - overlay o rw,lowerdir=idmapped\n"
      "32 22 0:5 /d /idmapped rw,idmapped - ext4 /dev/vda rw\n";
  EXPECT_THAT(ListsIdmappedOverlay(kPlain), IsOkAndHolds(false));
  EXPECT_THAT(ListsIdmappedOverlay(absl::StrCat(
                  kPlain,
                  "33 22 0:40 / /n rw,relatime,idmapped shared:7 master:2 - "
                  "overlay o rw,lowerdir=/l\n")),
              IsOkAndHolds(true));
  EXPECT_THAT(ListsIdmappedOverlay(""), IsOkAndHolds(false));
  for (std::string_view cut :
       {"33 22 0:40 / /n - overlay o rw\n", "33 22 0:40 / /n rw overlay\n",
        "33 22 0:40 / /n rw -\n"}) {
    EXPECT_THAT(ListsIdmappedOverlay(cut),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << cut;
  }
}

// This process's user namespace is the init one: it maps every id. A thread
// that exited has no map files.
TEST(ProcStatusTest, ATaskMapsIdsThroughItsMapFiles) {
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  EXPECT_THAT(proc.MapsUid(syscalls::getpid(), 0), IsOkAndHolds(true));
  EXPECT_THAT(proc.MapsGid(syscalls::getpid(), 2000), IsOkAndHolds(true));
  std::promise<pid_t> tid;
  std::thread thread([&] { tid.set_value(syscalls::gettid()); });
  pid_t gone = tid.get_future().get();
  JoinUntilGone(thread, gone);
  EXPECT_THAT(proc.MapsUid(gone, 0), Not(IsOk()));
  EXPECT_THAT(proc.MapsGid(gone, 0), Not(IsOk()));
}

}  // namespace
}  // namespace dcfs
