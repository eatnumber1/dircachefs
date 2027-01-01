// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What clang refuses of a call that may wait for a disk. The compilation is the
// test: with -verify it fails unless clang gives just the warnings expected
// here. No proof can say this, as it is about the compiler.
#include <type_traits>

#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/inline_io.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "ringwork/co.h"

// As errors they would leave no object file for Bazel.
#pragma clang diagnostic warning "-Wthread-safety"

// Nobody calls the examples.
#pragma clang diagnostic ignored "-Wunused-function"

namespace dcfs {
namespace {

// What the write lock of the cache is to do with the permission: it gives it up
// while it is held.
class ABSL_SCOPED_LOCKABLE WriteLock {
 public:
  // Clang does not look at a default one that does nothing.
  // NOLINTBEGIN(modernize-use-equals-default)
  // Not ABSL_UNLOCK_FUNCTION: after that clang does not give it back.
  WriteLock() __attribute__((release_capability(kMayWaitForDisk))) {}
  ~WriteLock() ABSL_UNLOCK_FUNCTION() {}
  // NOLINTEND(modernize-use-equals-default)
  WriteLock(const WriteLock &) = delete;
  WriteLock &operator=(const WriteLock &) = delete;
  WriteLock(WriteLock &&) = delete;
  WriteLock &operator=(WriteLock &&) = delete;
};

absl::Status Statx() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  return absl::OkStatus();
}

absl::Status Marked() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  return Statx();
}

absl::Status Unmarked() {
  return Statx();  // expected-warning {{requires holding}}
}

absl::Status Ask(Request & /*request*/)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  return absl::OkStatus();
}

// As the code of the daemon: a request does not give the permission, as the one
// of a test does (testonly/own_request.h).
absl::Status WithARequest(Request &request) {
  return Ask(request);  // expected-warning {{requires holding}}
}

absl::Status WithARequestUnderTheLock(Request &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock;
  return Ask(request);  // expected-warning {{requires holding}}
}

absl::Status PassesOn(DiskRef<absl::Status()> ask)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  return ask();
}

absl::Status AroundTheLock() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::Status before = Statx();
  {
    WriteLock lock;
  }
  before.Update(Marked());
  return before;
}

absl::Status UnderTheLock() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock;
  return Statx();  // expected-warning {{requires holding}}
}

absl::Status ByAnotherUnderTheLock()
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock;
  return Marked();  // expected-warning {{requires holding}}
}

absl::Status PassedOnUnderTheLock(DiskRef<absl::Status()> ask)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock;
  return ask();  // expected-warning {{requires holding}}
}

absl::Status ByAMarkedLambda() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  return PassesOn(DiskRef<absl::Status()>(
      []() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) { return Statx(); }));
}

absl::Status ByAnUnmarkedLambda()
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  return PassesOn(DiskRef<absl::Status()>([] {
    return Statx();  // expected-warning {{requires holding}}
  }));
}

co::Co<absl::Status> Coroutine()
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  co_return Statx();
}

co::Co<absl::Status> AwaitedUnderTheLock()
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock;
  co_return co_await Coroutine();  // expected-warning {{requires holding}}
}

// One made before the lock cannot be awaited under it: an await takes what it
// awaits by value.
static_assert(!std::is_move_constructible_v<co::Co<absl::Status>>);

co::Co<absl::StatusOr<int>> Answer()
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  co_return 0;
}

absl::Status MadeBeforeTheLock()
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  InlineIo io;
  co::Request<absl::StatusOr<int>> made(io, Answer());
  WriteLock lock;
  absl::StatusOr<int> answer =
      AnswerAtOnce(io, made);  // expected-warning {{requires holding}}
  return answer.status();
}

// Only its friends make one.
static_assert(!std::is_default_constructible_v<NoLockHeld>);
static_assert(!std::is_copy_constructible_v<NoLockHeld>);

absl::Status WhatNobodyCallsUnderALock() {
  AssertMayWaitForDisk();
  return Statx();
}

}  // namespace
}  // namespace dcfs
