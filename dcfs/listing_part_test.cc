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
using ::bedrock::Any64;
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

// Whatever a name's row was and the directory says of it: a name that a program
// must not see is not given unprobed, a row that another object may have taken
// does not stay, one that says that its object may not be synced is not lost,
// and nothing is probed that need not be.
PROVED_TEST(ListingPartTest, ANameMetHasTheRowThatTheReadingShows) {
  NameMet name = {.ino = Any64("inode number"),
                  .is_boundary = Either("a boundary's stub"),
                  .may_be_hidden = Either("may be dcfs's own"),
                  .may_be_the_clients = Either("may be the NFS client's"),
                  .may_be_unsynced = Either("may be not synced")};
  if (Either("leads to an object")) {
    name.leads_to = Either("this one") ? name.ino : Any64("its number");
  }
  bool is_right = name.is_boundary ||
                  (name.leads_to.has_value() && *name.leads_to == name.ino);

  RowOfNameMet row = RowOf(name);

  bool stays = row == RowOfNameMet::kStays;
  bool listed = row == RowOfNameMet::kListed;
  bool unknown = row == RowOfNameMet::kUnknown;
  EXPECT_TRUE(stays == is_right);
  EXPECT_TRUE(!listed || !name.may_be_hidden);
  EXPECT_TRUE(!listed || !name.may_be_the_clients);
  EXPECT_TRUE(!listed || !name.may_be_unsynced);
  EXPECT_TRUE(!unknown || name.may_be_hidden || name.may_be_the_clients ||
              name.may_be_unsynced);
  SOMETIMES(stays && !name.is_boundary);
  SOMETIMES(listed && name.leads_to.has_value());
  SOMETIMES(unknown);
}

// Wherever a request is with its listing: it never says that this is the end
// (an empty reply) with a name to come, unless the reply has no room for even
// one; reads another part only for want of a name to give; probes no name that
// the next part may list, nor many; and goes on while it has room for more.
PROVED_TEST(ListingPartTest, ARequestDoesNoMoreThanItsReplyNeeds) {
  ListingSoFar listing = {.of_names = Either("of the names alone"),
                          .complete = Either("every name has a row"),
                          .has_read = Either("has read a part"),
                          .probed = Any32("names probed"),
                          .stopped = Either("stopped"),
                          .has_name = Either("has a name"),
                          .is_full = Either("is full"),
                          .unknown_next = Either("an unknown name is next"),
                          .unknown_fits = Either("it fits")};
  bool at_the_end = listing.complete && !listing.unknown_next;
  bool no_room =
      listing.is_full || (listing.unknown_next && !listing.unknown_fits);
  // (A full reply with no name has no next one that is unknown.)
  bool still_reads = listing.of_names && !listing.complete;
  bool waits_for_a_part = still_reads && !listing.is_full &&
                          (listing.has_name || !listing.has_read);

  bool few_probed = listing.probed < kProbesOfOneRequest;
  bool goes_on = !listing.stopped && !still_reads && listing.unknown_next &&
                 listing.unknown_fits && few_probed;

  ListingStep step = NextStep(listing);

  bool reads = step == ListingStep::kReadOn;
  bool probes = step == ListingStep::kProbe;
  bool replies = step == ListingStep::kReply;
  EXPECT_TRUE(!replies || listing.has_name || at_the_end || no_room);
  EXPECT_TRUE(!reads || (!listing.has_name && !listing.complete));
  EXPECT_TRUE(!reads || !listing.unknown_next || !listing.has_read);
  EXPECT_TRUE(!probes || (listing.unknown_next && listing.unknown_fits));
  EXPECT_TRUE(!probes || !waits_for_a_part);
  EXPECT_TRUE(!probes || !listing.has_name || few_probed);
  EXPECT_TRUE(!goes_on || probes);
  EXPECT_TRUE(!listing.stopped || (!reads && !probes));
  EXPECT_TRUE((step == ListingStep::kFail) ==
              (listing.stopped && !listing.has_name));
  SOMETIMES(reads && listing.unknown_next);
  SOMETIMES(probes && still_reads);
  SOMETIMES(replies && !listing.has_name);
}

}  // namespace
}  // namespace dcfs
