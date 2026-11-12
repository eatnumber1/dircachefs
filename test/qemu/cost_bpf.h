// SPDX-License-Identifier: MIT
#ifndef TEST_QEMU_COST_BPF_H_
#define TEST_QEMU_COST_BPF_H_

// Shared userspace/BPF wire layout, compiled without libc for the BPF target.
enum CostOffset {
  kFileInode,
  kInodeSb,
  kSbDev,
  kInodeNumber,
  kInodeGeneration,
  kBioDevice,
  kDeviceNumber,
  kBioSize,
  kBioOp,
  kBioFlags,
  kBioBlkg,
  kBioPrivate,
  kBioEndIo,
  kBlkgBlkcg,
  kBlkcgCgroup,
  kCgroupKn,
  kKnId,
  kFileDentry,
  kDentryName,
  kNameLength,
  kNamePointer,
  kAccountedBit,
  kDiscardOp,
  kMetadataBit,
  kExt4IoEndInode,
  kBioVectors,
  kVectorPage,
  kPageMapping,
  kMappingHost,
  kInodeMode,
  kPageHead,
  kOffsetCount
};

struct CostConfig {
  unsigned long long cgroup;
  unsigned long long ext4_end_io;
  unsigned int offsets[kOffsetCount];
};

struct CostKey {
  unsigned int dev;
  unsigned int generation;
  unsigned long long inode;
  unsigned int read;
  unsigned int reserved;
};

struct CostSum {
  unsigned long long bytes;
  unsigned long long count;
};

struct CostName {
  unsigned long long shm;
  // Diagnostic basename cap, including NUL. The complete device/inode/
  // generation identity is independent of this possibly truncated label.
  // Collector policy: 128 bytes leaves room for CostKey and probe temporaries
  // within BPF's 512-byte stack (Linux v6.18.60,
  // Documentation/bpf/bpf_design_QA.rst:224, "How much stack space").
  char name[128];
};

// LD_IMM64 placeholders relocated to BPF_PSEUDO_MAP_FD by the small loader.
// instruction-set.rst, "64-bit immediate instructions" defines this encoding.
static const unsigned long long kCostMapConfig = 0x1122334455660001ULL;
static const unsigned long long kCostMapDevices = 0x1122334455660002ULL;
static const unsigned long long kCostMapNames = 0x1122334455660003ULL;
static const unsigned long long kCostMapSums = 0x1122334455660004ULL;
static const unsigned long long kCostMapErrors = 0x1122334455660005ULL;

#endif  // TEST_QEMU_COST_BPF_H_
