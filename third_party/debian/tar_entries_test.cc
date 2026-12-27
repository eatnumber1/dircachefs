// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads what another program, $BUSYBOX, writes, and has it read what WriteTar
// writes: neither can be wrong in a way that the other hides.
#include "third_party/debian/tar_entries.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::FieldsAre;
using ::testing::HasSubstr;

constexpr size_t kBlock = 512;
// Of File.
constexpr mode_t kMode = 04755;
constexpr uid_t kUser = 3;
constexpr gid_t kGroup = 42;
constexpr int64_t kTime = 1700000000;

absl::StatusOr<ScriptOutcome> Busybox(const std::vector<std::string> &args,
                                      std::string_view directory) {
  return RunScript(ScriptPathFromEnv("BUSYBOX"), args,
                   {.directory = directory});
}

TarEntry File(std::string name, std::string_view contents) {
  return {.name = std::move(name),
          .kind = TarKind::kFile,
          .mode = kMode,
          .uid = kUser,
          .gid = kGroup,
          .mtime = kTime,
          .contents = contents,
          .target = ""};
}

TarEntry Link(std::string name, TarKind kind, std::string target) {
  TarEntry entry = File(std::move(name), "");
  entry.kind = kind;
  entry.target = std::move(target);
  return entry;
}

// Adds `more` to the checksum of the first header of `tar`, whose bytes were
// changed by as much.
void RaiseChecksum(std::string &tar, size_t more) {
  constexpr size_t kChecksum = 148;
  constexpr size_t kDigits = 6;
  constexpr size_t kOctal = 8;
  size_t sum = more;
  size_t place = 1;
  for (size_t i = kDigits; i-- > 0; place *= kOctal) {
    sum += place * static_cast<size_t>(tar[kChecksum + i] - '0');
  }
  tar.replace(kChecksum, kDigits, absl::StrFormat("%06o", sum));
}

TEST(ReadTarTest, ReadsWhatAnotherProgramWrites) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("tree"));
  // More than a block, so that what comes after it is found too.
  std::string contents(kBlock + 1, 'x');
  std::string file = absl::StrCat(directory, "/d/a");
  ASSERT_THAT(ScriptWriteFile(file, contents), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, file, 04751, 0), IsOk());
  ASSERT_THAT(ScriptSetModificationTime(file, kTime), IsOk());
  ASSERT_THAT(
      BackingSymlinkat("nowhere", DirFd::kCwd, absl::StrCat(directory, "/d/b")),
      IsOk());
  ASSERT_THAT(BackingLinkat(DirFd::kCwd, file, DirFd::kCwd,
                            absl::StrCat(directory, "/d/c"), 0),
              IsOk());
  // d/a comes first by name: within d, tar takes the files as the directory
  // lists them, and only the first name of a file is not a hard link.
  ASSERT_THAT(Busybox({"tar", "-cf", "out.tar", "d/a", "d"}, directory),
              IsOkAndHolds(FieldsAre(0, "")));
  ASSERT_OK_AND_ASSIGN(std::string tar,
                       ScriptReadFile(absl::StrCat(directory, "/out.tar")));
  ASSERT_OK_AND_ASSIGN(std::vector<TarEntry> entries, ReadTar(tar));
  auto named = [&](std::string_view name) {
    return absl::c_find_if(
        entries, [&](const TarEntry &entry) { return entry.name == name; });
  };
  ASSERT_NE(named("d/"), entries.end());
  EXPECT_EQ(named("d/")->kind, TarKind::kDirectory);
  auto regular = named("d/a");
  ASSERT_NE(regular, entries.end());
  ASSERT_OK_AND_ASSIGN(struct stat attributes,
                       BackingFstatat(DirFd::kCwd, file));
  EXPECT_EQ(regular->kind, TarKind::kFile);
  EXPECT_EQ(regular->mode, 04751);
  EXPECT_EQ(regular->uid, attributes.st_uid);
  EXPECT_EQ(regular->gid, attributes.st_gid);
  EXPECT_EQ(regular->mtime, kTime);
  EXPECT_EQ(regular->contents, contents);
  auto symlink = named("d/b");
  ASSERT_NE(symlink, entries.end());
  EXPECT_EQ(symlink->kind, TarKind::kSymlink);
  EXPECT_EQ(symlink->target, "nowhere");
  EXPECT_TRUE(absl::c_any_of(entries, [](const TarEntry &entry) {
    return entry.kind == TarKind::kHardLink && entry.target == "d/a";
  }));
}

