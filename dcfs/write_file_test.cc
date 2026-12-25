// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// WriteFile over every outcome of every system call it makes (F3082): each may
// succeed, take any count of the bytes, or fail, and each run is one way
// through. The calls are fakes (-Wl,--wrap) of a kernel with one thread and one
// file: no disk gives most of these outcomes. Not among them is a restore of
// root's credentials that fails, which ends the process: that is
// dir_cache_fs_failed_restore_test's for the ids and groups. For the
// capabilities (AsCallerRaising's capset of the sets it read before) no test
// yet fails if the exit is taken out: BackingFaultTest's caller without
// CAP_SETGID then ends at the setgroups after it.
// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <linux/capability.h>
#include <sys/stat.h>
#include <sys/uio.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/casts.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/capability_set.h"
#include "dcfs/credentials.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/choices.h"
#include "dcfs/testonly/wrapper_calls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;

constexpr gid_t kDaemonGroup = 4;
// Three numbers, so that none is taken for another.
constexpr uid_t kCallersUid = 1000;
constexpr gid_t kCallersGid = 2000;
constexpr gid_t kCallersGroup = 3000;

struct Request {
  Credentials caller = {.uid = 0, .gid = 0, .groups = {}, .capabilities = {}};
  std::string_view data;
  off_t offset = 0;
  FileIo io = FileIo::kBuffered;
};

// One run: the request, the kernel, and what it did.
struct OneRun {
  Request request;
  // The daemon's thread, which starts and has to end as root.
  uid_t fsuid = 0;
  gid_t fsgid = 0;
  std::vector<gid_t> groups = {kDaemonGroup};
  mode_t umask = 0;
  CapabilitySet effective = kEveryCapability;
  CapabilitySet permitted = kEveryCapability;
  std::string file;
  // The bytes the file has taken, and whether any write was asked for.
  size_t taken = 0;
  bool wrote = false;
  // A step of the switch to the caller failed.
  bool refused = false;
  // The errno the request has to fail with, if it stopped here: 0 for none.
  int error = 0;
  // The end of an append-only file, which took no write at an offset: it has to
  // be asked for an append.
  bool append_owed = false;
};

Choices &TheChoices() {
  static absl::NoDestructor<Choices> choices;
  return *choices;
}

OneRun &TheRun() {
  static absl::NoDestructor<OneRun> run;
  return *run;
}

// The answer to a step of the switch: `error`, or OK. After the first that
// fails, and after the write, come the steps back to root.
absl::Status Step(int error) {
  OneRun &run = TheRun();
  if (run.refused || run.wrote || !TheChoices().Either()) {
    return absl::OkStatus();
  }
  run.refused = true;
  run.error = error;
  return ErrnoToStatus(error, "refused by the test");
}

// `file` with `bytes` written at `at`. A write of none makes no file longer.
std::string Written(std::string file, size_t at, std::string_view bytes) {
  if (bytes.empty()) return file;
  file.resize(std::max(file.size(), at + bytes.size()));
  return file.replace(at, bytes.size(), bytes);
}

bool Within(CapabilitySet some, CapabilitySet all) {
  return (some.ToKernel() & ~all.ToKernel()) == 0;
}

// What a write as `caller` runs with: root's keeps every capability, another's
// has its own, what a write needs whose privileges the kernel has removed, and
// CAP_SETFCAP (backing.cc:CallerEffective).
CapabilitySet EffectiveOf(const Credentials &caller) {
  if (caller.uid == 0) return kEveryCapability;
  CapabilitySet effective = caller.capabilities;
  effective.Add(CAP_FSETID);
  effective.Add(CAP_SETFCAP);
  return effective;
}

