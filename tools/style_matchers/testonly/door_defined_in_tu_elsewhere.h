// A third file for door_defined_in_tu.query, included by
// door_defined_in_tu_bad.cc: the only body of a door its header declares.
// The translation unit has the body, but not in the door files, so the door
// is reported (backing_door_guard.query would never read this one).
#ifndef TOOLS_STYLE_MATCHERS_TESTONLY_DOOR_DEFINED_IN_TU_ELSEWHERE_H_
#define TOOLS_STYLE_MATCHERS_TESTONLY_DOOR_DEFINED_IN_TU_ELSEWHERE_H_

#include "absl/status/status.h"
#include "tools/style_matchers/door_defined_in_tu_bad.h"

inline absl::Status dcfs::door_tu_bad::DefinedInThirdFile(int fd) {
  return fd < 0 ? absl::InvalidArgumentError("fd") : absl::OkStatus();
}

#endif  // TOOLS_STYLE_MATCHERS_TESTONLY_DOOR_DEFINED_IN_TU_ELSEWHERE_H_
