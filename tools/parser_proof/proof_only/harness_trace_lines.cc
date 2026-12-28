// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The recorder's lines in a serial log (tools/trace_lines.cc: FromTag and
// FromAnyTag, as they are), for crux-llvm. A trace test reads only FromAnyTag
// of each line of its guest's log.
//
// Proved, for a line of any kBytes bytes:
// - each tag is found in FromAnyTag of the line where the line has it, with the
//   same bytes after it, or in neither: the check of what was kept is the check
//   of the line;
// - what is kept starts with a tag, or is nothing;
// - nothing outside the line is read.
//
// Not covered: longer lines, and so two tags in one (the functions keep nothing
// from one byte to the next but their place; 25 bytes took over 9 minutes), and
// the split of a log into lines (RecordedLines, tools/trace_validate_test.cc:
// absl::StrSplit and a string for each line are more than crux can follow).
// (VACUITY_REFUSE is a line with no tag, VACUITY_ACCEPT one with a tag.)

#include <cstddef>
#include <string_view>

#include "tools/parser_proof/text_harness.h"
#include "tools/trace_lines.h"

namespace dcfs {
namespace {

// chosen: the longest tag has two places in it, and the shortest three, so that
// a tag is there with a byte before it, after it or on both sides.
constexpr size_t kBytes = 12;

void Prove() {
  AnyText<kBytes> line;
  std::string_view kept = FromAnyTag(line.view());
  bool starts_with_a_tag = false;
  for (std::string_view tag : kTraceTags) {
    std::string_view in_line = FromTag(line.view(), tag);
    CheckText(FromTag(kept, tag).size() == in_line.size(), "tag-place");
    starts_with_a_tag |= kept.size() == in_line.size();
  }
  // Both are the end of the line, so the same size is the same bytes.
  CheckText(SameText(kept, line.view().substr(kBytes - kept.size())),
            "end-of-the-line");
  CheckText(kept.empty() || starts_with_a_tag, "nothing-before-a-tag");
#ifdef VACUITY_ACCEPT
  CheckText(kept.empty(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(!kept.empty(), "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
