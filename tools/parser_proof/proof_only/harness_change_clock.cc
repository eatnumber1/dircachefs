// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An all-files answer mark blocks even a new snapshot, and closing it
// invalidates every older snapshot. Overlapping marks count independently.

#include <cstdint>

#include "dcfs/change_clock.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

void Prove() {
  auto file = static_cast<int64_t>(Any64("file"));
  // Leave room for the clock steps.
  uint64_t before = Any64("before") >> 2;
  ChangeClock answers;
  answers.seq = before;
  ChangeClock fills;
  uint64_t during = 0;
  {
    AllAnswerMark outer(answers);
    Check(!answers.UnchangedSince(file, answers.seq), "blocked-while-marked");
    {
      AllAnswerMark inner(answers);
      Check(!answers.UnchangedSince(file, answers.seq), "blocked-while-nested");
    }
    during = answers.seq;
    Check(!answers.UnchangedSince(file, during), "blocked-after-inner-end");
    Check(fills.UnchangedSince(file, fills.seq), "fill-clock-unchanged");
  }
  Check(!answers.UnchangedSince(file, before), "before-invalidated");
  Check(!answers.UnchangedSince(file, during), "during-invalidated");
  Check(answers.UnchangedSince(file, answers.seq), "fresh-after-end");
  Check(answers.touched.empty(), "no-per-file-history");
#ifdef VACUITY_ACCEPT
  Check(!answers.UnchangedSince(file, answers.seq), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answers.UnchangedSince(file, during), "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() { dcfs::Prove(); }
