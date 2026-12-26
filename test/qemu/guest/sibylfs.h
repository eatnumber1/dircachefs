// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// SibylFS (third_party/sibylfs) on any file system. It is an executable
// specification of POSIX file systems from 2015: fs_test_posix runs a script of
// system calls in a directory and prints the trace of what they returned, and
// fs_test_check says whether the specification allows that trace.
#ifndef TEST_QEMU_GUEST_SIBYLFS_H_
#define TEST_QEMU_GUEST_SIBYLFS_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// kNone: the checker said neither, of a trace it cannot parse for example.
enum class SibylfsVerdict { kAllowed, kRejected, kNone };

struct SibylfsResult {
  SibylfsVerdict verdict = SibylfsVerdict::kNone;
  // Unless it is kAllowed: the checker's first objection, or all it said.
  std::string reason = {};
};

// What fs_test_check's output says of the trace it was given.
SibylfsResult ReadSibylfsCheck(std::string_view output);

// The scripts of the suite that `selection` names, sorted. `members` are the
// paths in the suite's archive; the scripts are named as they are below its
// test-suite directory. `selection` is a comma-separated list of "adhoc", the
// scripts written by hand, and "K/N", every Nth of the generated ones from the
// Kth on, K below N. InvalidArgument for any other, and for one that selects
// nothing.
absl::StatusOr<std::vector<std::string>> SibylfsScripts(
    std::span<const std::string> members, std::string_view selection);

// The scripts that a list names: its lines but the comments (`#` first) and the
// empty ones.
std::vector<std::string> SibylfsListed(std::string_view list);

// By the script's name.
using SibylfsResults = absl::btree_map<std::string, SibylfsResult>;

// What of `results` is a surprise, one line each: a script that the
// specification rejects and neither list names, or that has no verdict. Then
// one line if fewer than half of the scripts are allowed: such a run says more
// of the guest than of the file system.
std::vector<std::string> SibylfsUnexpected(
    const SibylfsResults &results, std::span<const std::string> rejected_below,
    std::span<const std::string> rejected);

// The names of `listed` that ran and were allowed after all.
std::vector<std::string> SibylfsNowAllowed(const SibylfsResults &results,
                                           std::span<const std::string> listed);

struct SibylfsSuite {
  std::string posix;     // fs_test_posix
  std::string check;     // fs_test_check
  std::string accounts;  // sibylfs_accounts (sibylfs_accounts.h)
  std::string archive;   // the suite, a .tar.gz
  std::string work;      // a directory for the unpacked suite and the traces
};

// The suite as SIBYLFS_DATA (sibylfs_data.bzl) puts it in a guest's data files.
SibylfsSuite SibylfsInGuest();

// Runs the scripts that `selection` names, each in a new directory of
// `directory` that is removed after it. Puts the account commands of
// `suite.accounts` in /bin, since a script makes users and groups, and leaves
// only root and nobody in /etc/passwd and /etc/group, whatever was there.
absl::StatusOr<SibylfsResults> RunSibylfs(const SibylfsSuite &suite,
                                          std::string_view selection,
                                          std::string_view directory);

// The parts of RunSibylfs, for its own test. The commands and files, once:
absl::Status PrepareSibylfs(const SibylfsSuite &suite);
// Then the script in the file `script`, in the new directory `root`.
absl::StatusOr<SibylfsResult> RunSibylfsScript(const SibylfsSuite &suite,
                                               const std::string &script,
                                               const std::string &root);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SIBYLFS_H_
