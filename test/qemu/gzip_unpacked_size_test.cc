// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of gzip_unpacked_size.h (Gunzip) over members made here.
#include "test/qemu/gzip_unpacked_size.h"

#include <zconf.h>
#include <zlib.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::guest_margin {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// deflateInit2's arguments for a gzip member: zlib's window bits plus 16 asks
// for the gzip wrapper, and 8 is zlib's default memory level.
constexpr int kGzipWindowBits = 16 + MAX_WBITS;
constexpr int kMemLevel = 8;
// Room in the output beyond deflateBound's.
constexpr size_t kSlackBytes = 64;
// A member that compresses well, and where the tests cut or corrupt it: the
// header is ten bytes and the trailer eight (a CRC and a length of four each).
constexpr size_t kMemberLength = 5000;
constexpr size_t kCutBytes = 5;
constexpr size_t kInsideDeflateData = 12;
constexpr size_t kTrailerBytes = 8;
constexpr size_t kLengthFieldBytes = 4;
constexpr char kFlipAll = static_cast<char>(0xff);
constexpr char kFlipOne = 0x01;

// The size of what `archive` unpacks to, or the error.
absl::StatusOr<size_t> Size(std::string_view archive) {
  absl::StatusOr<std::string> unpacked = Gunzip(archive);
  if (!unpacked.ok()) return unpacked.status();
  return unpacked->size();
}

// One gzip member of `length` bytes that compress well.
std::string Member(size_t length) {
  std::string input(length, 'x');
  z_stream stream = {};
  EXPECT_EQ(deflateInit2(&stream, 1, Z_DEFLATED, kGzipWindowBits, kMemLevel,
                         Z_DEFAULT_STRATEGY),
            Z_OK);
  std::string output(deflateBound(&stream, input.size()) + kSlackBytes, '\0');
  stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.data()));
  stream.avail_in = static_cast<uInt>(input.size());
  stream.next_out = reinterpret_cast<Bytef *>(output.data());
  stream.avail_out = static_cast<uInt>(output.size());
  EXPECT_EQ(deflate(&stream, Z_FINISH), Z_STREAM_END);
  output.resize(output.size() - stream.avail_out);
  deflateEnd(&stream);
  return output;
}

TEST(GzipUnpackedSize, OneMemberIsItsLength) {
  EXPECT_THAT(Size(Member(1000)), IsOkAndHolds(1000));
}

TEST(GzipUnpackedSize, AMemberLongerThanTheSinkCounts) {
  EXPECT_THAT(Size(Member(300000)), IsOkAndHolds(300000));
}

TEST(GzipUnpackedSize, ConcatenatedMembersAddUp) {
  EXPECT_THAT(Size(Member(1000) + Member(2500)), IsOkAndHolds(3500));
  EXPECT_THAT(Size(Member(10) + Member(20) + Member(30)), IsOkAndHolds(60));
}

TEST(GzipUnpackedSize, ZeroPaddingAfterOrBetweenMembersIsAllowed) {
  EXPECT_THAT(Size(Member(1000) + std::string(3, '\0')), IsOkAndHolds(1000));
  EXPECT_THAT(Size(Member(1000) + std::string(2, '\0') + Member(500) +
                   std::string(1, '\0')),
              IsOkAndHolds(1500));
}

TEST(GzipUnpackedSize, NoMemberIsAnError) {
  EXPECT_THAT(Size(""), StatusIs(absl::StatusCode::kInvalidArgument,
                                 HasSubstr("no gzip member")));
  EXPECT_THAT(Size(std::string(4, '\0')),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no gzip member")));
}

TEST(GzipUnpackedSize, BytesThatAreNotAMemberAreAnError) {
  EXPECT_THAT(
      Size(Member(10) + "not gzip"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("gzip member 1")));
}

TEST(GzipUnpackedSize, ATruncatedMemberIsAnError) {
  std::string member = Member(kMemberLength);
  member.resize(member.size() - kCutBytes);
  EXPECT_THAT(Size(member), StatusIs(absl::StatusCode::kInvalidArgument,
                                     HasSubstr("gzip member 0")));
}

TEST(GzipUnpackedSize, ACorruptedByteInsideTheDeflateDataIsAnError) {
  // The header is ten bytes and the trailer eight.
  std::string member = Member(kMemberLength);
  ASSERT_GT(member.size(), kInsideDeflateData + kTrailerBytes);
  member[kInsideDeflateData] ^= kFlipAll;
  EXPECT_THAT(Size(member), StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(GzipUnpackedSize, AWrongCrcIsAnError) {
  std::string member = Member(kMemberLength);
  member[member.size() - kTrailerBytes] ^= kFlipOne;
  EXPECT_THAT(Size(member), StatusIs(absl::StatusCode::kInvalidArgument,
                                     HasSubstr("incorrect data check")));
}

TEST(GzipUnpackedSize, AWrongLengthInTheTrailerIsAnError) {
  std::string member = Member(kMemberLength);
  member[member.size() - kLengthFieldBytes] ^= kFlipOne;
  EXPECT_THAT(Size(member), StatusIs(absl::StatusCode::kInvalidArgument,
                                     HasSubstr("incorrect length check")));
}

}  // namespace
}  // namespace dcfs::guest_margin
