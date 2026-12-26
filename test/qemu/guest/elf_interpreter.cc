// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/elf_interpreter.h"

#include <elf.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"

namespace dcfs {

absl::StatusOr<bool> HasInterpreter(std::string_view elf) {
  if (elf.size() < sizeof(Elf64_Ehdr)) {
    return absl::InvalidArgumentError("shorter than an ELF header");
  }
  std::span<const char> bytes(elf);
  Elf64_Ehdr header = Load<Elf64_Ehdr>(bytes);
  if (!std::ranges::equal(std::span(header.e_ident).first(SELFMAG),
                          std::string_view(ELFMAG)) ||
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
    Elf64_Phdr program = Load<Elf64_Phdr>(
        bytes.subspan(header.e_phoff + (i * sizeof(Elf64_Phdr))));
    if (program.p_type == PT_INTERP) return true;
  }
  return false;
}

}  // namespace dcfs
