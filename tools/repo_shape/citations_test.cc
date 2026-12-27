// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/citations.h"

#include <string_view>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

bool IsBad(std::string_view line, std::string_view next = "") {
  return HasBadKernelCitation(line, next, KernelLines::kRefused);
}

TEST(HasCitation, IsTrueOfALineAndOfAKernelSymbol) {
  EXPECT_TRUE(HasCitation("// fs/ext4/namei.c:12"));
  EXPECT_TRUE(HasCitation("// dcfs/x.cc:12"));
  EXPECT_TRUE(HasCitation("// fs/ext4/namei.c:ext4_rename"));
  EXPECT_FALSE(HasCitation("// fs/ext4/namei.c"));
  EXPECT_FALSE(HasCitation("// dcfs/x.cc:Name"));
  EXPECT_FALSE(HasCitation("// Linux v7.3-rc4"));
}

TEST(HasBadKernelCitation, IsTrueOfALineOrARange) {
  EXPECT_TRUE(IsBad("See fs/ext4/namei.c:1768-1790."));
  EXPECT_TRUE(IsBad("fs/ext4/namei.c:1768 (Linux v6.18.59, `ext4_rename`)"));
  EXPECT_TRUE(IsBad("fs/ext4/namei.c and mm/filemap.c:9"));
}

TEST(HasBadKernelCitation, IsFalseOfASymbolOrABarePath) {
  EXPECT_FALSE(IsBad("fs/ext4/super.c:ext4_sync_fs (Linux v6.18), and"));
  EXPECT_FALSE(IsBad("fs/ext4/namei.c."));
}

TEST(HasBadKernelCitation, KnowsTheDirectoriesOfTheKernel) {
  for (std::string_view path :
       {"mm/filemap.c", "include/linux/fs.h", "net/socket.c",
        "drivers/md/dm-log-writes.c", "io_uring/io_uring.c", "init/main.c",
        "crypto/api.c", "virt/kvm/kvm_main.c",
        "Documentation/filesystems/vfs.rst", "include/trace/events/sched.h",
        "include/net/sock.h", "include/asm-generic/io.h"}) {
    EXPECT_TRUE(IsBad(absl::StrCat(path, ":12"))) << path;
  }
  for (std::string_view path :
       {"dcfs/fs/x.h", "tools/lib/x.h", "lib/fuse_lowlevel.c",
        "tools/lib/bpf/libbpf.c"}) {
    EXPECT_FALSE(IsBad(absl::StrCat(path, ":12"))) << path;
  }
}

TEST(HasBadKernelCitation, IsFalseOfAPathThatQemuHasWithItsVersion) {
  EXPECT_FALSE(IsBad("See block/blkreplay.c:54 (QEMU v11.0.3) and"));
  EXPECT_FALSE(IsBad("(`block/blkreplay.c:62-72`,", "QEMU `v11.0.3`)."));
  EXPECT_FALSE(
      IsBad("crypto/aes.c:10 (QEMU v11.0.3), net/net.c:20 (QEMU "
            "v11.0.3)",
            "and include/net/net.h:30 (QEMU v11.0.3)."));
}

TEST(HasBadKernelCitation, WantsTheVersionBehindTheCitationItIsOf) {
  constexpr std::string_view kQemu = "block/blkreplay.c:54 (QEMU v11.0.3).";
  EXPECT_TRUE(IsBad(absl::StrCat("block/blk-core.c:12 and ", kQemu)));
  EXPECT_TRUE(IsBad("block/blk-core.c:12, then", kQemu));
  // A path that only QEMU has ends the reach of a version too.
  constexpr std::string_view kOnlyQemu =
      "hw/virtio/vhost-user-fs.c:50 (QEMU v11.0.3).";
  EXPECT_TRUE(IsBad(absl::StrCat("net/socket.c:120 and ", kOnlyQemu)));
  EXPECT_TRUE(IsBad("net/socket.c:120 and", kOnlyQemu));
  EXPECT_TRUE(IsBad("block/blk-core.c:12 is not."));
}

TEST(HasBadKernelCitation, WantsAPathThatQemuHasAndAWholeVersion) {
  EXPECT_TRUE(IsBad("fs/fuse/virtio_fs.c:120 (QEMU v11.0.3)."));
  EXPECT_TRUE(IsBad("mm/filemap.c:12 (QEMU v11.0.3)."));
  EXPECT_TRUE(IsBad("block/blkreplay.c:62 (QEMU v11.0)."));
  EXPECT_TRUE(IsBad("net/net.c:20 (QEMU `v11.0`)."));
  EXPECT_TRUE(IsBad("net/socket.c:20 (Linux v6.18.59)."));
}

TEST(HasBadKernelCitation, IsTrueOfAFileInACopyOfADeveloper) {
  for (std::string_view line :
       {"~/Sources/linux/fs/ext4/namei.c",
        "/home/developer/Sources/linux/mm/filemap.c",
        "/usr/src/linux/include/linux/fs.h",
        "/usr/src/linux-6.12/fs/ext4/namei.c:12",
        "$HOME/Sources/linux/fs/ext4/namei.c:12", "~/src/linux/mm/filemap.c",
        "In ~/Sources/linux, fs/ext4/namei.c."}) {
    EXPECT_TRUE(IsBad(line)) << line;
    EXPECT_TRUE(HasBadKernelCitation(line, "", KernelLines::kAllowed)) << line;
  }
}

TEST(HasBadKernelCitation, IsFalseOfTheCopyItself) {
  EXPECT_FALSE(IsBad("Do not modify `~/Sources/linux`."));
  EXPECT_FALSE(IsBad("Read /usr/src/linux or /home/me/Sources/linux."));
  EXPECT_FALSE(IsBad("/home/me/.cache/x86_64-linux-gnu/lib.so"));
}

TEST(HasBadKernelCitation, MayAllowLines) {
  EXPECT_FALSE(
      HasBadKernelCitation("fs/ext4/namei.c:12", "", KernelLines::kAllowed));
}

TEST(KernelFactsCited, GivesTheFileAndTheFunction) {
  EXPECT_THAT(KernelFactsCited("(fs/stat.c: generic_fillattr, mm/filemap.c, "
                               "fs/fuse/dir.c:fuse_do_setattr and dcfs/x.c)"),
              ElementsAre("fs/fuse/dir.c:fuse_do_setattr",
                          "fs/stat.c:generic_fillattr", "mm/filemap.c"));
  EXPECT_THAT(KernelFactsCited("nothing"), IsEmpty());
}

TEST(PathsCitedByLine, ReadsEachFormOfALine) {
  EXPECT_THAT(PathsCitedByLine("a/b.cc:12, a/c.cc:1-2 a/d.md#L3 (e.h#L4-L5)"),
              ElementsAre("a/b.cc", "a/c.cc", "a/d.md", "e.h"));
  EXPECT_THAT(PathsCitedByLine("a/b.cc:Name a/b.cc a/b.md#title"), IsEmpty());
}

TEST(PathsCitedByLine, LeavesOutWhatIsBeforeThePathInTheTree) {
  EXPECT_THAT(
      PathsCitedByLine("./a.cc:1 ../../b.cc:2 ~/Sources/dircachefs/c.cc:3 "
                       "/home/me/dircachefs/lanes/lane-4/d.cc:4"),
      ElementsAre("a.cc", "b.cc", "c.cc", "d.cc"));
}

}  // namespace
}  // namespace dcfs
