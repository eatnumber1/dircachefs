// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The loops in our sources that wait by the clock or try again and again. They
// are found in the text, for the approval that such a loop may have is a
// comment.
#ifndef DCFS_TOOLS_REPO_SHAPE_WAITING_LOOPS_H_
#define DCFS_TOOLS_REPO_SHAPE_WAITING_LOOPS_H_

#include <string_view>
#include <vector>

namespace dcfs {

struct WaitingLoop {
  int first_line = 0;  // from 1
  int last_line = 0;
  // Its own body, without the loops in it, calls something named for sleep.
  bool sleeps = false;
  // Its header compares or steps something named for attempts.
  bool counts_attempts = false;
};

// Whether a word of `identifier` is attempt, retry or try: `kMaxRetries`, and
// not `entries`.
bool IsNamedForAttempts(std::string_view identifier);

// The loops of C++ that sleep or count attempts, by their first lines. `code`
// has no comments and no text in its strings (CodeOf). A name that has the word
// `Sleep` or `sleep` in it is taken for a function that sleeps.
std::vector<WaitingLoop> CxxWaitingLoops(std::string_view code);

// The same of Python, by its indentation.
std::vector<WaitingLoop> PythonWaitingLoops(std::string_view code);

// The same of shell. `text` is the script without its comments, for a header
// may have its variable in quotes.
std::vector<WaitingLoop> ShellWaitingLoops(std::string_view code,
                                           std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_WAITING_LOOPS_H_
