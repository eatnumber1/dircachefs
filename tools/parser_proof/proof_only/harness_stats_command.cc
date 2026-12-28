// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// `dcfs stats` as a process (dcfs/stats.cc, as it is), for crux-llvm, over
// calls that may each fail.
//
// Proved, for a mount point with and without --format=prometheus, and for words
// that are no use of it:
// - it exits with 0 exactly if it could ask the mount and all of the text went
//   to standard output, and with 1 otherwise;
// - what it prints is the text asked for, once, of the answer of that mount,
// and
//   nothing if there is none;
// - it asks nothing if the words are wrong, and closes what it opened.
//
// Not covered: what it says on standard error, and what it does with a write
// that fails other than by the stream's error, which fflush(3) or ferror(3)
// gives.

#include <array>
#include <cstddef>
#include <span>
#include <string>

#include "dcfs/stats.h"
#include "tools/parser_proof/command_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

void Prove(size_t words) {
  g_command = {};
  std::array<std::string, 2> all = {"/m", "--format=prometheus"};
  int status = StatsMain(std::span<const std::string>(all).first(words));
  Check(status == 0 || status == 1, "another-status");
  if (words == 0) {
    Check(status == 1 && !g_command.failed && !g_command.answered,
          "asks-for-no-mount");
    return;
  }
  Check((status == 0) == !g_command.failed, "status");
  Check(g_command.printed == (g_command.answered ? 1 : 0), "printed-once");
  if (g_command.answered) {
    Check(g_command.prometheus == (words == 2), "another-format");
  }
  Check(!g_command.open, "left-open");
#ifdef VACUITY_ACCEPT
  Check(status != 0, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(status == 0, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove(0);
  dcfs::Prove(1);
  dcfs::Prove(2);
  return 0;
}
