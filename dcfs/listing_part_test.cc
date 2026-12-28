// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What one request of a listing asks of the backing filesystem, proved. (That
// a listing asks through these: DirCacheFSTest.
// AListingRequestReadsOnePartAndProbesFewNames.)
#include "dcfs/listing_part.h"

#include <array>
#include <cstddef>
#include <cstdint>

#include "bedrock/proof/proved_test.h"
// The proof's build has checks of its own in the place of gtest's.
#include "gtest/gtest.h"  // NOLINT(misc-include-cleaner)

namespace dcfs {
namespace {

using ::bedrock::Any32;
using ::bedrock::Any32UpTo;
using ::bedrock::Either;

// The records of "." and "..", and the longest that one of a name takes.
constexpr size_t kDots = 48;
constexpr size_t kLongestRecord = 280;

// Every directory, and every place in it that a request may begin at. After a
// call that gave a name the request makes one more at the most, and only where
// that has room left and no attributes come with the names.
PROVED_TEST(ListingPartTest, ARequestReadsOnePart) {
  // A record is whole words, and at least three.
  constexpr size_t kWord = 8;
  constexpr size_t kLeastWords = 3;
  constexpr size_t kCalls = 4;
  constexpr uint32_t kWords = uint32_t{kDirentBufferBytes / kWord};
  std::array<uint32_t, kCalls> words = {
      Any32UpTo("first", kWords), Any32UpTo("second", kWords),
      Any32UpTo("third", kWords), Any32UpTo("fourth", kWords)};
  size_t before = Any32("before");
  bool alone = Either("attributes come with the names");

  PartReading part(before, alone);
  size_t calls = 0;
  size_t after_a_name = 0;  // the calls made with a name to give at hand
  size_t bytes = before;
  size_t got = 0;
  bool reads_on = true;
  while (reads_on && calls < kCalls) {
    if (calls > 0 && bytes > kDots) ++after_a_name;
    got = words[calls] < kLeastWords ? 0 : words[calls] * kWord;
    bytes += got;
    ++calls;
    reads_on = part.ReadsOn(got);
  }

  EXPECT_FALSE(reads_on);
  EXPECT_TRUE(after_a_name == 0 || (after_a_name == 1 && !alone));
  EXPECT_EQ(part.may_have_more(), got != 0);
  EXPECT_TRUE(!part.may_have_more() || bytes > kDots);
  // One request lists a directory whose names leave room for another.
  bool end_not_looked_for = part.may_have_more() && after_a_name == 0;
  EXPECT_TRUE(!end_not_looked_for || alone ||
              got > kDirentBufferBytes - kLongestRecord);
  SOMETIMES(end_not_looked_for);
  SOMETIMES(after_a_name == 1 && !part.may_have_more());
  SOMETIMES(calls > 2);
}

// A reply with `room` bytes left, whose entries take three sizes in turn: what
// was asked of it.
class FakeReply {
 public:
  explicit FakeReply(size_t room)
      : left_(room),
        size_of_({Any32("a size"), Any32("another"), Any32("a third")}) {}

  size_t EntrySize(size_t name) {
    EXPECT_TRUE(name == asked_ && !full_);
    ++asked_;
    size_t size = size_of_[name % kSizes];
    if (size > left_) {
      full_ = true;
    } else {
      left_ -= size;
      ++fitting_;
    }
    return size;
  }
  size_t fitting() const { return fitting_; }
  bool full() const { return full_; }

 private:
  static constexpr size_t kSizes = 3;

  size_t left_;
  std::array<size_t, kSizes> size_of_;
  size_t asked_ = 0;
  size_t fitting_ = 0;
  bool full_ = false;
};

// A request probes the next names that its reply has room for, in order, and no
// more than kProbesOfOneRequest of them. For up to two unknown names more than
// that.
PROVED_TEST(ListingPartTest, ARequestProbesFewNames) {
  constexpr uint32_t kMostNames = 18;
  size_t unknown = Any32UpTo("unknown names", kMostNames);
  size_t room = Any32("room");
  FakeReply reply(room);

  size_t names = NamesToProbe(
      unknown, room, [&](size_t name) { return reply.EntrySize(name); });

  EXPECT_TRUE(names <= unknown && names <= kProbesOfOneRequest);
  EXPECT_TRUE(names == reply.fitting());
  EXPECT_TRUE(reply.full() || names == unknown || names == kProbesOfOneRequest);
  SOMETIMES(reply.full());
  SOMETIMES(names < unknown && !reply.full());
}

}  // namespace
}  // namespace dcfs
