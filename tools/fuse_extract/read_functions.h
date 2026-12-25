// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The kernel's functions whose doing with user memory a person has read
// (user_memory_read.txt): what each does, where its source is, and, for each
// kernel, the digest of what was read. A body that is another asks to be read
// again (design: "The copy to the daemon").
#ifndef TOOLS_FUSE_EXTRACT_READ_FUNCTIONS_H_
#define TOOLS_FUSE_EXTRACT_READ_FUNCTIONS_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace dcfs {

struct ReadFunction {
  enum class Does {
    kOut,      // copies to user memory what its argument `bytes` leads to
    kIn,       // copies from user memory
    kPages,    // gives the pages of user memory: who uses them copies
    kNothing,  // none of these
    kCopier,   // of fs/fuse: copies between a copy state and argument `bytes`
    kInside,   // of fs/fuse: uses a copy state's pages, and copies nothing else
    kAmount,   // of fs/fuse: how much of a request it copies was read
    kRule      // holds what the daemon wrote to `words`
  };
  Does does = Does::kNothing;
  std::optional<unsigned> bytes = std::nullopt;
  std::string words = {};
  // The functions read for it, itself first.
  std::vector<std::string> sources = {};
};
using ReadFunctions = absl::btree_map<std::string, ReadFunction>;

// The text of each definition of the function or the macro `name` in `source`,
// one after the other, with
// one space for each run of white space; empty when there is none. A definition
// starts at a line that does not start with a space and ends at the first line
// that starts with `}`, as the kernel's style has it; a macro's is its
// `#define` and the lines that continue it.
std::string DefinitionsOf(std::string_view source, std::string_view name);

// The functions of `list` that `kernel` has, with what each does. `list` has a
// line for each function,
//   read NAME | DOES | FILE:FUNC FILE:FUNC | what it does, in words
// where DOES is `out N`, `in`, `pages`, `nothing`, `copier N`, `inside`,
// `amount` or `rule`, whose NAME is the rule's, and a line for each kernel,
// `KERNEL NAME DIGEST`, or `KERNEL NAME absent`. `file` gives the text of a
// file of the kernel's tree; `FILE:FUNC?` may be in none. Fails, with the line
// to write once it is read, for each function whose text has another digest
// than the list says, or none.
absl::StatusOr<ReadFunctions> ReadIn(
    std::string_view list, std::string_view kernel,
    absl::FunctionRef<absl::StatusOr<std::string>(const std::string &)> file);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_READ_FUNCTIONS_H_
