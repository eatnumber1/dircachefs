// SPDX-License-Identifier: MIT
// Tests of the tar reader and of the link and path checks over tars made by
// hand (tar_builder.h): they are the self-check of lane_rootfs_test, which
// applies the same checks to @debian_lane//:flat.
#include "third_party/debian/tar_tree.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/testonly/tar_builder.h"

namespace dcfs::tar_tree {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

auto Entry(std::string_view path, char type, std::string_view link = "") {
  return AllOf(Field(&TarEntry::path, std::string(path)),
               Field(&TarEntry::type, type),
               Field(&TarEntry::link, std::string(link)));
}

std::vector<TarEntry> Read(const std::string &tar) {
  absl::StatusOr<std::vector<TarEntry>> entries = ReadTar(tar);
  EXPECT_THAT(entries, IsOk());
  return entries.ok() ? *entries : std::vector<TarEntry>();
}

TEST(ReadTar, UstarMembers) {
  const std::string tar = TarBuilder()
                              .Dir("./a/")
                              .File("a/f", "contents")
                              .Symlink("a/s", "f")
                              .Hardlink("a/h", "a/f")
                              .Finish();
  EXPECT_THAT(Read(tar),
              ElementsAre(Entry("./a/", '5'), Entry("a/f", '0'),
                          Entry("a/s", '2', "f"), Entry("a/h", '1', "a/f")));
}

TEST(ReadTar, ANulTypeflagIsAFile) {
  EXPECT_THAT(Read(TarBuilder().Typed('\0', "old").Finish()),
              ElementsAre(Entry("old", '0')));
}

TEST(ReadTar, PosixPrefixJoinsTheName) {
  EXPECT_THAT(Read(TarBuilder().Prefixed("usr/lib", "x").Finish()),
              ElementsAre(Entry("usr/lib/x", '0')));
}

TEST(ReadTar, GnuHeaderHasNoPrefix) {
  EXPECT_THAT(Read(TarBuilder(true).Prefixed("usr/lib", "x").Finish()),
              ElementsAre(Entry("x", '0')));
}

TEST(ReadTar, GnuLongNameAndLink) {
  const std::string name(300, 'n');
  const std::string target(250, 't');
  const std::string tar = TarBuilder(true)
                              .GnuLong('L', name)
                              .GnuLong('K', target)
                              .Symlink("short", "short")
                              .File("next")
                              .Finish();
  EXPECT_THAT(Read(tar),
              ElementsAre(Entry(name, '2', target), Entry("next", '0')));
}

TEST(ReadTar, PaxPathAndLinkpath) {
  const std::string tar = TarBuilder()
                              .Pax('x', {{"mtime", "1"},
                                         {"path", "long/name"},
                                         {"linkpath", "long/target"}})
                              .Symlink("short", "short")
                              .File("next")
                              .Finish();
  EXPECT_THAT(Read(tar), ElementsAre(Entry("long/name", '2', "long/target"),
                                     Entry("next", '0')));
}

TEST(ReadTar, PaddingMissingAtTheEndIsNotReadPastTheData) {
  std::string tar = TarBuilder().File("f", "abc").Unterminated();
  tar.resize(512 + 3);
  EXPECT_THAT(ReadTar(tar), StatusIs(absl::StatusCode::kInvalidArgument,
                                     HasSubstr("without an end block")));
}

TEST(ReadTar, EmptyTarHasNoMembers) {
  EXPECT_THAT(Read(TarBuilder().Finish()), IsEmpty());
}

TEST(ReadTar, RefusesAFileThatIsNotATar) {
  EXPECT_THAT(ReadTar("not a tar\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cut short in a header")));
  EXPECT_THAT(ReadTar(""), StatusIs(absl::StatusCode::kInvalidArgument,
                                    HasSubstr("without an end block")));
  EXPECT_THAT(ReadTar(std::string(600, 'x')),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("bad octal digit")));
}

TEST(ReadTar, RefusesATarWithoutItsEndBlock) {
  EXPECT_THAT(ReadTar(TarBuilder().File("f").Unterminated()),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("without an end block")));
}

TEST(ReadTar, RefusesABadChecksum) {
  std::string tar = TarBuilder().File("f").Finish();
  tar[0] = 'g';
  EXPECT_THAT(ReadTar(tar), StatusIs(absl::StatusCode::kInvalidArgument,
                                     HasSubstr("bad checksum")));
}

TEST(ReadTar, RefusesAnEmptyNumber) {
  std::string tar = TarBuilder().File("f").Finish();
  tar.replace(148, 8, 8, ' ');
  EXPECT_THAT(ReadTar(tar), StatusIs(absl::StatusCode::kInvalidArgument,
                                     HasSubstr("empty number")));
}

