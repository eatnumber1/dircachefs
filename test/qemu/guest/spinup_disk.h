// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The disk a spin-up ratchet scenario counts the requests of
// (guest/spinup_ratchet_test.cc, guest/spinup_ratchet_nfs_test.cc): mounted by
// the test, quiesced to a known state at the start and the end of a window,
// its counters read from /sys/block/<disk>/stat, and the cost of a
// quiescence, of a flush of its buffers and of an unmount (the controls)
// measured on it, so that a window's counts are over what a quiet filesystem
// costs anyway. The header of guest/spinup_ratchet_test.cc says why each step
// is there.
#ifndef TEST_QEMU_GUEST_SPINUP_DISK_H_
#define TEST_QEMU_GUEST_SPINUP_DISK_H_

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/guest/spinup_ratchet_judge.h"

namespace dcfs {

class BackingDisk {
 public:
  // The filesystem `device` holds, mounted at `dir` with `atime` (relatime,
  // noatime or lazytime).
  BackingDisk(std::string fs, std::string atime, std::string device,
              std::string dir)
      : fs_(std::move(fs)),
        atime_(std::move(atime)),
        device_(std::move(device)),
        dir_(std::move(dir)) {}

  // Finds the disk's kernel name from its device node.
  absl::Status Open();
  // Mounts it with no timer or thread of its own that would act in a window,
  // and refuses a discard option.
  absl::Status Mount();
  // What a system shutdown does to it.
  absl::Status Unmount();
  // Mounts it again and settles what the mount itself leaves to do.
  absl::Status Remount();

  absl::StatusOr<Seen> Read();
  absl::Status FlushBuffers();
  // The flush at a window's start, which must cost what it costs a clean disk.
  absl::Status FlushBuffersAtStart();
  absl::Status Quiesce();
  // A window's start quiescence, and the closing one, whose repeat must cost
  // exactly the control.
  absl::Status StartQuiesce();
  absl::Status CheckClean();
  // What a quiescence, a flush and an unmount of the clean disk cost, each
  // measured twice.
  absl::Status MeasureControls();

  // A window's counts over the controls.
  Observed Count(std::string_view name, Kind kind, End end, const Seen &seen,
                 std::string costs) const;

  // That the disk is clean after a window that ends in no sync left it so,
  // and that the next window starts so.
  void ExpectClean(bool clean) { expect_clean_ = clean; }

  const std::string &Fs() const { return fs_; }
  const std::string &Atime() const { return atime_; }
  const std::string &Device() const { return device_; }
  const std::string &Name() const { return name_; }
  const std::string &Dir() const { return dir_; }
  bool Mounted() const { return mounted_; }

 private:
  std::string fs_;
  std::string atime_;
  std::string device_;  // the disk's node (/dev/vdc)
  std::string dir_;     // where it is mounted
  std::string name_;    // its kernel name (vdc, ubdc)
  bool mounted_ = false;
  // Whether the last window's end left the disk clean, so that the next
  // window's start quiescence must cost what a control does.
  bool expect_clean_ = false;
  Seen sync_control_;
  Seen flush_control_;
  Seen unmount_control_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SPINUP_DISK_H_
