// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// HasInterpreter (elf_interpreter.h) on ELF files made here: one program
// header of the given type, and the three headers it refuses.
#include "test/qemu/guest/elf_interpreter.h"

#include <elf.h>

#include <cstdint>
#include <cstring>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// An ELF64 file of one program header, of type `type`, right after the ELF
// header.
std::string ElfWith(uint32_t type) {
  Elf64_Ehdr header = {};
  std::memcpy(header.e_ident, ELFMAG, SELFMAG);
  header.e_ident[EI_CLASS] = ELFCLASS64;
  header.e_phentsize = sizeof(Elf64_Phdr);
  header.e_phnum = 1;
  header.e_phoff = sizeof(header);
  Elf64_Phdr program = {};
  program.p_type = type;
  std::string file(sizeof(header) + sizeof(program), '\0');
  std::memcpy(file.data(), &header, sizeof(header));
  std::memcpy(file.data() + sizeof(header), &program, sizeof(program));
  return file;
}

void SetPhoff(std::string &file, uint64_t phoff) {
  Elf64_Ehdr header;
  std::memcpy(&header, file.data(), sizeof(header));
  header.e_phoff = phoff;
  std::memcpy(file.data(), &header, sizeof(header));
}

TEST(HasInterpreterTest, ThePtInterpHeaderMakesAProgramDynamic) {
  EXPECT_THAT(HasInterpreter(ElfWith(PT_INTERP)), IsOkAndHolds(true));
}

TEST(HasInterpreterTest, AProgramWithoutOneIsStatic) {
  EXPECT_THAT(HasInterpreter(ElfWith(PT_LOAD)), IsOkAndHolds(false));
}

TEST(HasInterpreterTest, AFileShorterThanAnElfHeaderIsRefused) {
  EXPECT_THAT(HasInterpreter("\177ELF"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("shorter than an ELF header")));
}

TEST(HasInterpreterTest, ANonElfFileIsRefused) {
  std::string file = ElfWith(PT_INTERP);
  file[0] = 'X';
  EXPECT_THAT(HasInterpreter(file), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("not an ELF64 file")));
}

TEST(HasInterpreterTest, AnElf32HeaderIsRefused) {
  std::string file = ElfWith(PT_INTERP);
  file[EI_CLASS] = ELFCLASS32;
  EXPECT_THAT(HasInterpreter(file), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("not an ELF64 file")));
}

TEST(HasInterpreterTest, ProgramHeadersPastTheEndAreRefused) {
  std::string file = ElfWith(PT_INTERP);
  SetPhoff(file, file.size());
  EXPECT_THAT(HasInterpreter(file), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("past the file's end")));
}

// An offset so large that adding the table's size to it wraps around.
TEST(HasInterpreterTest, AnOffsetThatWrapsAroundIsRefused) {
  std::string file = ElfWith(PT_INTERP);
  SetPhoff(file, UINT64_MAX - 1);
  EXPECT_THAT(HasInterpreter(file), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("past the file's end")));
}

}  // namespace
}  // namespace dcfs
