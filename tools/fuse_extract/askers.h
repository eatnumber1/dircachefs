// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// For what a function of fs/fuse runs: which requests, or which entry of the
// kernel's, so that a rule it holds an answer to says whose answer that is
// (replies.h).
#ifndef TOOLS_FUSE_EXTRACT_ASKERS_H_
#define TOOLS_FUSE_EXTRACT_ASKERS_H_

#include <span>
#include <string>
#include <string_view>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "tools/fuse_extract/opcodes.h"
#include "tools/fuse_extract/program.h"

namespace dcfs {

class Askers {
 public:
  // `requests` are the rows of the requests the kernel makes (analysis.h),
  // `opcodes` the names of its opcodes.
  Askers(const FuseProgram &program, std::span<const std::string> requests,
         std::span<const Opcode> opcodes);

  // What `where`, a FILE:FUNC, runs for: the opcodes of the requests it makes
  // itself. Where it makes none, whatever may bring it an answer: the opcodes
  // of the requests that the functions it calls make, and the same of each
  // function that calls it, and so on up to the first that makes one itself;
  // the notifications it is the case of on the way (`FUSE_NOTIFY_X`), and the
  // entries it is in tables of functions (`fuse_dev_operations.write_iter`).
  // Too many rather than too few: a reader takes a rule for no concern of its
  // own only where none of these is. `?` where nobody in fs/fuse calls a
  // function on the way, or a request's opcode is not known.
  absl::btree_set<std::string> For(const std::string &where) const;

 private:
  using Names = absl::btree_map<std::string, absl::btree_set<std::string>>;

  void AddRequest(std::string_view row,
                  const absl::btree_map<int64_t, std::string> &names);
  // Adds the opcodes of the requests `where` makes itself.
  void AddOwn(const std::string &where,
              absl::btree_set<std::string> &found) const;
  // Adds the entries `where` is, and says whether it is one.
  bool AddEntries(const std::string &where,
                  absl::btree_set<std::string> &found) const;
  // Adds the opcodes of the requests that the functions `where` calls make.
  void AddOfCallees(const std::string &where,
                    absl::btree_set<std::string> &found) const;
  // Adds what `where`, which makes no request, runs for.
  void AddCallers(const std::string &where,
                  absl::btree_set<std::string> &found) const;
  void AddCalls(const FuseFunction &f, const FuseProgram &program);
  void AddTables(const FuseProgram &program);

  Names requests_;  // the opcodes of the requests a function makes
  Names calls_;     // the functions it names, to call or to have called
  Names callers_;   // those that name it, but for a notification
  Names entries_;   // the notifications and the entries of tables it is
};

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_ASKERS_H_
