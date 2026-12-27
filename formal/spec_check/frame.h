// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which variables the actions of a next-state relation say nothing of: neither
// primed nor in UNCHANGED, on some branch.
#ifndef DCFS_FORMAL_SPEC_CHECK_FRAME_H_
#define DCFS_FORMAL_SPEC_CHECK_FRAME_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "formal/spec_check/model.h"

namespace dcfs {

// A variable that an action leaves out.
struct FrameGap {
  std::string_view action;
  std::string_view variable;
  Place place;
  // Whether other branches of the action have it; `place` is then the branch.
  bool on_branch = false;
};

// Something the analysis does not follow, which is not to be taken for a
// complete frame.
struct FrameRefusal {
  std::string name;
  std::string why;
  std::optional<Place> place;
};

struct FrameResult {
  std::vector<FrameGap> gaps;
  std::optional<FrameRefusal> refusal;
};

// The gaps in the actions of `expression`, the body of the definition `name`:
// a next-state relation, or with `temporal` a specification, whose [A]_v has
// it. `replaced` has the UID of each definition that the configuration replaces
// by another, and the UID of that.
FrameResult FindFrameGaps(
    const Model &model,
    const absl::flat_hash_map<std::string_view, std::string_view> &replaced,
    std::string_view name, bool temporal);

}  // namespace dcfs

#endif  // DCFS_FORMAL_SPEC_CHECK_FRAME_H_
