// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What clang refuses of a call that may wait for a disk. The compilation is the
// test: with -verify it fails unless clang gives just the warnings expected
// here. No proof can say this, as it is about the compiler.
#include <type_traits>
#include <utility>

#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/cache.h"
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

absl::Status WithARequestUnderTheLock(Cache &cache, Request &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock(cache);
  return Ask(request);  // expected-warning {{requires holding}}
}

absl::Status PassesOn(DiskRef<absl::Status()> ask)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  return ask();
}

absl::Status AroundTheLock(Cache &cache)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::Status before = Statx();
  {
    WriteLock lock(cache);
  }
  before.Update(Marked());
  return before;
}

absl::Status UnderTheLock(Cache &cache)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock(cache);
  return Statx();  // expected-warning {{requires holding}}
}

absl::Status ByAnotherUnderTheLock(Cache &cache)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock(cache);
  return Marked();  // expected-warning {{requires holding}}
}

absl::Status PassedOnUnderTheLock(Cache &cache, DiskRef<absl::Status()> ask)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock(cache);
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

absl::Status WithTheConnection(Cache &cache)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock(cache);
  return lock.db().Transaction([] { return absl::OkStatus(); });
}

absl::Status TakesTheLock(Cache &cache)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock(cache);
  return absl::OkStatus();
}

template <typename Lock>
concept GivesTheConnection = requires { std::declval<Lock>().db(); };

static_assert(GivesTheConnection<WriteLock &>);
// A temporary is gone before the reference is used.
static_assert(!GivesTheConnection<WriteLock>);

// It would wait for itself.
absl::Status TwiceTheLock(Cache &cache)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock(cache);
  return TakesTheLock(cache);  // expected-warning {{requires holding}}
}

absl::Status TheLockWithoutThePermission(Cache &cache) {
  WriteLock lock(cache);  // expected-warning {{was not held}}
  return absl::OkStatus();
}  // expected-warning {{still held}}

co::Co<absl::Status> Coroutine()
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  co_return Statx();
}

co::Co<absl::Status> AwaitedUnderTheLock(Cache &cache)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock(cache);
  co_return co_await Coroutine();  // expected-warning {{requires holding}}
}

co::Co<absl::Status> AsksForNoDisk() { co_return absl::OkStatus(); }

// Clang takes this one. The lint refuses both, and its list
// (tools/style_checks_allow.txt) says so: it fails if it finds one no more.
co::Co<absl::Status> AwaitedForNoDiskUnderTheLock(Cache &cache)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  WriteLock lock(cache);
  co_return co_await AsksForNoDisk();
}

// One made before the lock cannot be awaited under it: an await takes what it
// awaits by value.
static_assert(!std::is_move_constructible_v<co::Co<absl::Status>>);

co::Co<absl::StatusOr<int>> Answer()
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  co_return 0;
}

absl::Status MadeBeforeTheLock(Cache &cache)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  InlineIo io;
  co::Request<absl::StatusOr<int>> made(io, Answer());
  WriteLock lock(cache);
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
