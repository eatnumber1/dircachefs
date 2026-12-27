// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_STRESS_CHECKS_H_
#define TEST_QEMU_GUEST_STRESS_CHECKS_H_

// What stress_test.cc judges a run of xfstests' fsx and fsstress by. Its host
// test (stress_checks_test.cc) feeds it damaged trees and logs.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The tree at `root`, a line of text for each thing compared: what `testutil`
// names-dump prints (each name, sorted, with its type, mode, link count, owner,
// size, symlink target, device numbers and xattrs, in hex), then each object's
// mtime and ctime, and the checksum of each regular file's contents.
//
// Left out: atime, directory sizes, st_blocks, inode numbers and generations,
// and names that are absent (a listing that lacks one shows it).
absl::StatusOr<std::vector<std::string>> TreeDigest(std::string_view testutil,
                                                    std::string_view root);

// OK if the digests are the same and not of an empty tree, since a run that
// made nothing proves nothing; otherwise the first lines that differ.
absl::Status SameTree(std::span<const std::string> served,
                      std::span<const std::string> backing);

// OK if both files can be read and hold the same bytes.
absl::Status SameContents(std::string_view a, std::string_view b);

// OK if fsx's output says that it completed all `operations`.
absl::Status FsxCompleted(std::string_view output, int64_t operations);

// The features that fsx turned off ("... <feature>, disabling!"), sorted, each
// once.
std::vector<std::string> FsxDisabled(std::string_view output);

// How often each operation of `fsstress -v` ended with each errno, 0 for a
// success.
using FsstressResults = absl::btree_map<std::pair<std::string, int>, int64_t>;
FsstressResults ReadFsstressLog(std::string_view log);

// OK if each of creat, mkdir, link, symlink, rename, unlink and write
// succeeded at least `least` times (fsstress exits 0 whatever they returned),
// aread, awrite and one of io_uring's at least once (fsstress drops io_uring's
// without a word when it cannot have a queue), and none failed with EIO.
absl::Status FsstressWorked(const FsstressResults &results, int64_t least);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_STRESS_CHECKS_H_
