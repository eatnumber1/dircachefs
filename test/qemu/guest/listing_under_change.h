// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What one open directory lists while its names change between two calls of
// getdents64: the kernel fact that a reading of a directory which outlives an
// interrupted request rests on (row F3120).
#ifndef DCFS_TEST_QEMU_GUEST_LISTING_UNDER_CHANGE_H_
#define DCFS_TEST_QEMU_GUEST_LISTING_UNDER_CHANGE_H_

#include <cstddef>
#include <string>
#include <string_view>

namespace dcfs {

// One directory and what happens to it while it is read.
struct ListingShape {
  std::string_view name;
  int kept = 0;          // names that nobody changes
  int going = 0;         // names that are there at first, and may go
  size_t buffer = 0;     // bytes for a getdents64
  int steps = 0;         // the calls that changes follow
  int made_a_step = 0;   // names made after each of them
  int gone_a_step = 0;   // names of `going` removed after each of them
  int moved_a_step = 0;  // names of `going` renamed after each of them
  // Names of `going` removed and made again. They may come twice: xfs gives
  // such a name a new place, which can be ahead of the reader; so does btrfs,
  // but there an open directory ends at the last place it had when it was
  // opened (fs/btrfs/inode.c:btrfs_opendir), and an NFS server opens it for
  // each call.
  int remade_a_step = 0;
  bool drop_caches = false;  // whether the caches are dropped after a call too
};

// Makes the directory of `shape` in `make_in`, and lists it in `list_in` by one
// descriptor while names of it are made, removed and renamed in `change_in`:
// three paths of one directory, which differ if a server and its client have
// it. Expects each kept name exactly once.
void ExpectKeptNamesOnce(const ListingShape &shape, const std::string &make_in,
                         const std::string &list_in,
                         const std::string &change_in);

// ExpectKeptNamesOnce for each shape: directories that grow from the smallest
// form of a file system, ones that shrink to it, and ones that do neither.
void ExpectKeptNamesOnceInEachShape(const std::string &make_in,
                                    const std::string &list_in,
                                    const std::string &change_in);

}  // namespace dcfs

#endif  // DCFS_TEST_QEMU_GUEST_LISTING_UNDER_CHANGE_H_
