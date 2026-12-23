// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/backing_fixture.h"

#include <string_view>

#include "absl/types/source_location.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/files.h"

namespace dcfs {

// Out of line, so that each vtable is emitted here alone (-Wweak-vtables).
void BackingCallNames::BackingCall(Context & /*ctx*/, std::string_view what,
                                   absl::SourceLocation /*site*/) {
  names.emplace_back(what);
}

void BackingTest::TearDown() {
  Unlock();
  if (!source_.empty()) RemoveAll(source_);
}

}  // namespace dcfs
