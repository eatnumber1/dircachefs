// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a time-travel=ext target with a power cut (row F1540, b2) and its
// guest test share: the guest's word for "the cut may come now", and the
// kernel word that tells the boot after the cut from the cut boot. uml_runner
// and UmlVerdict read them; a guest test prints the first (ArmCut,
// guest/cut_arm.h) and reads the second.
#ifndef TEST_QEMU_CUT_BOOT_H_
#define TEST_QEMU_CUT_BOOT_H_

#include <string_view>

namespace dcfs {

// The console line a guest test prints when it reaches the request the cut
// is scheduled at: a cut boot whose console has no such line before the
// dead-link panic was cut too early (UmlVerdict::CutFailureReason).
inline constexpr std::string_view kUmlCutArmedMarker = "DCFS-CUT-ARMED";

// What a UML guest's kernel panics with when the time-travel socket reads
// end of file, as at a cut (arch/um/kernel/time.c:time_travel_handle_message,
// Linux v6.18: `panic("time-travel external link is broken\n")`). Pinned on
// the UML kernel by time_travel_cut_test_uml, whose cut boot passes only if
// this is its first kernel failure (UmlVerdict::CutFailureReason).
inline constexpr std::string_view kUmlDeadLinkPanic =
    "time-travel external link is broken";

// The kernel command line word of a boot that starts from a cut boot's
// images (uml_runner).
inline constexpr std::string_view kUmlAfterCutWord = "dcfs_after_cut";

}  // namespace dcfs

#endif  // TEST_QEMU_CUT_BOOT_H_