// A write of `bytes` at `at`: an errno, or any count of them, which may be none
// (that is EIO to a writeback, which has no use for a count).
absl::StatusOr<size_t> Write(std::string_view bytes, size_t at) {
  OneRun &run = TheRun();
  const Credentials &caller = run.request.caller;
  EXPECT_FALSE(run.refused);
  EXPECT_EQ(run.fsuid, caller.uid);
  EXPECT_EQ(run.fsgid, caller.gid);
  EXPECT_EQ(run.groups, caller.groups);
  EXPECT_EQ(run.umask, caller.umask);
  EXPECT_EQ(run.effective.ToKernel(), EffectiveOf(caller).ToKernel());
  EXPECT_EQ(bytes.size(), run.request.data.size() - run.taken);
  // One call, but for a writeback.
  EXPECT_TRUE(run.request.io == FileIo::kWriteback || run.taken == 0);
  // None after an error, but for the append that is owed.
  EXPECT_TRUE(run.error == 0 || run.append_owed);
  if (run.request.io == FileIo::kDirect) {
    // Read, not pinned: the most a block device asks for is a page
    // (backing.cc:kDirectIoAlignment).
    constexpr uintptr_t kPage = 4096;
    EXPECT_EQ(absl::bit_cast<uintptr_t>(bytes.data()) % kPage, 0u);
  }
  run.wrote = true;
  run.append_owed = false;
  // An append-only file's EPERM, and any other errno.
  constexpr int kErrnos = 2;
  size_t outcome = TheChoices().Below(kErrnos + bytes.size() + 1);
  if (outcome < kErrnos) {
    run.error = outcome == 0 ? EPERM : ENOSPC;
    return ErrnoToStatus(run.error, "refused by the test");
  }
  size_t count = outcome - kErrnos;
  run.file = Written(run.file, at, bytes.substr(0, count));
  run.taken += count;
  run.error = count == 0 && run.request.io == FileIo::kWriteback ? EIO : 0;
  return count;
}

}  // namespace

// The wrappers of dcfs::syscalls, by their mangled names.
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, so
// they must be external
uid_t WrapFsuid() asm("__wrap__ZN4dcfs8syscalls5fsuidEv");
gid_t WrapFsgid() asm("__wrap__ZN4dcfs8syscalls5fsgidEv");
absl::Status WrapSetfsuid(uid_t uid) asm("__wrap__ZN4dcfs8syscalls8setfsuidEj");
absl::Status WrapSetfsgid(gid_t gid) asm("__wrap__ZN4dcfs8syscalls8setfsgidEj");
absl::Status WrapSetgroups(std::span<const gid_t> groups) asm(
    "__wrap__ZN4dcfs8syscalls9setgroupsENSt3__"
    "14spanIKjLm18446744073709551615EEE");
absl::StatusOr<int> WrapGetgroups(int size, gid_t *absl_nullable list) asm(
    "__wrap__ZN4dcfs8syscalls9getgroupsEiPj");
mode_t WrapUmask(mode_t mask) asm("__wrap__ZN4dcfs8syscalls5umaskEj");
absl::StatusOr<syscalls::CapabilitySets> WrapCapget() asm(
    "__wrap__ZN4dcfs8syscalls6capgetEv");
absl::Status WrapCapset(const syscalls::CapabilitySets &sets) asm(
    "__wrap__ZN4dcfs8syscalls6capsetERKNS0_14CapabilitySetsE");
absl::StatusOr<struct stat> WrapFstat(const FileDescriptor &) asm(
    "__wrap__ZN4dcfs8syscalls5fstatERKNS_14FileDescriptorE");
absl::StatusOr<size_t> WrapPwrite(
    const FileDescriptor &, const void *absl_nonnull buf, size_t count,
    off_t) asm("__wrap__ZN4dcfs8syscalls6pwriteERKNS_14FileDescriptorEPKvml");
absl::StatusOr<size_t>
WrapPwritev2(const FileDescriptor &, std::span<const struct iovec> iov, off_t offset, int flags) asm(
    "__wrap__ZN4dcfs8syscalls8pwritev2ERKNS_14FileDescriptorENSt3__"
    "14spanIK5iovecLm18446744073709551615EEEli");

uid_t WrapFsuid() {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls5fsuidEv"){WrapperScope::kSuite, ""};
  calls.Fired();
  return TheRun().fsuid;
}

gid_t WrapFsgid() {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls5fsgidEv"){WrapperScope::kSuite, ""};
  calls.Fired();
  return TheRun().fsgid;
}

