// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The decisions of uml_runner.cc that need no UML: the verdict of a guest's
// console (as test/qemu/scripts/run-qemu.sh --unit reads its serial log), the
// refusals of a run, and the parsing of a disk-spec. Separate from the runner
// so that a host test (uml_verdict_test.cc) feeds them canned logs.
#ifndef TEST_QEMU_UML_VERDICT_H_
#define TEST_QEMU_UML_VERDICT_H_

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "test/qemu/uml_boot_marker.h"

namespace dcfs::uml {

// run-qemu.sh's disk-spec: <device>:<fstype>:<size>[:<mkfs options>].
struct Disk {
  char letter;
  std::string fstype;
  std::uint64_t bytes;
  std::vector<std::string> mkfs_options;
};

// "320M" as bytes: a number with an optional K, M or G of 1024 (truncate's).
std::optional<std::uint64_t> ParseSize(std::string_view text);

// Fills `disk`; on a bad spec returns false and says why in `error`.
bool ParseDisk(std::string_view spec, Disk *disk, std::string *error);

// "" when the rows of test_needs.txt for `label` name only needs that
// uml_provides.txt lists (a test with no row needs nothing special), else why
// not. Both are the files' contents.
std::string NeedsRefusal(std::string_view label, std::string_view needs_text,
                         std::string_view provides_text);

// "" when none of the environment knobs that run-qemu.sh turns into guest
// behaviour (DCFS_NOISY, DCFS_SEED, DCFS_FORCE_CPUS, DCFS_MEM,
// DCFS_WALFRAMES) is set, else the one that is: this runner does not honour
// them, and a noisy run must not silently run quiet. `get` is getenv.
std::string UnsupportedKnob(
    const std::function<std::optional<std::string>(std::string_view)> &get);

// What the guest's console showed, as run-qemu.sh reads the serial log.
class Verdict {
 public:
  void Feed(std::string_view line);

  // Whether /init ran a second time: the guest restarted itself.
  bool Rebooted() const { return boots_ > 1; }

  // "" for a pass, else why not. The checks and their order are run-qemu.sh's
  // after the guest ends (lines 1272-1404): out of memory, the MEM line (or a
  // failed unpack), a kernel failure, a violated invariant, then the last
  // DCFS-TEST-EXIT= line; a guest restart comes first, and how UML ended
  // (`wait_status`, from waitpid) before the exit line.
  std::string FailureReason(int wait_status) const;

 private:
  std::string last_exit_, first_failure_, oom_, invariant_;
  int boots_ = 0;
  bool saw_mem_ = false;
  bool initramfs_failed_ = false;
};

}  // namespace dcfs::uml

#endif  // TEST_QEMU_UML_VERDICT_H_
