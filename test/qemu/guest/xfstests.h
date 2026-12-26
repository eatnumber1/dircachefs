// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_XFSTESTS_H_
#define TEST_QEMU_GUEST_XFSTESTS_H_

// Runs xfstests (github.com/kdave/xfstests) on any file system that mount(8)
// can mount. The suite, bash and the programs it calls are in an image of their
// own (//test/qemu:xfstests_rootfs), which a guest test attaches as its
// `rootfs`, mounts and enters with chroot(8). xfstests_lists.h says which tests
// to run and judges what they did.
//
// xfstests mounts and unmounts the file system by itself, many times in a test:
// `mount -t TYPE SOURCE DIRECTORY`. For a FUSE file system the image must hold
// its helper, /sbin/mount.TYPE, which returns when the mount is served.

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/guest/xfstests_lists.h"

namespace dcfs {

// What xfstests mounts, and where, as seen in the image. The source of a FUSE
// file system may be any name, with the rest in the mount options that the
// caller adds to local.config (TEST_FS_MOUNT_OPTS, MOUNT_OPTIONS). A source
// that is a directory must not be the root of a mount itself: xfstests unmounts
// by the source's name too.
struct XfstestsMount {
  std::string source;
  std::string directory;
};

struct XfstestsConfig {
  // The type mount(8) is given: "ext4", or "fuse.NAME".
  std::string type;
  // One file system lives as long as the run, the other is made anew by a test.
  XfstestsMount test;
  XfstestsMount scratch;
};

// The text of xfstests' local.config, which the caller writes at
// /xfstests/local.config in the image before a run.
std::string XfstestsLocalConfig(const XfstestsConfig &config);

// chosen: a start of `check` costs as much as most tests that do not run, and
// an interrupted one costs the retries.
inline constexpr size_t kXfstestsBatch = 10;

struct XfstestsSuite {
  // /xfstests of the image, as seen by this process.
  std::string directory;
  // The command that starts xfstests' `check`, to which the tests' names are
  // appended.
  std::vector<std::string> check;
  // The directory of the scratch mount, as seen by this process. Whatever is
  // still mounted there is unmounted before each `check`. Empty: nothing is.
  std::string scratch = {};
  // How many tests one `check` is given.
  size_t batch = kXfstestsBatch;
  // Called with the name of each test when `check` has printed its result, for
  // a caller that counts what each test cost. Empty: nobody is told.
  absl::AnyInvocable<void(std::string_view id) const> ended = {};
};

// The suite in the image mounted at `root`, entered with chroot(8). `check`
// has an IPC namespace of its own: generic/478 looks its semaphore up by a text
// that also matches one of the guest's.
XfstestsSuite XfstestsInImage(const std::string &root,
                              const XfstestsConfig &config);

// Runs `ids` and returns the result of each, in the order they ran. What
// `check` prints is printed as it comes: it names a test when it starts it, so
// the last name in the log of a guest that was stopped is the test that hung.
//
// `new_scratch` is called before each `check`, to leave an empty file system or
// directory at the scratch mount's source: xfstests cannot make one of a type
// it does not know, and only deletes the files. A test that `check` was
// interrupted before or in is run again alone.
absl::StatusOr<std::vector<XfstestsResult>> RunXfstests(
    const XfstestsSuite &suite, std::span<const std::string> ids,
    absl::FunctionRef<absl::Status()> new_scratch);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_XFSTESTS_H_
