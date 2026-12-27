// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The removals that a guest test cuts short in the daemon, and what is seen of
// their objects: for cut_removal_test (the daemon dies) and
// removal_power_loss_test (the machine does).
#ifndef TEST_QEMU_GUEST_CUT_REMOVAL_H_
#define TEST_QEMU_GUEST_CUT_REMOVAL_H_

#include <fcntl.h>

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/file_handle.h"
#include "test/qemu/guest/attached_strace.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

// A change that takes a name from an object: an unlink or rmdir, or a rename
// over it.
struct Removal {
  std::string_view what;
  std::string_view name;
  int flags = 0;                   // unlinkat(2)'s.
  std::string_view replaced = {};  // What `name` is renamed over, if a rename.
  bool goes = true;                // Whether that was the object's last name.

  absl::Status Run(std::string_view dir) const;
};

inline constexpr std::array<Removal, 4> kRemovals = {
    {{.what = "unlink of a file's only name", .name = "gone"},
     {.what = "unlink of one of two names", .name = "one", .goes = false},
     {.what = "rename over a file", .name = "new", .replaced = "old"},
     {.what = "rmdir", .name = "dir", .flags = AT_REMOVEDIR}}};

// The files of MakeTree's directory, which has a directory "dir" too. "one" and
// "two" are the same.
inline constexpr std::array<std::string_view, 6> kFiles = {
    "gone", "one", "two", "old", "new", "kept"};

absl::Status MakeTree(const std::string &dir);

using Handles = absl::btree_map<std::string, FileHandle>;

// The handles of the objects of MakeTree's `dir`, by name.
absl::StatusOr<Handles> HandlesOf(const std::string &dir);

// What a descriptor of a file or directory gives: its type, link count, size
// and data; the errno of what fails.
std::string Seen(const absl::StatusOr<FileDescriptor> &fd);

// What the filesystem mounted at `root` shows of `dir`: each of `handles`,
// opened, the tree and the directory's link count.
absl::StatusOr<std::vector<std::string>> LookAt(const std::string &root,
                                                const std::string &dir,
                                                const Handles &handles);

// A daemon held between a removal's syscall, which has changed the backing, and
// its phase 3. strace holds it at the end of the syscall (delay_exit), and an
// event of the backing's directory says that the change is there; so this rests
// on no time.
class HeldRemoval {
 public:
  // Runs `removal` in `dir` of the mount `dcfs`, which is `backing_dir` on the
  // backing.
  static absl::StatusOr<HeldRemoval> Start(const DaemonMount &dcfs,
                                           const Removal &removal,
                                           const std::string &dir,
                                           const std::string &backing_dir);

  // Kills the daemon where it is held (DaemonMount::Crash).
  absl::Status Crash(DaemonMount &dcfs);

 private:
  HeldRemoval() = default;
  std::optional<AttachedStrace> strace_;
  std::unique_ptr<Background> absl_nullable program_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_CUT_REMOVAL_H_
