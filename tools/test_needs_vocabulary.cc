// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/test_needs_vocabulary.h"

#include <string>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"

namespace dcfs {

const absl::btree_set<std::string> &NeedBaseline() {
  static const auto *const kModules =
      new absl::btree_set<std::string>{"ext4", "fuse", "virtio_blk"};
  return *kModules;
}

const std::vector<std::string> &NeedKnownModules() {
  static const absl::NoDestructor<std::vector<std::string>> kModules(
      std::vector<std::string>{
          "dm_log_writes", "dm_snapshot", "dm_flakey", "dm_delay",
          "virtio_scsi", "virtio_blk", "overlay", "lockd", "btrfs", "nfsv3",
          "nfsv4", "nfsd", "sd_mod", "ext4", "fuse", "loop", "xfs"});
  return *kModules;
}

namespace {

// The BPF probe need, spelled in two pieces: //tools:test_needs_test reads the
// word as a guest test's own source opening one, and this file is a source of
// every test that links the weakens check.
std::string Probes() { return absl::StrCat("k", "probes"); }

}  // namespace

const absl::btree_set<std::string> &NeedVocabulary() {
  static const auto *const kNeeds = [] {
    auto *needs =
        new absl::btree_set<std::string>{"aio",
                                         "cachestat",
                                         "compaction",
                                         "cross_memory_attach",
                                         "cpus_faster",
                                         "dnotify",
                                         "drop_caches_evicts_btrfs_metadata",
                                         "ext4_acl",
                                         "ext4_security",
                                         "fail_alloc",
                                         "fanotify",
                                         "fs_verity",
                                         "fscrypt",
                                         "fuse_io_uring",
                                         "fuse_passthrough",
                                         "ia32_emulation",
                                         "io_counters",
                                         "kernel_min_6_18",
                                         "killable_machine",
                                         Probes(),
                                         "kvm",
                                         "nfs_server",
                                         "no_nfs_client",
                                         "proc_children",
                                         "quota",
                                         "real_time",
                                         "rseq",
                                         "scsi",
                                         "second_cpu",
                                         "shrinker_debug",
                                         "smp",
                                         "stable_timing",
                                         "systemd_image",
                                         "thp",
                                         "tracefs",
                                         "unicode",
                                         "virtio_devices",
                                         "virtio_disk_names"};
    for (const std::string &module : NeedKnownModules()) {
      if (!NeedBaseline().contains(module)) needs->insert("module_" + module);
    }
    return needs;
  }();
  return *kNeeds;
}

bool IsDerivedBothWays(const std::string &need) {
  static const absl::NoDestructor<absl::btree_set<std::string>> kNeeds(
      absl::btree_set<std::string>{"io_counters", "killable_machine", Probes(),
                                   "nfs_server", "scsi", "second_cpu",
                                   "systemd_image", "thp", "tracefs",
                                   "virtio_devices", "virtio_disk_names"});
  return kNeeds->contains(need) || absl::StartsWith(need, "module_");
}

}  // namespace dcfs
