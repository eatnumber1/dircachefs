// SPDX-License-Identifier: MIT OR GPL-2.0 OR PolyForm-Noncommercial-1.0.0
// Compiled into cost_bpf.c's "Dual MIT/GPL" BPF object and into its
// PolyForm loader; tri-licensed by russ's ruling (2026-12-07, row F1412),
// so a recipient may take it under any of the three (Main's reading;
// docs/rules/licenses/spdx-licenses.md).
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
  kPageHead,  // The offset of compound_head (6.x) or compound_info (7.x).
  kSbMagic,
  kOffsetCount
};

struct CostConfig {
  unsigned long long cgroup;
  unsigned long long ext4_end_io;
  // Whether kPageHead's word is a mask (head = page & word), not a pointer
  // plus one (head = word - 1); ChoosePageHead picks it.
  unsigned int page_head_mask;
  unsigned int offsets[kOffsetCount];
};

struct CostKey {
  unsigned int dev;
  unsigned int generation;
  unsigned long long inode;
  unsigned int read;
  // One for the syscall (VFS) meter's rows, zero for the block-layer (bio)
  // rows: the field names the meter, and the VFS rows live in kCostMapVfsSums
  // while the bio rows live in kCostMapSums.
  unsigned int vfs;
};

// The file identity a VFS entry probe stashes until the matching return probe
// fires, keyed by the thread's pid. The return probe knows read/write from
// which event it is attached to, so only the file identity is carried.
struct CostTask {
  unsigned int dev;
  unsigned int generation;
  unsigned long long inode;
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
static const unsigned long long kCostMapPerTask = 0x1122334455660006ULL;
// The VFS meter's rows get their own sums map so a full bio map cannot crowd
// out a VFS row and vice versa; the two meters no longer share kCostMapSums.
static const unsigned long long kCostMapVfsSums = 0x1122334455660007ULL;

#endif  // TEST_QEMU_COST_BPF_H_
