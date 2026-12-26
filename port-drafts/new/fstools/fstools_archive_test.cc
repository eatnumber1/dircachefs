// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/fstools_archive.h"

#include <elf.h>

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/cpio_newc.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr std::string_view kLibraries = "usr/lib/x86_64-linux-gnu";

template <typename T>
void Append(std::string &file, const T &value) {
  size_t at = file.size();
  file.resize(at + sizeof(T));
  Store(std::span<char>(file).subspan(at), value);
}

// The least ELF64 file whose dynamic section needs `libraries`: the header,
// the section, its strings and the section headers.
std::string Elf(const std::vector<std::string> &libraries) {
  std::string strings(1, '\0');
  std::string dynamic;
  // An entry that names no library.
  Append(dynamic, Elf64_Dyn{.d_tag = DT_STRSZ, .d_un = {.d_val = 1}});
  for (const std::string &library : libraries) {
    Append(dynamic,
           Elf64_Dyn{.d_tag = DT_NEEDED, .d_un = {.d_val = strings.size()}});
    absl::StrAppend(&strings, library, std::string_view("\0", 1));
  }
  Elf64_Ehdr header = {};
  std::ranges::copy(std::string_view(ELFMAG), header.e_ident);
  header.e_ident[EI_CLASS] = ELFCLASS64;
  header.e_shoff = sizeof(header) + dynamic.size() + strings.size();
  header.e_shentsize = sizeof(Elf64_Shdr);
  header.e_shnum = 3;
  Elf64_Shdr dynamic_section = {};
  dynamic_section.sh_type = SHT_DYNAMIC;
  dynamic_section.sh_offset = sizeof(header);
  dynamic_section.sh_size = dynamic.size();
  dynamic_section.sh_link = 2;
  Elf64_Shdr string_section = {};
  string_section.sh_type = SHT_STRTAB;
  string_section.sh_offset = sizeof(header) + dynamic.size();
  string_section.sh_size = strings.size();
  std::string file;
  Append(file, header);
  absl::StrAppend(&file, dynamic, strings);
  Append(file, Elf64_Shdr{});
  Append(file, dynamic_section);
  Append(file, string_section);
  return file;
}

TEST(NeededLibrariesTest, AreThoseOfTheDynamicSection) {
  EXPECT_THAT(NeededLibraries(Elf({"liba.so.1", "libb.so.2"})),
              IsOkAndHolds(ElementsAre("liba.so.1", "libb.so.2")));
  EXPECT_THAT(NeededLibraries(Elf({})), IsOkAndHolds(IsEmpty()));
}

TEST(NeededLibrariesTest, AFileThatIsNoElf64HasNone) {
  EXPECT_THAT(NeededLibraries("#!/bin/sh"), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(NeededLibraries(std::string(sizeof(Elf64_Ehdr), 'a')),
              IsOkAndHolds(IsEmpty()));
  std::string other = Elf({"liba.so.1"});
  other[EI_CLASS] = ELFCLASS32;
  EXPECT_THAT(NeededLibraries(other), IsOkAndHolds(IsEmpty()));
}

TEST(NeededLibrariesTest, ATableOutsideTheFileIsAnError) {
  const std::string file = Elf({"liba.so.1"});
  auto header = Load<Elf64_Ehdr>(file);

  EXPECT_THAT(NeededLibraries(std::string_view(file).substr(
                  0, file.size() - sizeof(Elf64_Shdr))),
              StatusIs(absl::StatusCode::kInvalidArgument));

  std::string changed = file;
  Elf64_Ehdr no_sections = header;
  no_sections.e_shoff = file.size() + 1;
  Store(std::span<char>(changed), no_sections);
  EXPECT_THAT(NeededLibraries(changed),
              StatusIs(absl::StatusCode::kInvalidArgument));

  changed = file;
  size_t dynamic_at = header.e_shoff + sizeof(Elf64_Shdr);
  auto dynamic =
      Load<Elf64_Shdr>(std::span<const char>(file).subspan(dynamic_at));
  dynamic.sh_offset = file.size();
  Store(std::span<char>(changed).subspan(dynamic_at), dynamic);
  EXPECT_THAT(NeededLibraries(changed),
              StatusIs(absl::StatusCode::kInvalidArgument));

  changed = file;
  size_t strings_at = dynamic_at + sizeof(Elf64_Shdr);
  auto strings =
      Load<Elf64_Shdr>(std::span<const char>(file).subspan(strings_at));
  strings.sh_offset = file.size();
  Store(std::span<char>(changed).subspan(strings_at), strings);
  EXPECT_THAT(NeededLibraries(changed),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("name past the file's end")));
}

class FstoolsArchiveTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, ScriptNewDirectory("tree"));
    const std::vector<std::pair<std::string, std::string>> files = {
        {"usr/sbin/mke2fs", Elf({"libext2fs.so.2", "libc.so.6"})},
        {"usr/sbin/mkfs.xfs", Elf({"libc.so.6"})},
        {"usr/sbin/mkfs.btrfs", Elf({"libz.so.1", "libc.so.6"})},
        {"usr/sbin/e2fsck", "not wanted"},
        {InLibraries("ld-linux-x86-64.so.2"), "loader"},
        {InLibraries("libc.so.6"), Elf({})},
        {"usr/lib/libz.so.1", Elf({"libc.so.6"})},
        {InLibraries("libext2fs.so.2"), Elf({"libcom_err.so.2"})},
        {InLibraries("libcom_err.so.2"), Elf({})},
        {InLibraries("libunused.so.1"), Elf({})},
        {"mke2fs.conf", "[defaults]\n"}};
    for (const auto &[path, contents] : files) {
      ASSERT_THAT(ScriptWriteFile(InTree(path), contents), IsOk());
    }
  }

  static std::string InLibraries(std::string_view name) {
    return absl::StrCat(kLibraries, "/", name);
  }
  std::string InTree(std::string_view path) const {
    return absl::StrCat(root_, "/", path);
  }

  std::string root_;
};

