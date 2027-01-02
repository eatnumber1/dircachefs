// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/listing_part.h"

#include <dirent.h>
#include <linux/limits.h>

#include <cstddef>
#include <cstdint>
#include <utility>

#include "absl/functional/function_ref.h"

namespace dcfs {

bool PartReading::ReadsOn(size_t got) {
  // "." and ".." take three words each. A part that may be only those has no
  // name to give, so the request reads on.
  constexpr size_t kDotsBytes = 6 * sizeof(uint64_t);
  constexpr size_t kLongestRecord =
      offsetof(struct dirent64, d_name) + NAME_MAX + 1;
  if (got == 0) {
    may_have_more_ = false;
    return false;
  }
  bytes_ += got;
  if (bytes_ <= kDotsBytes) return true;
  if (alone_ || std::exchange(read_on_, true)) return false;
  return kDirentBufferBytes - got >= kLongestRecord;
}

size_t NamesToProbe(size_t unknown, size_t room,
                    absl::FunctionRef<size_t(size_t)> entry_size) {
  size_t names = 0;
  while (names < unknown && names < kProbesOfOneRequest) {
    size_t size = entry_size(names);
    if (size > room) break;
    room -= size;
    ++names;
  }
  return names;
}

RowOfNameMet RowOf(const NameMet &name) {
  if (name.is_boundary || name.leads_to == name.ino) {
    return RowOfNameMet::kStays;
  }
  if (name.may_be_hidden || name.may_be_the_clients || name.may_be_unsynced) {
    return RowOfNameMet::kUnknown;
  }
  return RowOfNameMet::kListed;
}

namespace {

// An empty reply would be the end, so a request with no name to give reads on.
// Where the next name is unknown, the next part is likely to have it, as the
// rows are in the order of the parts, and lists it: then a listing of the names
// alone need not probe it. One part is enough to see.
bool ReadsOnFirst(const ListingSoFar &listing) {
  if (listing.has_name || listing.is_full || listing.complete) return false;
  return !listing.unknown_next || (listing.of_names && !listing.has_read);
}

}  // namespace

ListingStep NextStep(const ListingSoFar &listing) {
  if (listing.stopped) {
    return listing.has_name ? ListingStep::kReply : ListingStep::kFail;
  }
  if (ReadsOnFirst(listing)) return ListingStep::kReadOn;
  if (!listing.unknown_next || !listing.unknown_fits) {
    return ListingStep::kReply;
  }
  if (!listing.has_name) return ListingStep::kProbe;
  // (The next request reads the part that may list the name.)
  if (listing.of_names && !listing.complete) return ListingStep::kReply;
  return listing.probed < kProbesOfOneRequest ? ListingStep::kProbe
                                              : ListingStep::kReply;
}

}  // namespace dcfs
