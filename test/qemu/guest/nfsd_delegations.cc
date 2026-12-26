// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/nfsd_delegations.h"

#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/guest/kernel_release.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

constexpr std::string_view kRecallEvent = "nfsd_cb_recall";
constexpr std::string_view kSuperblockKey = "superblock: \"";
constexpr std::string_view kAccessKey = "access: ";
constexpr std::string_view kFilenameKey = "filename: \"";

// What follows the key found at `at` in `line`.
std::string_view AfterKey(std::string_view line, size_t at,
                          std::string_view key) {
  return line.substr(at + key.size());
}

// One line of a client's states that says "type: deleg":
// `access: w, superblock: "08:10:77", filename: "d0/b0"`.
absl::StatusOr<Delegation> ParseDelegation(std::string_view line) {
  size_t sb_at = line.find(kSuperblockKey);
  size_t access_at = line.find(kAccessKey);
  size_t name_at = line.find(kFilenameKey);
  if (access_at == std::string_view::npos ||
      (sb_at == std::string_view::npos) !=
          (name_at == std::string_view::npos)) {
    return InternalErrorBuilder() << "unreadable delegation: " << line;
  }
  Delegation d;
  std::string_view access = AfterKey(line, access_at, kAccessKey);
  d.access = std::string(access.substr(0, access.find_first_of(", }")));
  if (sb_at == std::string_view::npos) {
    // No file: the server took it from the delegation
    // (fs/nfsd/nfs4state.c:nfs4_show_deleg prints the file only while
    // nf->fi_deleg_file is set), which is going away; its inode is 0.
    return d;
  }
  std::string_view sb = AfterKey(line, sb_at, kSuperblockKey);
  sb = sb.substr(0, sb.find('"'));
  std::string_view name = AfterKey(line, name_at, kFilenameKey);
  d.name = std::string(name.substr(0, name.find('"')));
  if (!absl::SimpleAtoi(sb.substr(sb.rfind(':') + 1), &d.inode)) {
    return InternalErrorBuilder() << "unreadable delegation: " << line;
  }
  return d;
}

}  // namespace

absl::StatusOr<std::vector<Delegation>> ListDelegations(
    std::string_view clients_dir) {
  std::vector<Delegation> out;
  ASSIGN_OR_RETURN(std::vector<std::string> clients,
                   ListDirectory(std::string(clients_dir)));
  for (const std::string &client : clients) {
    ASSIGN_OR_RETURN(
        std::string states,
        ReadFileToString(absl::StrCat(clients_dir, "/", client, "/states")));
    for (std::string_view line : absl::StrSplit(states, '\n')) {
      if (!absl::StrContains(line, "type: deleg")) continue;
      ASSIGN_OR_RETURN(Delegation d, ParseDelegation(line));
      out.push_back(std::move(d));
    }
  }
  return out;
}

absl::StatusOr<std::vector<Delegation>> ListDelegationsButRoot(
    std::string_view clients_dir, std::string_view export_dir) {
  ASSIGN_OR_RETURN(std::vector<Delegation> all, ListDelegations(clients_dir));
  ASSIGN_OR_RETURN(struct stat root,
                   BackingFstatat(DirFd::kCwd, std::string(export_dir), 0));
  std::vector<Delegation> files;
  for (Delegation &d : all) {
    if (d.inode != root.st_ino) files.push_back(std::move(d));
  }
  return files;
}

absl::StatusOr<absl::btree_set<uint64_t>> RegularFilesHeld(
    std::string_view mount) {
  ASSIGN_OR_RETURN(struct stat nfs,
                   BackingFstatat(DirFd::kCwd, std::string(mount), 0));
  ASSIGN_OR_RETURN(std::vector<std::string> descriptors,
                   ListDirectory("/proc/self/fd"));
  absl::btree_set<uint64_t> held;
  for (const std::string &fd : descriptors) {
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::kCwd, absl::StrCat("/proc/self/fd/", fd), 0);
    if (st.ok() && S_ISREG(st->st_mode) && st->st_dev == nfs.st_dev) {
      held.insert(st->st_ino);
    }
  }
  return held;
}

absl::StatusOr<bool> NfsdDelegatesAWriteOnlyOpen() {
  constexpr int kMajor = 6;
  constexpr int kMinor = 17;
  return KernelIsAtLeast(kMajor, kMinor);
}

absl::Status NoteRecalls() {
  RETURN_IF_ERROR(NewInstance());
  return Write(
      TracefsPath(absl::StrCat("events/nfsd/", kRecallEvent, "/enable")), "1");
}

absl::Status NoRecallYet() {
  ASSIGN_OR_RETURN(std::string events, ReadFileToString(TracefsPath("trace")));
  if (!absl::StrContains(events, absl::StrCat(kRecallEvent, ":"))) {
    return absl::OkStatus();
  }
  return FailedPreconditionErrorBuilder()
         << "nfsd recalled a delegation, so that it may refuse any later one "
            "by chance:\n"
         << events;
}

}  // namespace dcfs