absl::Status WrapSetfsuid(uid_t uid) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls8setfsuidEj"){WrapperScope::kSuite, ""};
  calls.Fired();
  RETURN_IF_ERROR(Step(EPERM));
  OneRun &run = TheRun();
  // The thread's other ids are root's (kernel/sys.c:__sys_setfsuid, Linux v6.12
  // and v6.18; setfsgid likewise).
  if (uid != 0 && !run.effective.Has(CAP_SETUID)) {
    return ErrnoToStatus(EPERM, "setfsuid");
  }
  // security/commoncap.c:cap_task_fix_setuid (Linux v6.12 and v6.18).
  uint64_t effective = run.effective.ToKernel();
  constexpr uint64_t kFilesystem = kFilesystemCapabilities.ToKernel();
  if (run.fsuid == 0 && uid != 0) effective &= ~kFilesystem;
  if (run.fsuid != 0 && uid == 0) {
    effective |= kFilesystem & run.permitted.ToKernel();
  }
  run.effective = CapabilitySet::FromKernel(effective);
  run.fsuid = uid;
  return absl::OkStatus();
}

absl::Status WrapSetfsgid(gid_t gid) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls8setfsgidEj"){WrapperScope::kSuite, ""};
  calls.Fired();
  RETURN_IF_ERROR(Step(EPERM));
  OneRun &run = TheRun();
  if (gid != 0 && !run.effective.Has(CAP_SETGID)) {
    return ErrnoToStatus(EPERM, "setfsgid");
  }
  run.fsgid = gid;
  return absl::OkStatus();
}

absl::Status WrapSetgroups(std::span<const gid_t> groups) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls9setgroupsENSt3__"
          "14spanIKjLm18446744073709551615EEE"){WrapperScope::kSuite, ""};
  calls.Fired();
  RETURN_IF_ERROR(Step(ENOMEM));
  OneRun &run = TheRun();
  if (!run.effective.Has(CAP_SETGID)) return ErrnoToStatus(EPERM, "setgroups");
  run.groups.assign(groups.begin(), groups.end());
  return absl::OkStatus();
}

absl::StatusOr<int> WrapGetgroups(int size, gid_t *absl_nullable list) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls9getgroupsEiPj"){WrapperScope::kSuite, ""};
  calls.Fired();
  RETURN_IF_ERROR(Step(EINVAL));
  const std::vector<gid_t> &groups = TheRun().groups;
  if (size != 0) absl::c_copy(groups, list);
  return static_cast<int>(groups.size());
}

mode_t WrapUmask(mode_t mask) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls5umaskEj"){WrapperScope::kSuite, ""};
  calls.Fired();
  return std::exchange(TheRun().umask, mask);
}

absl::StatusOr<syscalls::CapabilitySets> WrapCapget() {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls6capgetEv"){WrapperScope::kSuite, ""};
  calls.Fired();
  RETURN_IF_ERROR(Step(EACCES));
  return syscalls::CapabilitySets{.effective = TheRun().effective,
                                  .permitted = TheRun().permitted,
                                  .inheritable = {}};
}

absl::Status WrapCapset(const syscalls::CapabilitySets &sets) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls6capsetERKNS0_14CapabilitySetsE"){
          WrapperScope::kSuite, ""};
  calls.Fired();
  RETURN_IF_ERROR(Step(EPERM));
  OneRun &run = TheRun();
  // security/commoncap.c:cap_capset (Linux v6.12 and v6.18): a permitted
  // capability never comes back, and none is effective that is not permitted.
  if (!Within(sets.permitted, run.permitted) ||
      !Within(sets.effective, sets.permitted)) {
    return ErrnoToStatus(EPERM, "capset");
  }
  run.permitted = sets.permitted;
  run.effective = sets.effective;
  return absl::OkStatus();
}

absl::StatusOr<struct stat> WrapFstat(const FileDescriptor & /*fd*/) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls5fstatERKNS_14FileDescriptorE"){
          WrapperScope::kSuite, ""};
  calls.Fired();
  OneRun &run = TheRun();
  if (TheChoices().Either()) {
    // Read only to decide: the write's EPERM stands.
    run.append_owed = false;
    return ErrnoToStatus(EIO, "refused by the test");
  }
  struct stat st = {};
  st.st_size = static_cast<off_t>(run.file.size());
  return st;
}

absl::StatusOr<size_t> WrapPwrite(const FileDescriptor & /*fd*/,
                                  const void *absl_nonnull buf, size_t count,
                                  off_t /*offset*/) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls6pwriteERKNS_14FileDescriptorEPKvml"){
          WrapperScope::kSuite, ""};
  calls.Fired();
  // The descriptor is O_APPEND's: the bytes go to the file's end, whatever the
  // offset.
  return Write({static_cast<const char *>(buf), count}, TheRun().file.size());
}

