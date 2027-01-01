// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// WriteFile over every outcome of every system call it makes (F3082): each may
// succeed, take any count of the bytes, or fail, and each run is one way
// through. The calls are fakes (-Wl,--wrap) of a kernel with one file: no disk
// gives most of these outcomes. So is the switch to the caller, which runs what
// it is given or refuses: as_caller_test has its own calls' outcomes.
// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <linux/capability.h>
#include <linux/fs.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/casts.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/as_caller.h"
#include "dcfs/backing.h"
#include "dcfs/testonly/choices.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

// The caller, with something of its own in all that the switch takes on.
Credentials Caller() {
  constexpr uid_t kUid = 1000;
  constexpr gid_t kGid = 1001;
  constexpr gid_t kGroup = 1002;
  constexpr mode_t kUmask = 0027;
  CapabilitySet capabilities;
  capabilities.Add(CAP_SYS_RESOURCE);
  return {.uid = kUid,
          .gid = kGid,
          .groups = {kGroup},
          .umask = kUmask,
          .capabilities = capabilities};
}

struct Request {
  std::string_view data;
  off_t offset = 0;
  FileIo io = FileIo::kBuffered;
};

// One run: the request, the kernel, and what it did.
struct OneRun {
  Request request;
  std::string file;
  // The bytes the file has taken, and whether any write was asked for.
  size_t taken = 0;
  bool wrote = false;
  // Between the switch to the caller and the switch back.
  bool as_caller = false;
  // The switch was refused.
  bool refused = false;
  // The file is written through, and the sync of bytes it has taken failed.
  bool sync_failed = false;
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

// `file` with `bytes` written at `at`. A write of none makes no file longer.
std::string Written(std::string file, size_t at, std::string_view bytes) {
  if (bytes.empty()) return file;
  file.resize(std::max(file.size(), at + bytes.size()));
  return file.replace(at, bytes.size(), bytes);
}

// A write of `bytes` at `at`: an errno, or any count of them, which may be none
// (that is EIO to a writeback, which has no use for a count). Or an errno with
// any count of them in the file: the sync's, where the file is written through
// (chattr +S, a mount with `sync`).
// Read, not pinned: include/linux/fs.h:generic_write_sync (Linux v6.18).
absl::StatusOr<size_t> Write(std::string_view bytes, size_t at) {
  OneRun &run = TheRun();
  EXPECT_TRUE(run.as_caller);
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
  size_t outcome = TheChoices().Below(kErrnos + (2 * bytes.size()) + 1);
  if (outcome < kErrnos) {
    run.error = outcome == 0 ? EPERM : ENOSPC;
    return ErrnoToStatus(run.error, "refused by the test");
  }
  size_t count = outcome - kErrnos;
  if (count > bytes.size()) {
    count -= bytes.size();
    run.sync_failed = true;
  }
  run.file = Written(run.file, at, bytes.substr(0, count));
  run.taken += count;
  bool failed =
      run.sync_failed || (count == 0 && run.request.io == FileIo::kWriteback);
  run.error = failed ? EIO : 0;
  if (run.sync_failed) return ErrnoToStatus(EIO, "the test's failed sync");
  return count;
}

}  // namespace

// The wrappers of RunAsCaller and of dcfs::syscalls, by their mangled names.
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, so
// they must be external
absl::Status
WrapRunAsCaller(const Credentials &caller, CapabilitySet required, RootCapabilities root, absl::FunctionRef<void()> body) asm(
    "__wrap__ZN4dcfs11RunAsCallerERKN7bedrock11CredentialsENS0_13Capability"
    "SetENS_16RootCapabilitiesEN4absl12lts_2026081711FunctionRefIFvvEEE");
absl::StatusOr<struct stat> WrapFstat(const FileDescriptor &) asm(
    "__wrap__ZN7bedrock8syscalls5fstatERKNS_14FileDescriptorE");
absl::StatusOr<size_t>
WrapPwrite(const FileDescriptor &, const void *absl_nonnull buf, size_t count, off_t) asm(
    "__wrap__ZN7bedrock8syscalls6pwriteERKNS_14FileDescriptorEPKvml");
