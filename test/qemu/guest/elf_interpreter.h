// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether an ELF64 file is dynamically linked, by its program headers.
#ifndef TEST_QEMU_GUEST_ELF_INTERPRETER_H_
#define TEST_QEMU_GUEST_ELF_INTERPRETER_H_

#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// Whether the ELF64 (little-endian, of this host) file `elf` names a program
// interpreter (a PT_INTERP program header): a dynamically linked program
// does, a fully static one does not. InvalidArgument if `elf` is shorter than
// an ELF header, is no ELF64 file, or has program headers that do not lie
// inside it.
absl::StatusOr<bool> HasInterpreter(std::string_view elf);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_ELF_INTERPRETER_H_
