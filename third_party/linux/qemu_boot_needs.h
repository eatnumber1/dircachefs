// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What qemu_boot_test.cc makes of the guest's QEMU-BOOT-NEED lines
// (qemu_boot_init.cc, kNeedChecks): each must say `works`, and the needs they
// name must be the needs the kernel provides (qemu/provides.txt) less the
// exempt ones, so that a provided need with neither a runtime check nor an
// exemption fails, and so does a check of a need that is not expected.
#ifndef THIRD_PARTY_LINUX_QEMU_BOOT_NEEDS_H_
#define THIRD_PARTY_LINUX_QEMU_BOOT_NEEDS_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs::linux_boot {

// The problems of `output`, the guest's console, against `provides`, the text
// of the files of `need | why` rows that the kernel provides (blank lines and
// lines that start with `#` are skipped), and `exempt`, the needs (as the
// rows spell them) that the guest has no runtime check for. Empty when the
// checks are the provided needs less the exempt ones and each works.
std::vector<std::string> NeedProblems(std::string_view output,
                                      std::string_view provides,
                                      std::span<const std::string_view> exempt);

}  // namespace dcfs::linux_boot

#endif  // THIRD_PARTY_LINUX_QEMU_BOOT_NEEDS_H_
