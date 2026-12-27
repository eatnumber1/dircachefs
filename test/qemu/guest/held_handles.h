// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_HELD_HANDLES_H_
#define TEST_QEMU_GUEST_HELD_HANDLES_H_

// File handles taken before a crash or a power cut and opened after it. The
// kernel keeps such a handle for an NFS client. dcfs must open it to the same
// object or fail with ESTALE, and never answer for an object that is gone,
// which no walk by names would show.

#include <sys/types.h>

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "test/qemu/guest/exported_handle.h"

namespace dcfs {

struct ObjectIdentity {
  ino_t ino = 0;
  mode_t type = 0;  // S_IFMT's bits of the mode

  friend bool operator==(const ObjectIdentity &,
                         const ObjectIdentity &) = default;
};

// An object's handle, and the object that it opened when it was taken.
struct HandleOfObject {
  ExportedHandle handle;
  ObjectIdentity object;
};

struct HeldHandle {
  std::string path;
  HandleOfObject served;   // through dcfs
  HandleOfObject backing;  // the backing filesystem's of the same path
};

// The handles of `directory` and of everything below it, a path below both
// mount points.
absl::StatusOr<std::vector<HeldHandle>> TakeHandles(
    const std::string &served_mount, const std::string &backing_mount,
    std::string_view directory);

// Opens each handle again and says what is wrong, one line each. All are open
// before any is judged. Call it before anything walks the tree.
absl::StatusOr<std::vector<std::string>> HandleProblems(
    const std::string &served_mount, const std::string &backing_mount,
    std::span<const HeldHandle> held);

// What is wrong with the objects that the two handles of `held` open now, or ""
// if nothing is. A handle of the backing filesystem carries the generation, so
// it does not open a new object that has the old one's inode number.
std::string HandleProblem(const HeldHandle &held,
                          const absl::StatusOr<ObjectIdentity> &served_now,
                          const absl::StatusOr<ObjectIdentity> &backing_now);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_HELD_HANDLES_H_
