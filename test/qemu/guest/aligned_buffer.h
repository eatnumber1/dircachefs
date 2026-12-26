// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A page-aligned buffer for the guest tests that read and write a disk with
// O_DIRECT.
#ifndef TEST_QEMU_GUEST_ALIGNED_BUFFER_H_
#define TEST_QEMU_GUEST_ALIGNED_BUFFER_H_

#include <cstddef>
#include <cstdlib>
#include <memory>

namespace dcfs {

// The x86-64 page size: arch/Kconfig:PAGE_SHIFT is 12 for 4 KiB pages
// (arch/Kconfig:HAVE_PAGE_SIZE_4KB, which arch/x86/Kconfig:X86 selects,
// Linux v7.3-rc7); a multiple of every logical block size the test disks
// have.
inline constexpr size_t kPage = 4096;

// A page-aligned buffer holding a recognisable pattern, for O_DIRECT.
using AlignedBuffer = std::unique_ptr<char[], decltype(&std::free)>;

// A `size`-byte AlignedBuffer of the letters a to z, repeated.
AlignedBuffer MakeAlignedBuffer(size_t size);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_ALIGNED_BUFFER_H_
