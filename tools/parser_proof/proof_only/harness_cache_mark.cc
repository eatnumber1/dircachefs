// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The mark beside the cache's database (dcfs/cache_mark.cc, as it is), for
// crux-llvm, over the calls of mark_stubs.cc.
//
// Proved, for a run that may look for the mark first (IsThere, whose failure
// ends the start) and then makes any kChanges calls of Make and Remove,
// whatever an earlier run left in memory and on the disk, and whichever system
// calls fail with whatever errno:
// - IsThere says what is so;
// - after a Make that succeeds the mark is there, durably, and is neither gone
//   nor missing; after a Remove that succeeds it is gone, durably;
// - IsGone is said only of a mark that is gone, durably: no power loss brings
//   it back. So an open that the cache cannot record is answered only then;
// - in a run that looked, or tried to remove it, a mark that IsMissing does not
//   say to be missing is there;
// - Remove of one that is known to be gone makes no system call, and each other
//   change that succeeds ends with one fsync;
// - a call that fails answers the errno of the system call that did, which is
//   the last it makes, and every descriptor of the mark is closed.
//
// Not covered: what an fsync that fails does to the disk, but that it is not
// taken for one that succeeded;
// a look after a change, which dcfs never takes; and more changes in one run
// (the object keeps two bits, both of which these give any value).

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/cache_mark.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/mark_ghost.h"

namespace dcfs {
namespace {

FileDescriptor Directory() {
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = kMarkDirectory;
  return fd;
}

// The errno of `answer` is that of the system call that failed, if one did.
void CheckAnswer(const absl::Status &answer) {
  Check(answer.ok() == (g_mark.error == 0), "answer");
  if (!answer.ok()) Check(StatusToErrno(answer) == g_mark.error, "errno");
  Check(g_mark.open == 0, "left-open");
}

bool IsThere(CacheMark &mark) {
  absl::StatusOr<bool> answer = mark.IsThere();
  CheckAnswer(answer.status());
  if (g_mark.error != 0) return false;
  Check(*answer == g_mark.there, "is-there");
  Check(mark.IsMissing() != g_mark.there, "missing-after-a-look");
  return true;
}

bool Make(CacheMark &mark) {
  absl::Status answer = mark.Make();
  CheckAnswer(answer);
  Check(!mark.IsGone(), "gone-after-make");
  if (g_mark.error != 0) return false;
  Check(g_mark.there && !g_mark.maybe_gone, "made-durably");
  Check(!mark.IsMissing(), "missing-after-make");
  Check(g_mark.fsyncs == 1, "one-fsync");
  return true;
}

bool Remove(CacheMark &mark) {
  bool was_gone = mark.IsGone();
  absl::Status answer = mark.Remove();
  CheckAnswer(answer);
  Check(mark.IsMissing(), "missing-after-remove");
  Check(mark.IsGone() == answer.ok(), "gone-after-remove");
  Check(!was_gone || g_mark.calls == 0, "gone-costs-nothing");
  if (answer.ok()) Check(was_gone || g_mark.fsyncs == 1, "one-fsync");
  return answer.ok();
}

void NewCall() {
  g_mark.calls = 0;
  g_mark.fsyncs = 0;
  g_mark.error = 0;
}

void Prove() {
  g_mark.there = Either("there");
  g_mark.maybe_there = g_mark.there || Either("there on the disk");
  g_mark.maybe_gone = !g_mark.there || Either("gone on the disk");
  CacheMark mark(Directory(), "db");
  Check(!mark.IsGone(), "gone-at-the-start");
  bool looked = Either("look");
  if (looked && !IsThere(mark)) return;
  constexpr int kChanges = 3;  // chosen: one more than the bits it keeps
  [[maybe_unused]] bool succeeded = false;
  for (int i = 0; i < kChanges; ++i) {
    NewCall();
    if (Either("make")) {
      succeeded = Make(mark);
    } else {
      succeeded = Remove(mark);
      looked = true;
    }
    if (mark.IsGone()) {
      Check(!g_mark.there && !g_mark.maybe_there, "gone-durably");
    }
    if (looked && !mark.IsMissing()) Check(g_mark.there, "missing-unsaid");
  }
#ifdef VACUITY_ACCEPT
  Check(!succeeded, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(succeeded, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
