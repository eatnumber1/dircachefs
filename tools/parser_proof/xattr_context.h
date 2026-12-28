// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A Context for the harnesses of the xattrs: nothing in it is made that dcfs's
// code under proof does not look at.
#ifndef TOOLS_PARSER_PROOF_XATTR_CONTEXT_H_
#define TOOLS_PARSER_PROOF_XATTR_CONTEXT_H_

#include <type_traits>

#include "absl/random/random.h"
#include "bedrock/sqlite.h"
#include "dcfs/context.h"
#include "dcfs/protocol_events.h"
#include "tools/parser_proof/cleared.h"

namespace dcfs {

// A T that is never constructed, for a reference that nothing looks behind, or
// never destroyed, for one whose destructor is no part of the proof.
template <typename T>
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  T value;
};

class XattrContext {
 public:
  XattrContext() {
    new (Cleared(ctx_.value)) Context{
        .db = db_.value, .mounts = mounts_.value, .rng = numbers_.value};
    ctx_.value.events = &events_;
    // The first call was made: its time is not asked for again.
    ctx_.value.request.first_backing_call = "first";
  }
  Context &get() { return ctx_.value; }

 private:
  Storage<sqlite3::Connection> db_;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts_;
  Storage<absl::BitGen> numbers_;
  ProtocolEvents events_;
  Storage<Context> ctx_;
};

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_XATTR_CONTEXT_H_