absl::StatusOr<size_t> WrapPwritev2(const FileDescriptor & /*fd*/,
                                    std::span<const struct iovec> iov,
                                    off_t offset, int flags) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls8pwritev2ERKNS_14FileDescriptorENSt3__"
          "14spanIK5iovecLm18446744073709551615EEEli"){WrapperScope::kSuite,
                                                       ""};
  calls.Fired();
  EXPECT_EQ(iov.size(), 1u);
  EXPECT_EQ(flags, RWF_NOAPPEND);
  OneRun &run = TheRun();
  auto at = static_cast<size_t>(offset);
  absl::StatusOr<size_t> written =
      Write({static_cast<const char *>(iov[0].iov_base), iov[0].iov_len}, at);
  run.append_owed = run.error == EPERM && at == run.file.size();
  return written;
}
// NOLINTEND(misc-use-internal-linkage)

namespace {

void ExpectAnswered(const absl::StatusOr<size_t> &answer, const OneRun &run,
                    const std::string &before) {
  const Request &request = run.request;
  // The bytes the file has taken are the first of the request's, where the
  // request says.
  EXPECT_EQ(run.file, Written(before, static_cast<size_t>(request.offset),
                              request.data.substr(0, run.taken)));
  EXPECT_EQ(StatusToErrno(answer.status()), run.error);
  EXPECT_FALSE(run.append_owed);
  EXPECT_TRUE(run.wrote || run.refused);
  if (answer.ok()) {
    EXPECT_EQ(*answer, run.taken);
    // The kernel looks at no count: a page is clean once this succeeds.
    EXPECT_TRUE(request.io != FileIo::kWriteback ||
                run.taken == request.data.size());
  } else {
    // Of a write that is told its count, none is lost in an error.
    EXPECT_TRUE(request.io == FileIo::kWriteback || run.taken == 0);
  }

  EXPECT_EQ(run.fsuid, 0u);
  EXPECT_EQ(run.fsgid, 0u);
  EXPECT_THAT(run.groups, ElementsAre(kDaemonGroup));
  EXPECT_EQ(run.umask, 0u);
  EXPECT_EQ(run.effective.ToKernel(), kEveryCapability.ToKernel());
  EXPECT_EQ(run.permitted.ToKernel(), kEveryCapability.ToKernel());
}

// Root, and another that holds no capability, one of each kind (one that the
// switch to its uid takes out, and one that it leaves), or every one.
std::vector<Credentials> Callers() {
  constexpr mode_t kUmask = 022;
  Credentials root = {.uid = 0,
                      .gid = kCallersGid,
                      .groups = {kCallersGroup},
                      .umask = kUmask,
                      .capabilities = {}};
  Credentials holds_none = root;
  holds_none.uid = kCallersUid;
  Credentials holds_two = holds_none;
  holds_two.capabilities.Add(CAP_CHOWN);
  holds_two.capabilities.Add(CAP_SYS_RESOURCE);
  Credentials holds_all = holds_none;
  holds_all.capabilities = kEveryCapability;
  return {root, holds_none, holds_two, holds_all};
}

TEST(WriteFileTest, WhateverItsCallsAnswerTheFileAndTheAnswerAgree) {
  Choices &choices = TheChoices();
  do {
    OneRun &run = TheRun();
    run = {};
    run.request = {
        .caller = choices.Of(Callers()),
        .data = choices.Of<std::string_view>({"a", "ab", "abc"}),
        .offset = choices.Of<off_t>({0, 1}),
        .io = choices.Of<FileIo>(
            {FileIo::kBuffered, FileIo::kWriteback, FileIo::kDirect})};
    std::string before = choices.Of<std::string>({"", "x", "xyz"});
    run.file = before;
    absl::StatusOr<size_t> answer =
        WriteFile(run.request.caller, FileDescriptor(), run.request.data,
                  run.request.offset, run.request.io);
    ExpectAnswered(answer, run, before);
    ASSERT_FALSE(HasFailure()) << choices.ToString() << ": " << answer.status();
  } while (choices.Next());
}

}  // namespace
}  // namespace dcfs