absl::StatusOr<size_t>
WrapPwritev2(const FileDescriptor &, std::span<const struct iovec> iov, off_t offset, int flags) asm(
    "__wrap__ZN7bedrock8syscalls8pwritev2ERKNS_14FileDescriptorENSt"
    "3__14spanIK5iovecLm18446744073709551615EEEli");

absl::Status WrapRunAsCaller(const Credentials &caller, CapabilitySet required,
                             RootCapabilities root,
                             absl::FunctionRef<void()> body) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs11RunAsCallerERKN7bedrock11CredentialsENS0_13Capability"
          "SetENS_16RootCapabilitiesEN4absl12lts_2026081711FunctionRefIFvvEEE"){
          WrapperScope::kSuite, ""};
  calls.Fired();
  OneRun &run = TheRun();
  Credentials callers = Caller();
  EXPECT_EQ(caller.uid, callers.uid);
  EXPECT_EQ(caller.gid, callers.gid);
  EXPECT_EQ(caller.groups, callers.groups);
  EXPECT_EQ(caller.umask, callers.umask);
  EXPECT_EQ(caller.capabilities.ToKernel(), callers.capabilities.ToKernel());
  // The kernel has removed the privileges a write removes.
  CapabilitySet fsetid;
  fsetid.Add(CAP_FSETID);
  EXPECT_EQ(required.ToKernel(), fsetid.ToKernel());
  EXPECT_EQ(root, RootCapabilities::kTheDaemons);
  // One switch for the whole of it.
  EXPECT_FALSE(run.wrote || run.refused);
  if (TheChoices().Either()) {
    run.refused = true;
    run.error = ENOMEM;
    return ErrnoToStatus(ENOMEM, "refused by the test");
  }
  run.as_caller = true;
  body();
  run.as_caller = false;
  return absl::OkStatus();
}

absl::StatusOr<struct stat> WrapFstat(const FileDescriptor & /*fd*/) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls5fstatERKNS_14FileDescriptorE"){
          WrapperScope::kSuite, ""};
  calls.Fired();
  OneRun &run = TheRun();
  EXPECT_TRUE(run.as_caller);
  if (TheChoices().Either()) {
    // Nothing says whether the write's EPERM is the caller's answer, or an
    // append was owed.
    run.append_owed = false;
    run.error = EIO;
    return ErrnoToStatus(run.error, "refused by the test");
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
          "_ZN7bedrock8syscalls6pwriteERKNS_14FileDescriptorEPKvml"){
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
          "_ZN7bedrock8syscalls8pwritev2ERKNS_14FileDescriptorENSt"
          "3__14spanIK5iovecLm18446744073709551615EEEli"){WrapperScope::kSuite,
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
    // Of a write that is told its count, none is lost in an error, but in the
    // sync's own.
    EXPECT_TRUE(request.io == FileIo::kWriteback ||
                (run.taken != 0) == run.sync_failed);
  }
}

TEST(WriteFileTest, WhateverItsCallsAnswerTheFileAndTheAnswerAgree) {
  Choices &choices = TheChoices();
  Credentials caller = Caller();
  do {
    OneRun &run = TheRun();
    run = {};
    run.request = {
        .data = choices.Of<std::string_view>({"a", "ab", "abc"}),
        .offset = choices.Of<off_t>({0, 1}),
        .io = choices.Of<FileIo>(
            {FileIo::kBuffered, FileIo::kWriteback, FileIo::kDirect})};
    std::string before = choices.Of<std::string>({"", "x", "xyz"});
    run.file = before;
    absl::StatusOr<size_t> answer =
        WriteFile(caller, FileDescriptor(), run.request.data,
                  run.request.offset, run.request.io);
    ExpectAnswered(answer, run, before);
    ASSERT_FALSE(HasFailure()) << choices.ToString() << ": " << answer.status();
  } while (choices.Next());
}

}  // namespace
}  // namespace dcfs
