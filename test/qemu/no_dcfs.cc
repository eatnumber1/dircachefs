// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The /bin/dcfs of :initramfs_no_dcfs, the guest image of a test that runs
// on the backing file system alone. Such a test's verdict does not depend on
// dcfs, so its image must not either: with this in dcfs's place, a change to
// dcfs leaves the image as it was and Bazel serves the test from its cache.
// A guest that runs it by mistake gets a failure that says why.

#include <cstdio>

// chosen: 127 is the status a POSIX shell gives a command it cannot find, the
// status a guest script would see from a missing dcfs.
constexpr int kMissingCommandStatus = 127;

int main() {
  // puts to stderr; nothing here can fail in a way worth reporting.
  (void)std::fputs("no dcfs in this image (:initramfs_no_dcfs)\n", stderr);
  return kMissingCommandStatus;
}
