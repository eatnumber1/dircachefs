// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How much one request of a listing asks of the backing filesystem: every other
// request waits for it, so it is what it needs for its own answer (russ,
// 2026-12-28: "No, read only what was asked").
#ifndef DCFS_LISTING_PART_H_
#define DCFS_LISTING_PART_H_

#include <cstddef>
#include <cstdint>
#include <optional>

#include "absl/functional/function_ref.h"

namespace dcfs {

// The bytes that each getdents64 of a listing has room for.
inline constexpr size_t kDirentBufferBytes = size_t{64} * 1024;

// The most names that one READDIR or READDIRPLUS probes, unless they are all
// gone: every other request waits for it, and on a disk each may be a seek.
// chosen: about as many as a reply of 4 KiB has room for, so that a program
// that reads by such buffers makes no more calls.
inline constexpr size_t kProbesOfOneRequest = 16;

// How one request reads one part of a directory's names, as one getdents64
// gives it.
//
// If that call left room for another name, the next one nearly always says that
// this was the end, for which it reads no disk: so it is made at once, once,
// and a directory of a few names is listed by one request. Not `alone`, where
// the attributes come with the names: the ones after these would be read
// without.
// Read, not pinned: a filesystem that gives less than fits has one request read
// two parts of its names.
class PartReading {
 public:
  // `before` is how many bytes of names the reading has already.
  PartReading(size_t before, bool alone) : bytes_(before), alone_(alone) {}

  // Whether the request makes another getdents64, after one that gave `got`
  // bytes of names (0: there are no more).
  bool ReadsOn(size_t got);

  // Once it makes no other, whether there may be more names.
  bool may_have_more() const { return may_have_more_; }

 private:
  size_t bytes_;
  bool alone_;
  bool read_on_ = false;
  bool may_have_more_ = true;
};

// How many of the next `unknown` names a request probes at once, whose reply
// has `room` bytes left: those that fit, by the size of each's entry.
size_t NamesToProbe(size_t unknown, size_t room,
                    absl::FunctionRef<size_t(size_t)> entry_size);

// A name that a reading of a directory met.
struct NameMet {
  uint64_t ino = 0;  // as the directory says
  // By the row that the name has: the inode number of the object that it leads
  // to, if it does, and whether it is a boundary's stub.
  std::optional<uint64_t> leads_to = std::nullopt;
  bool is_boundary = false;
  // Whether it may be of dcfs's own, or of the NFS client's: no name of the
  // directory to a program.
  bool may_be_hidden = false;
  bool may_be_the_clients = false;
  // Whether it may be of an object that no sync point has covered: its row
  // says so, and would not as a listed one (MayBeUnsynced in backing.cc).
  bool may_be_unsynced = false;
};

// What the reading makes of the row of a name that it met.
enum class RowOfNameMet {
  kStays,    // it is right as far as the reading says
  kListed,   // a listing may give the name with nobody looking at its object
  kUnknown,  // only a look at its object tells if a listing may give it
};
RowOfNameMet RowOf(const NameMet &name);

// How far a request has come with its listing.
struct ListingSoFar {
  // Of the names alone (READDIR), so that a listed one need not be probed.
  bool of_names = false;
  // The cache has every name of the directory, as a row.
  bool complete = false;
  // The request has read a part of the names.
  bool has_read = false;
  size_t probed = 0;      // how many names it has probed
  bool stopped = false;   // it can resolve no more: an interrupt, or a failure
  bool has_name = false;  // the reply has a name
  bool is_full = false;   // and no room for the next known one
  // The next name is unknown, and whether the reply has room for it.
  bool unknown_next = false;
  bool unknown_fits = false;
};

// What the request does next.
enum class ListingStep {
  kReadOn,  // reads another part of the names
  kProbe,   // probes the unknown names that are next
  kReply,   // replies what it has
  kFail,    // replies why it stopped
};
ListingStep NextStep(const ListingSoFar &listing);

}  // namespace dcfs

#endif  // DCFS_LISTING_PART_H_