TEST(WriteTarTest, AnotherProgramReadsIt) {
  std::vector<TarEntry> entries = {File("a", "one"),
                                   Link("b", TarKind::kSymlink, "a"),
                                   Link("c", TarKind::kHardLink, "a")};
  ASSERT_OK_AND_ASSIGN(std::string tar, WriteTar(entries));
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("written"));
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(directory, "/in.tar"), tar), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome listed,
                       Busybox({"tar", "-tvf", "in.tar"}, directory));
  EXPECT_EQ(listed.exit_code, 0) << listed.output;
  EXPECT_THAT(listed.output, HasSubstr("-rwsr-xr-x 3/42"));
  EXPECT_THAT(listed.output, HasSubstr("b -> a"));
  EXPECT_THAT(Busybox({"tar", "-xOf", "in.tar", "a"}, directory),
              IsOkAndHolds(FieldsAre(0, "one")));
}

TEST(ReadTarTest, JoinsAPrefixAndAName) {
  ASSERT_OK_AND_ASSIGN(std::string tar,
                       WriteTar(std::vector<TarEntry>{File("name", "")}));
  constexpr size_t kPrefix = 345;
  tar.replace(kPrefix, 2, "dd");
  RaiseChecksum(tar, size_t{2} * 'd');
  EXPECT_THAT(ReadTar(tar),
              IsOkAndHolds(ElementsAre(Field(&TarEntry::name, "dd/name"))));
}

TEST(WriteTarTest, ALongNameIsAnError) {
  EXPECT_THAT(
      WriteTar(std::vector<TarEntry>{File(std::string(101, 'n'), "")}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("too long")));
}

TEST(ReadTarTest, AnythingElseIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string good,
                       WriteTar(std::vector<TarEntry>{File("name", "text")}));
  // The end is two blocks, of which the first is enough.
  EXPECT_THAT(ReadTar(std::string_view(good).substr(0, 3 * kBlock)), IsOk());
  EXPECT_THAT(
      ReadTar(std::string_view(good).substr(0, 2 * kBlock)),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("no end")));
  EXPECT_THAT(ReadTar(std::string_view(good).substr(0, kBlock + 4)),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("name: the tar ends inside this file")));
  EXPECT_THAT(ReadTar(""), StatusIs(absl::StatusCode::kInvalidArgument));

  std::string changed = good;
  changed[0] = 'g';
  EXPECT_THAT(ReadTar(changed), StatusIs(absl::StatusCode::kInvalidArgument,
                                         HasSubstr("not a ustar header")));

  // The type of pax's extended headers.
  ASSERT_OK_AND_ASSIGN(std::string plain,
                       WriteTar(std::vector<TarEntry>{File("name", "")}));
  constexpr size_t kType = 156;
  plain[kType] = 'x';
  RaiseChecksum(plain, 'x' - '0');
  EXPECT_THAT(ReadTar(plain),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("name: unsupported type of tar entry, 'x'")));

  ASSERT_OK_AND_ASSIGN(std::string number,
                       WriteTar(std::vector<TarEntry>{File("name", "")}));
  constexpr size_t kLastModeDigit = 106;
  size_t more = static_cast<size_t>('9' - number[kLastModeDigit]);
  number[kLastModeDigit] = '9';
  RaiseChecksum(number, more);
  EXPECT_THAT(ReadTar(number), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("not octal: name")));
}

}  // namespace
}  // namespace dcfs
