// SPDX-License-Identifier: MIT
#include "cost_bpf.h"

typedef unsigned long long u64;
typedef unsigned int u32;
typedef unsigned short u16;

// Linux include/uapi/linux/bpf.h, enum bpf_func_id and helper descriptions.
static void *(*const lookup)(void *, const void *) = (void *)1;
static long (*const update)(void *, const void *, const void *,
                            u64) = (void *)2;
static long (*const read_kernel)(void *, u32, const void *) = (void *)113;

#define INLINE static __attribute__((always_inline)) inline

// Every program returns zero: these are in-kernel aggregators, not perf
// samplers. The kprobe BPF return value suppresses perf record submission;
// neither a perf ring's capacity nor a sample reader controls execution.

INLINE void lost(void) {
  u32 zero = 0;
  u64 *errors = lookup((void *)kCostMapErrors, &zero);
  if (errors) __sync_fetch_and_add(errors, 1);
}

INLINE u64 pointer(u64 base, u32 offset) {
  u64 value = 0;
  if (read_kernel(&value, sizeof(value), (void *)(base + offset))) lost();
  return value;
}

INLINE u32 word(u64 base, u32 offset) {
  u32 value = 0;
  if (read_kernel(&value, sizeof(value), (void *)(base + offset))) lost();
  return value;
}

INLINE struct CostConfig *config(void) {
  u32 zero = 0;
  return lookup((void *)kCostMapConfig, &zero);
}

INLINE void add(struct CostKey *key, u64 bytes) {
  // Documentation/bpf/map_hash.rst, "Examples": atomic sums, no LRU
  // eviction. Unlike the illustrative example, handle *every* insert error.
  u64 *value = lookup((void *)kCostMapSums, key);
  if (value) {
    __sync_fetch_and_add(value, bytes);
    return;
  }
  long error = update((void *)kCostMapSums, key, &bytes, 1);  // BPF_NOEXIST
  if (!error) return;
  // EEXIST means another CPU initialized the entry. Entries are never deleted
  // during collection; one lookup resolves that race, without a retry loop.
  if (error == -17) {
    value = lookup((void *)kCostMapSums, key);
    if (value) {
      __sync_fetch_and_add(value, bytes);
      return;
    }
  }
  lost();  // Including E2BIG (full map), ENOMEM and failed race resolution.
}

INLINE struct CostKey identity(u64 inode, const struct CostConfig *c) {
  struct CostKey key = {};
  key.dev = word(pointer(inode, c->offsets[kInodeSb]), c->offsets[kSbDev]);
  key.inode = pointer(inode, c->offsets[kInodeNumber]);
  key.generation = word(inode, c->offsets[kInodeGeneration]);
  return key;
}

__attribute__((section("file_open"))) int on_file_open(u64 *regs) {
  struct CostConfig *c = config();
  if (!c) {
    lost();
    return 0;
  }
  // Linux arch/x86/include/asm/ptrace.h, pt_regs: di is the 15th u64.
  u64 file = regs[14];
  struct CostKey key = identity(pointer(file, c->offsets[kFileInode]), c);
  if (!lookup((void *)kCostMapDevices, &key.dev)) return 0;
  u64 name = pointer(file, c->offsets[kFileDentry]) + c->offsets[kDentryName];
  u32 length = word(name, c->offsets[kNameLength]);
  // Four literal bytes in SQLite's '-shm' suffix, independent of filename
  // delimiters, locale or the trace formatter's string truncation.
  if (length < 4) return 0;
  u32 suffix = word(pointer(name, c->offsets[kNamePointer]) + length - 4, 0);
  if (suffix != 0x6d68732d) return 0;
  u64 one = 1;
  if (update((void *)kCostMapNames, &key, &one, 0)) lost();  // BPF_ANY
  return 0;
}

__attribute__((section("bio_queue"))) int on_bio_queue(u64 *regs) {
  struct CostConfig *c = config();
  if (!c) {
    lost();
    return 0;
  }
  u64 bio = regs[14];
  u32 op = word(bio, c->offsets[kBioOp]);
  // Linux blk-cgroup.c, blk_cgroup_io_type: discard, then op_is_write.
  if (!(op & 1) || (op & 255) == c->offsets[kDiscardOp]) return 0;
  u16 flags = 0;
  if (read_kernel(&flags, sizeof(flags),
                  (void *)(bio + c->offsets[kBioFlags]))) {
    lost();
    return 0;
  }
  if (flags & (1U << c->offsets[kAccountedBit])) return 0;
  u64 cg = pointer(
      pointer(pointer(bio, c->offsets[kBioBlkg]), c->offsets[kBlkgBlkcg]),
      c->offsets[kBlkcgCgroup]);
  if (pointer(pointer(cg, c->offsets[kCgroupKn]), c->offsets[kKnId]) !=
      c->cgroup)
    return 0;
  struct CostKey key = {};
  key.dev =
      word(pointer(bio, c->offsets[kBioDevice]), c->offsets[kDeviceNumber]);
  if (!lookup((void *)kCostMapDevices, &key.dev)) return 0;
  u64 bytes = word(bio, c->offsets[kBioSize]);
  add(&key, bytes);  // inode zero is the raw per-device io.stat charge.
  if ((op & (1U << c->offsets[kMetadataBit])) ||
      pointer(bio, c->offsets[kBioEndIo]) != c->ext4_end_io)
    return 0;
  // fs/ext4/page-io.c io_submit_init_bio: ext4_end_bio's bi_private is
  // ext4_io_end. Its inode offset comes from the loaded module's split BTF,
  // so a changed ext4.h layout cannot silently attribute to a different key.
  key = identity(pointer(pointer(bio, c->offsets[kBioPrivate]),
                         c->offsets[kExt4IoEndInode]),
                 c);
  add(&key, bytes);
  return 0;
}
