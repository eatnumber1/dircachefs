// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_CAPABILITIES_H_
#define DCFS_TESTONLY_CAPABILITIES_H_

#include "dcfs/capability_set.h"

namespace dcfs::testonly {

// `set` without capability `cap`: what a test that drops one capability
// hands to capset.
inline CapabilitySet Without(CapabilitySet set, int cap) {
  set.Remove(cap);
  return set;
}

}  // namespace dcfs::testonly

#endif  // DCFS_TESTONLY_CAPABILITIES_H_