TEST(ReadTar, RefusesDataCutShort) {
  const std::string tar =
      TarBuilder().File("f", std::string(2000, 'x')).Finish();
  EXPECT_THAT(ReadTar(tar.substr(0, 1024)),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cut short in a member")));
}

TEST(ReadTar, RefusesAMalformedPaxRecord) {
  for (const char *body : {"nospace", "99 path=x\n", "3 path=x\n",
                           "11 path=xyz!", "x path=y\n", "1 x"}) {
    EXPECT_THAT(ReadTar(TarBuilder().PaxBody('x', body).Finish()),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("bad pax record")))
        << body;
  }
}

// What the producer (bsdtar, through rules_distroless) does not write is an
// error and not a skipped member: a link read past would pass unchecked.
TEST(ReadTar, RefusesAGlobalPaxHeader) {
  EXPECT_THAT(
      ReadTar(TarBuilder().Pax('g', {{"path", "g"}}).File("f").Finish()),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("global pax header")));
}

TEST(ReadTar, RefusesAPaxSize) {
  EXPECT_THAT(
      ReadTar(TarBuilder().Pax('x', {{"size", "5"}}).File("f").Finish()),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("pax size")));
}

TEST(ReadTar, ZeroBlocksAfterTheEndAreAccepted) {
  std::string tar = TarBuilder().File("f").Finish();
  tar.append(10240, '\0');
  EXPECT_THAT(Read(tar), ElementsAre(Entry("f", '0')));
}

TEST(ReadTar, RefusesAMemberAfterAZeroBlock) {
  const std::string tar = TarBuilder().File("f").Finish() +
                          TarBuilder().Hardlink("h", "../../x").Finish();
  EXPECT_THAT(ReadTar(tar), StatusIs(absl::StatusCode::kInvalidArgument,
                                     HasSubstr("after the end block")));
}

TEST(ReadTar, ReadsModeMtimeAndData) {
  const std::string tar =
      TarBuilder().Mode(04755).Mtime(1234567).File("f", "hello").Finish();
  const std::vector<TarEntry> entries = Read(tar);
  ASSERT_EQ(entries.size(), 1u);
  EXPECT_EQ(entries[0].mode, 04755u);
  EXPECT_EQ(entries[0].mtime, 1234567);
  EXPECT_EQ(entries[0].data, "hello");
}

// The producer (bsdtar through rules_distroless) writes octal, so a field in
// another form is an error that names the member, not a default.
TEST(ReadTar, RefusesAModeThatIsNotOctal) {
  const std::string tar =
      TarBuilder().RawFields("zzzzzzz", "00000000001").File("f").Finish();
  EXPECT_THAT(ReadTar(tar), StatusIs(absl::StatusCode::kInvalidArgument,
                                     AllOf(HasSubstr("mode"), HasSubstr("f"))));
}

TEST(ReadTar, RefusesAnMtimeThatIsNotOctal) {
  const std::string tar =
      TarBuilder().RawFields("0000644", "\x80\x01\x02\x03").File("f").Finish();
  EXPECT_THAT(ReadTar(tar),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("mtime"), HasSubstr("f"))));
}

std::vector<std::string> Links(const std::string &tar) {
  return LinkProblems(Read(tar));
}

TEST(LinkProblems, ATreeWhoseLinksStayInsideIsClean) {
  const std::string tar = TarBuilder()
                              .Dir("./")
                              .Dir("./a/")
                              .Dir("./a/b/")
                              .Symlink("a/up", "../a/b")
                              .Symlink("a/abs", "/a/b")
                              .Symlink("a/dangling", "/proc/self/mounts")
                              .Symlink("top", "a/b")
                              .File("a/b/f")
                              .Hardlink("a/hard", "a/b/f")
                              .Hardlink("a/dot", "./a/b/f")
                              .Finish();
  EXPECT_THAT(Links(tar), IsEmpty());
}

TEST(LinkProblems, ASymlinkAboveTheRootFails) {
  for (const char *target :
       {"../../etc/passwd", "../../../x", "/../etc/passwd", "b/../../../x"}) {
    EXPECT_THAT(Links(TarBuilder().Dir("a/").Symlink("a/esc", target).Finish()),
                ElementsAre(HasSubstr("escape")))
        << target;
  }
}

TEST(LinkProblems, ASymlinkInTheRootClimbingOutFails) {
  EXPECT_THAT(Links(TarBuilder().Symlink("esc", "../x").Finish()),
              ElementsAre("symlink esc -> ../x: escape"));
}

TEST(LinkProblems, ALinkToALinkIsNotFollowedPastItsLastComponent) {
  EXPECT_THAT(Links(TarBuilder().Symlink("a", "b").Symlink("b", "a").Finish()),
              IsEmpty());
}

