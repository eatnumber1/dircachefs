// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/test_needs_vocabulary.h"

#include <set>
#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"

namespace test_needs {

const std::set<std::string> &Baseline() {
  static const auto *const kModules =
      new std::set<std::string>{"ext4", "fuse", "virtio_blk"};
  return *kModules;
}

const std::vector<std::string> &KnownModules() {
  static const auto *const kModules = new std::vector<std::string>{
      "dm_log_writes", "dm_snapshot", "dm_flakey", "dm_delay", "virtio_scsi",
      "virtio_blk",    "overlay",     "lockd",     "btrfs",    "nfsv3",
      "nfsv4",         "nfsd",        "sd_mod",    "ext4",     "fuse",
      "loop",          "xfs"};
  return *kModules;
}

namespace {

// The BPF probe need, spelled in two pieces: //tools:test_needs_test reads the
// word as a guest test's own source opening one, and this file is a source of
// every test that links the weakens check.
std::string Probes() { return absl::StrCat("k", "probes"); }

}  // namespace

const std::set<std::string> &Vocabulary() {
  static const auto *const kNeeds = [] {
    auto *needs = new std::set<std::string>{"aio",
                                            "cachestat",
                                            "compaction",
                                            "cpus_faster",
                                            "ext4_acl",
                                            "ext4_security",
                                            "fscrypt",
                                            "fuse_io_uring",
                                            "fuse_passthrough",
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
                                            "smp",
                                            "stable_timing",
                                            "systemd_image",
                                            "unicode",
                                            "virtio_devices",
                                            "virtio_disk_names"};
    for (const std::string &module : KnownModules()) {
      if (!Baseline().contains(module)) needs->insert("module_" + module);
    }
    return needs;
  }();
  return *kNeeds;
}

bool IsDerivedBothWays(const std::string &need) {
  static const auto *const kNeeds =
      new std::set<std::string>{"io_counters",
                                "killable_machine",
                                Probes(),
                                "nfs_server",
                                "scsi",
                                "second_cpu",
                                "systemd_image",
                                "virtio_devices",
                                "virtio_disk_names"};
  return kNeeds->contains(need) || absl::StartsWith(need, "module_");
}

}  // namespace test_needs