TEST_F(FstoolsArchiveTest, HoldsTheToolsWhatTheyNeedAndTheProfile) {
  constexpr unsigned kDirectory = 040755;
  constexpr unsigned kExecutable = 0100755;
  constexpr unsigned kReadable = 0100644;
  std::string expected;
  auto directory = [&](std::string_view path) {
    CpioAddEntry(&expected, path, kDirectory, "");
  };
  auto program = [&](std::string_view path, std::string_view contents) {
    CpioAddEntry(&expected, absl::StrCat("opt/fstools/", path), kExecutable,
                 contents);
  };
  directory("opt");
  directory("opt/fstools");
  directory("opt/fstools/usr");
  directory("opt/fstools/usr/sbin");
  program("usr/sbin/mke2fs", Elf({"libext2fs.so.2", "libc.so.6"}));
  program("usr/sbin/mkfs.xfs", Elf({"libc.so.6"}));
  program("usr/sbin/mkfs.btrfs", Elf({"libz.so.1", "libc.so.6"}));
  directory("opt/fstools/usr/lib");
  directory("opt/fstools/usr/lib/x86_64-linux-gnu");
  program(InLibraries("libc.so.6"), Elf({}));
  program("usr/lib/libz.so.1", Elf({"libc.so.6"}));
  program(InLibraries("libext2fs.so.2"), Elf({"libcom_err.so.2"}));
  program(InLibraries("libcom_err.so.2"), Elf({}));
  program(InLibraries("ld-linux-x86-64.so.2"), "loader");
  directory("opt/fstools/etc");
  CpioAddEntry(&expected, "opt/fstools/etc/mke2fs.conf", kReadable,
               "[defaults]\n");
  CpioAddTrailer(&expected);

  ASSERT_OK_AND_ASSIGN(std::string archive,
                       FstoolsArchive(root_, InTree("mke2fs.conf")));
  // Not EXPECT_EQ, which would print both.
  EXPECT_TRUE(archive == expected);

  std::string out = InTree("out.cpio");
  EXPECT_THAT(RunScript(ScriptPathFromEnv("MKFSTOOLS"),
                        {root_, InTree("mke2fs.conf"), out}),
              IsOkAndHolds(FieldsAre(0, "")));
  ASSERT_OK_AND_ASSIGN(std::string written, ScriptReadFile(out));
  EXPECT_TRUE(written == expected);
}

TEST_F(FstoolsArchiveTest, AMissingToolIsAnError) {
  ASSERT_THAT(syscalls::unlink(InTree("usr/sbin/mkfs.xfs")), IsOk());
  EXPECT_THAT(
      FstoolsArchive(root_, InTree("mke2fs.conf")),
      StatusIs(absl::StatusCode::kNotFound, HasSubstr("usr/sbin/mkfs.xfs")));
}

TEST_F(FstoolsArchiveTest, AMissingLibraryIsNamedWithTheFileThatNeedsIt) {
  ASSERT_THAT(syscalls::unlink(InTree(InLibraries("libcom_err.so.2"))),
              IsOk());
  EXPECT_THAT(FstoolsArchive(root_, InTree("mke2fs.conf")),
              StatusIs(absl::StatusCode::kNotFound,
                       HasSubstr("libext2fs.so.2 needs libcom_err.so.2")));
}

TEST_F(FstoolsArchiveTest, ALibraryThatCannotBeReadIsAnError) {
  EXPECT_THAT(ScriptWriteFile(InTree(InLibraries("libbad.so.1/file")), ""),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(InTree("usr/sbin/mkfs.xfs"),
                              Elf({"libbad.so.1"})),
              IsOk());
  EXPECT_THAT(FstoolsArchive(root_, InTree("mke2fs.conf")), Not(IsOk()));
}

TEST_F(FstoolsArchiveTest, ABrokenToolIsNamed) {
  std::string broken = Elf({"libc.so.6"});
  broken.resize(broken.size() - 1);
  ASSERT_THAT(ScriptWriteFile(InTree("usr/sbin/mkfs.xfs"), broken), IsOk());
  EXPECT_THAT(
      FstoolsArchive(root_, InTree("mke2fs.conf")),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("mkfs.xfs")));
}

TEST_F(FstoolsArchiveTest, TheProgramSaysWhatIsWrong) {
  std::string program = ScriptPathFromEnv("MKFSTOOLS");
  EXPECT_THAT(RunScript(program, {}),
              IsOkAndHolds(FieldsAre(2, HasSubstr("usage: "))));
  EXPECT_THAT(
      RunScript(program, {root_, InTree("no_such.conf"), InTree("out")}),
      IsOkAndHolds(FieldsAre(1, HasSubstr("no_such.conf"))));
}

}  // namespace
}  // namespace dcfs