TEST(LinkProblems, ALoopOfSymlinksInAPathFails) {
  EXPECT_THAT(Links(TarBuilder().Symlink("c", "c/x").Finish()),
              ElementsAre("symlink c -> c/x: loop"));
}

// A symlink "t" to "l<links-1>/x", through a chain of `links` symlinks to a
// directory: `links` hops.
std::vector<std::string> ChainOf(int links) {
  TarBuilder chain;
  chain.Dir("d/").File("d/x");
  for (int i = 0; i < links; ++i) {
    chain.Symlink(absl::StrCat("l", i),
                  i == 0 ? "d" : absl::StrCat("l", i - 1));
  }
  chain.Symlink("t", absl::StrCat("l", links - 1, "/x"));
  return Links(chain.Finish());
}

TEST(LinkProblems, FortyHopsAreFollowedAndFortyOneAreALoop) {
  EXPECT_THAT(ChainOf(40), IsEmpty());
  EXPECT_THAT(ChainOf(41), ElementsAre("symlink t -> l40/x: loop"));
}

TEST(LinkProblems, AnEmptySymlinkTargetFails) {
  EXPECT_THAT(Links(TarBuilder().Dir("a/").Symlink("a/e", "").Finish()),
              ElementsAre("symlink a/e -> : empty"));
}

TEST(LinkProblems, AHardLinkThroughASymlinkedDirectoryIsAMember) {
  const std::string tar = TarBuilder()
                              .Dir("usr/")
                              .Dir("usr/bin/")
                              .File("usr/bin/perl")
                              .Symlink("bin", "usr/bin")
                              .Hardlink("usr/bin/perl5", "bin/perl")
                              .Finish();
  EXPECT_THAT(Links(tar), IsEmpty());
}

TEST(LinkProblems, AHardLinkThroughADanglingSymlinkIsNotAMember) {
  const std::string tar =
      TarBuilder().Symlink("bin", "usr/bin").Hardlink("h", "bin/perl").Finish();
  EXPECT_THAT(Links(tar), ElementsAre("hard link h -> bin/perl: not a member"));
}

TEST(LinkProblems, AHardLinkThroughALoopFails) {
  const std::string tar =
      TarBuilder().Symlink("c", "c/x").Hardlink("h", "c/y").Finish();
  EXPECT_THAT(Links(tar), ElementsAre("symlink c -> c/x: loop",
                                      "hard link h -> c/y: loop"));
}

TEST(LinkProblems, AHardLinkOutOfTheTreeFails) {
  // GNU tar cannot make these from a file tree.
  const std::string tar = TarBuilder()
                              .File("f")
                              .Hardlink("up", "../../etc/passwd")
                              .Hardlink("deep", "d/../../x")
                              .Hardlink("abs", "/etc/passwd")
                              .Hardlink("gone", "not/there")
                              .Finish();
  EXPECT_THAT(Links(tar),
              ElementsAre("hard link up -> ../../etc/passwd: escape",
                          "hard link deep -> d/../../x: escape",
                          "hard link abs -> /etc/passwd: absolute",
                          "hard link gone -> not/there: not a member"));
}

std::vector<std::string> Missing(const std::string &tar,
                                 const std::vector<std::string> &wanted) {
  return MissingPaths(Read(tar), wanted);
}

TEST(MissingPaths, FollowsTheTarsOwnSymlinks) {
  const std::string tar = TarBuilder()
                              .Dir("usr/")
                              .Dir("usr/bin/")
                              .File("usr/bin/git")
                              .Symlink("bin", "usr/bin")
                              .Symlink("usr/lib64", "/usr/lib")
                              .File("usr/lib/libc.so")
                              .Finish();
  EXPECT_THAT(Missing(tar, {"bin/git", "usr/lib64/libc.so", "usr/bin",
                            "nothing|bin/git", "usr/bin/git|nothing"}),
              IsEmpty());
}

TEST(MissingPaths, ADirectoryThatReplacesASymlinkIsNotFollowedThroughIt) {
  const std::string tar =
      TarBuilder().Symlink("a", "b").File("b/y").Dir("a/").Finish();
  EXPECT_THAT(Missing(tar, {"a/y"}), ElementsAre("missing from the tar: a/y"));
}

TEST(MissingPaths, ReportsWhatIsMissing) {
  const std::string tar = TarBuilder()
                              .File("usr/bin/git")
                              .Symlink("up", "../x")
                              .Symlink("dangling", "/nowhere")
                              .Finish();
  EXPECT_THAT(
      Missing(tar, {"usr/bin/python3", "up/y", "dangling", "a|b", "."}),
      ElementsAre("missing from the tar: usr/bin/python3",
                  "missing from the tar: up/y",
                  "missing from the tar: dangling", "missing from the tar: a|b",
                  "missing from the tar: ."));
}

}  // namespace
}  // namespace dcfs::tar_tree
