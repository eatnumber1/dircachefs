// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of DirCacheFS's methods (dispatch_stubs.cc) keep for the
// harness of the dispatcher: which one was called, and with what.
#ifndef TOOLS_PARSER_PROOF_DISPATCH_GHOST_H_
#define TOOLS_PARSER_PROOF_DISPATCH_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/base/nullability.h"
#include "dcfs/protocol_events.h"

namespace dcfs {

// A call of the method that serves `op`. A text is where it lies and its size:
// nobody looks at its bytes.
struct Call {
  static constexpr size_t kMostNumbers = 4;
  Op op = Op::kOther;
  int64_t node = 0;
  // The request's body, for a method that is given it whole.
  const void *absl_nullable request = nullptr;
  std::array<uint64_t, kMostNumbers> numbers = {};
  std::array<std::string_view, 2> texts = {};
};

struct DispatchGhost {
  int calls = 0;
  Call call;
  int syncs = 0;
  // What the harness has the steps before the method say. As an errno, or 0: of
  // an earlier failed make (TakeFailedMake), and of the owners
  // (FollowOverflowIds).
  int failed_make = 0;
  int not_followed = 0;
  // The request is for a mountpoint's directory (MountpointOf).
  bool mountpoint = false;
  // The file is one of O_TMPFILE without a name (IsUnnamedTmpfile).
  bool unnamed = false;
  // ServeMountpoint was asked, and answered without the method.
  int served_there = 0;
  bool answered_there = false;
  // Whether an earlier request gave a row back that is not settled yet, and
  // whether that cannot be read yet either (SettleReinstated).
  bool reinstated = false;
  bool unsettled = false;
  // Nothing but its own answer is due for the request (OwesNothingFor), and the
  // cache had that (AttrsFromCache).
  bool owes_nothing = false;
  bool from_cache = false;
  // The steps around the method: LookAtSides, SettleReinstated and how often it
  // had run when the method was reached, and ReconcileUnmarked.
  int looks = 0;
  int settled = 0;
  int settled_before = 0;
  int reconciled = 0;
  // The errno of the one that answered, or 0.
  int answer = 0;
  // The errno of each read of the clock, or 0.
  int clock_failed = 0;
  // What `dcfs stats` counts by (SpinupMonitor) was told: how often that
  // something begins, and of the answers the last one.
  int spinups_begun = 0;
  int spinups_answered = 0;
  ProtocolRequest spinups_request;
  int spinups_errnum = 0;
  int reports = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern DispatchGhost g_dispatch __asm__("proof_dispatch_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_DISPATCH_GHOST_H_
