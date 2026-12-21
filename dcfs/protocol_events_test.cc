// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/protocol_events.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"

namespace dcfs {
namespace {

TEST(FuseOpsTest, OpAbslStringifyAllOps) {
  EXPECT_EQ(absl::StrCat(Op::kOther), "Other");
  EXPECT_EQ(absl::StrCat(Op::kLookup), "Lookup");
  EXPECT_EQ(absl::StrCat(Op::kGetattr), "Getattr");
  EXPECT_EQ(absl::StrCat(Op::kSetattr), "Setattr");
  EXPECT_EQ(absl::StrCat(Op::kReadlink), "Readlink");
  EXPECT_EQ(absl::StrCat(Op::kMknod), "Mknod");
  EXPECT_EQ(absl::StrCat(Op::kMkdir), "Mkdir");
  EXPECT_EQ(absl::StrCat(Op::kUnlink), "Unlink");
  EXPECT_EQ(absl::StrCat(Op::kRmdir), "Rmdir");
  EXPECT_EQ(absl::StrCat(Op::kSymlink), "Symlink");
  EXPECT_EQ(absl::StrCat(Op::kRename), "Rename");
  EXPECT_EQ(absl::StrCat(Op::kLink), "Link");
  EXPECT_EQ(absl::StrCat(Op::kOpen), "Open");
  EXPECT_EQ(absl::StrCat(Op::kRead), "Read");
  EXPECT_EQ(absl::StrCat(Op::kWrite), "Write");
  EXPECT_EQ(absl::StrCat(Op::kFlush), "Flush");
  EXPECT_EQ(absl::StrCat(Op::kRelease), "Release");
  EXPECT_EQ(absl::StrCat(Op::kFsync), "Fsync");
  EXPECT_EQ(absl::StrCat(Op::kOpendir), "Opendir");
  EXPECT_EQ(absl::StrCat(Op::kReaddir), "Readdir");
  EXPECT_EQ(absl::StrCat(Op::kReaddirplus), "Readdirplus");
  EXPECT_EQ(absl::StrCat(Op::kReleasedir), "Releasedir");
  EXPECT_EQ(absl::StrCat(Op::kFsyncdir), "Fsyncdir");
  EXPECT_EQ(absl::StrCat(Op::kStatfs), "Statfs");
  EXPECT_EQ(absl::StrCat(Op::kSetxattr), "Setxattr");
  EXPECT_EQ(absl::StrCat(Op::kGetxattr), "Getxattr");
  EXPECT_EQ(absl::StrCat(Op::kListxattr), "Listxattr");
  EXPECT_EQ(absl::StrCat(Op::kRemovexattr), "Removexattr");
  EXPECT_EQ(absl::StrCat(Op::kAccess), "Access");
  EXPECT_EQ(absl::StrCat(Op::kCreate), "Create");
  EXPECT_EQ(absl::StrCat(Op::kFallocate), "Fallocate");
  EXPECT_EQ(absl::StrCat(Op::kCopyFileRange), "CopyFileRange");
  EXPECT_EQ(absl::StrCat(Op::kLseek), "Lseek");
  EXPECT_EQ(absl::StrCat(Op::kIoctl), "Ioctl");
  EXPECT_EQ(absl::StrCat(Op::kTmpfile), "Tmpfile");
  EXPECT_EQ(absl::StrCat(Op::kLinkTmpfile), "LinkTmpfile");
  EXPECT_EQ(absl::StrCat(Op::kForget), "Forget");
  EXPECT_EQ(absl::StrCat(Op::kBatchForget), "BatchForget");
}

// chosen: inode numbers and a value past every Op, arbitrary.
constexpr int kBeyondEveryOp = 9999;
constexpr uint64_t kInode = 42;
constexpr uint64_t kParent = 20;

TEST(ProtocolEventsTest, OpAbslStringifyOutOfRange) {
  EXPECT_EQ(absl::StrCat(static_cast<Op>(-1)), "Other");
  EXPECT_EQ(absl::StrCat(static_cast<Op>(kBeyondEveryOp)), "Other");
  // The sentinel is no operation (Op::kCount).
  EXPECT_EQ(absl::StrCat(Op::kCount), "Other");
}

TEST(ProtocolEventsTest, RequestAbslStringifyWithoutNames) {
  ProtocolRequest req;
  req.op = Op::kLookup;
  req.ino = 1;
  EXPECT_EQ(absl::StrCat(req), "Lookup(ino=1)");

  req.op = Op::kGetattr;
  req.ino = kInode;
  EXPECT_EQ(absl::StrCat(req), "Getattr(ino=42)");
}

TEST(ProtocolEventsTest, RequestAbslStringifyWithName) {
  ProtocolRequest req;
  req.op = Op::kLookup;
  req.ino = 1;
  req.name = "child";
  EXPECT_EQ(absl::StrCat(req), "Lookup(ino=1, name=\"child\")");
}

TEST(ProtocolEventsTest, RequestAbslStringifyWithNewName) {
  ProtocolRequest req;
  req.op = Op::kLink;
  req.ino = kInode;
  req.newparent = kParent;
  req.newname = "link_target";
  EXPECT_EQ(absl::StrCat(req),
            "Link(ino=42, newparent=20, newname=\"link_target\")");
}

TEST(ProtocolEventsTest, RequestAbslStringifyWithNameAndNewName) {
  ProtocolRequest req;
  req.op = Op::kRename;
  req.ino = 2;
  req.name = "src";
  req.newparent = kParent;
  req.newname = "dst";
  EXPECT_EQ(absl::StrCat(req),
            "Rename(ino=2, name=\"src\", newparent=20, newname=\"dst\")");
}

TEST(ProtocolEventsTest, RequestAbslStringifyEscaping) {
  ProtocolRequest req;
  req.op = Op::kCreate;
  req.ino = kInode;
  req.name = "hello\n\"world\"\\and\ttabs\x01\xff";
  EXPECT_EQ(
      absl::StrCat(req),
      "Create(ino=42, name=\"hello\\n\\\"world\\\"\\\\and\\ttabs\\x01\\xff\")");

  static constexpr char kNewName[] = {'n', 'e', 'w', '\0', 'n', 'a', 'm', 'e'};
  req.op = Op::kRename;
  req.name = "old\rname";
  req.newparent = kParent;
  req.newname = std::string_view(kNewName, sizeof(kNewName));
  EXPECT_EQ(absl::StrCat(req),
            "Rename(ino=42, name=\"old\\rname\", newparent=20, "
            "newname=\"new\\x00name\")");
}

}  // namespace
}  // namespace dcfs
