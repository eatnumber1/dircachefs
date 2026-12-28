// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The kernel's side of a request whose reply is a stub: nothing reaches it.
#include <bits/types/struct_iovec.h>

#include <span>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "fusewire/fuse_request.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_read_ghost.h"

namespace dcfs {
namespace {

class Unwritten final : public ReplySink {
 public:
  absl::Status Write(std::span<const struct iovec>) override {
    Check(false, "written");
    return absl::OkStatus();
  }
};

}  // namespace

ReplySink &NoSink() {
  static absl::NoDestructor<Unwritten> sink;
  return *sink;
}

}  // namespace dcfs
