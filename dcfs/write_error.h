// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_WRITE_ERROR_H_
#define DCFS_WRITE_ERROR_H_

#include <cstdint>

namespace dcfs {

// The kernel's rule for who is told that a file's data could not be written
// (lib/errseq.c, Linux v6.18), for the opens of one inode of dcfs, which share
// one backing descriptor: the kernel tells that once, where each program's own
// would be told. Every open that was there is told once, by its next fsync; one
// made after, if nobody had been told by then.
class WriteError {
 public:
  // Data could not be written, or dcfs has just been told so (errseq_set).
  void Fail(int error) {
    ++count_;
    told_ = false;
    error_ = error;
  }

  // What an open made now starts from (errseq_sample).
  uint64_t Sample() const { return told_ ? count_ : 0; }

  // What the fsync of an open that has got as far as `seen` would be told now.
  int Owed(uint64_t seen) const { return seen == count_ ? 0 : error_; }

  // What it is told, 0 if nothing; it has got to the end then
  // (errseq_check_and_advance).
  int Tell(uint64_t &seen) {
    if (seen == count_) return 0;
    seen = count_;
    told_ = true;
    return error_;
  }

  // The errno, if nobody has been told yet; else 0. (A close on NFS is told it
  // too, and catches no open up, fs/nfs/nfs4file.c:nfs4_file_flush, Linux
  // v6.18: so whoever serves a FLUSH there has to ask this, beside what the
  // shared descriptor's own close is told.)
  // Pinned: NfsFactsTest.EachCloseOfTwoOpensTellsTheError
  int Untold() const { return told_ ? 0 : error_; }

 private:
  // The failures there have been.
  uint64_t count_ = 0;
  bool told_ = false;
  int error_ = 0;
};

}  // namespace dcfs

#endif  // DCFS_WRITE_ERROR_H_
