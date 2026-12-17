// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_UML_BOOT_MARKER_H_
#define TEST_QEMU_UML_BOOT_MARKER_H_

#include <string_view>

namespace dcfs {

// The line uml_guest prints as /init on each boot. A kernel that restarts
// itself (a panic with panic=-1, a reboot) runs /init again on the same
// console and disks; QEMU's -no-reboot ends that run without an exit line.
inline constexpr std::string_view kUmlBootMarker = "UML-GUEST-INIT";

}  // namespace dcfs

#endif  // TEST_QEMU_UML_BOOT_MARKER_H_
