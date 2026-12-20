// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/elf_interpreter.h"

#include <elf.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

absl::StatusOr<bool> HasInterpreter(std::string_view elf) {
  Elf64_Ehdr header;
  if (elf.size() < sizeof(header)) {
    return absl::InvalidArgumentError("shorter than an ELF header");
  }
  std::memcpy(&header, elf.data(), sizeof(header));
  if (std::memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 ||
      header.e_ident[EI_CLASS] != ELFCLASS64 ||
      header.e_phentsize != sizeof(Elf64_Phdr)) {
    return absl::InvalidArgumentError("not an ELF64 file");
  }
  // The table's size is at most 65535 * 56 bytes, so it cannot overflow; its
  // offset is the file's own claim, which is not trusted.
  uint64_t table = uint64_t{header.e_phnum} * sizeof(Elf64_Phdr);
  if (header.e_phoff > elf.size() || table > elf.size() - header.e_phoff) {
    return absl::InvalidArgumentError("program headers past the file's end");
  }
  for (size_t i = 0; i < header.e_phnum; ++i) {
    Elf64_Phdr program;
    std::memcpy(&program, elf.data() + header.e_phoff + (i * sizeof(program)),
                sizeof(program));
    if (program.p_type == PT_INTERP) return true;
  }
  return false;
}

}  // namespace dcfs
