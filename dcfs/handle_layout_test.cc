// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bytes of a file handle, read and made with no kernel. That they are what
// the kernel gives and takes is in handle_identity_test.cc.
#include <asm-generic/errno.h>

#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/proved_test.h"
#include "bedrock/status.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "gtest/gtest.h"  // NOLINT(misc-include-cleaner): not in the proof

namespace dcfs {
namespace {

HandleFormat AnyFormat(const void *absl_nonnull name) {
  return static_cast<HandleFormat>(
      Any32UpTo(name, static_cast<uint32_t>(HandleFormat::kBtrfs)));
}

// Field by field, as crux compares.
bool Same(const HandleIdentity &one, const HandleIdentity &other) {
  return one.ino == other.ino && one.generation == other.generation &&
         one.tree_id == other.tree_id;
}

bool Same(const FileHandle &one, const FileHandle &other) {
  bool same = one.handle_type == other.handle_type &&
              one.bytes.size() == other.bytes.size();
  if (!same) return false;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < one.bytes.size(); ++i) {
    same &= one.bytes[i] == other.bytes[i];
  }
  return same;
}

// The comparison is of every part, for any two.
PROVED_TEST(HandleLayoutTest, IdentitiesAreEqualIfEveryPartIs) {
  HandleIdentity one = {.ino = Any64("ino"),
                        .generation = Any32("generation"),
                        .tree_id = Any64("tree")};
  HandleIdentity other = {.ino = Any64("another ino"),
                          .generation = Any32("another generation"),
                          .tree_id = Any64("another tree")};
  EXPECT_EQ(one == other, Same(one, other));
  SOMETIMES(one == other);
  SOMETIMES(!(one == other));
}

// Every part of an identity is in its handle, or two objects would be one; and
// only ext4, whose handles have 32 bits for it, has numbers that no handle can
// have.
PROVED_TEST(HandleLayoutTest, AHandleSaysTheIdentityItWasMadeOf) {
  HandleFormat format = AnyFormat("format");
  bool btrfs = format == HandleFormat::kBtrfs;
  HandleIdentity identity = {.ino = Any64("ino"),
                             .generation = Any32("generation"),
                             .tree_id = btrfs ? Any64("tree") : 0};
  absl::StatusOr<FileHandle> handle = MakeHandle(format, identity);
  bool fits = format != HandleFormat::kExt4 ||
              identity.ino <= std::numeric_limits<uint32_t>::max();
  EXPECT_EQ(handle.ok(), fits);
  SOMETIMES(!handle.ok());
  SOMETIMES(btrfs);
  if (!handle.ok()) {
    EXPECT_EQ(StatusToErrno(handle.status()), ESTALE);
    return;
  }
  absl::StatusOr<HandleIdentity> read = ReadHandle(format, *handle);
  EXPECT_TRUE(read.ok());
  if (read.ok()) EXPECT_TRUE(Same(*read, identity));
}

// The types of handle that each filesystem gives, with their lengths.
bool IsLaidOutAs(HandleFormat format, int type, size_t bytes) {
  constexpr int kShortType = 1;
  constexpr size_t kShort = 8;
  constexpr int kXfsType = 0x81;
  constexpr size_t kXfs = 12;
  constexpr int kBtrfsType = 0x4d;
  constexpr size_t kBtrfs = 20;
  bool is_short = type == kShortType && bytes == kShort;
  switch (format) {
    case HandleFormat::kExt4:
      return is_short;
    case HandleFormat::kXfs:
      // An xfs mount with inode32 gives out ext4's layout
      // (kernel_facts_xfs_bulkstat_test, AnInode32MountHasTheShortHandle).
      return is_short || (type == kXfsType && bytes == kXfs);
    case HandleFormat::kBtrfs:
      return type == kBtrfsType && bytes == kBtrfs;
  }
  return false;
}

// A handle of any type and up to kLongest bytes is refused if it is laid out
// otherwise. What is read of one that is not has every byte of it: made again,
// it is the same.
PROVED_TEST(HandleLayoutTest, AHandleIsReadWholeOrRefused) {
  constexpr size_t kLongest = 21;
  constexpr size_t kWords = 3;
  HandleFormat format = AnyFormat("format");
  int type = static_cast<int>(Any32("type"));
  std::array<uint64_t, kWords> words = {Any64("first"), Any64("second"),
                                        Any64("third")};
#pragma clang loop unroll(full)
  for (size_t length = 0; length <= kLongest; ++length) {
    FileHandle handle = {.handle_type = type, .bytes = {}};
    handle.bytes.reserve(kLongest);
    for (size_t i = 0; i < length; ++i) {
      uint64_t word = words[i / sizeof(uint64_t)];
      size_t shift = CHAR_BIT * (i % sizeof(uint64_t));
      handle.bytes.push_back(static_cast<uint8_t>(word >> shift));
    }
    absl::StatusOr<HandleIdentity> read = ReadHandle(format, handle);
    EXPECT_EQ(read.ok(), IsLaidOutAs(format, type, length));
    if (!read.ok()) {
      EXPECT_TRUE(absl::IsInvalidArgument(read.status()));
      continue;
    }
    SOMETIMES(read.ok());
    // The short one of xfs is made as ext4's.
    constexpr size_t kShort = 8;
    HandleFormat made_as = length == kShort ? HandleFormat::kExt4 : format;
    absl::StatusOr<FileHandle> again = MakeHandle(made_as, *read);
    EXPECT_TRUE(again.ok());
    if (again.ok()) EXPECT_TRUE(Same(*again, handle));
  }
}

}  // namespace
}  // namespace dcfs
