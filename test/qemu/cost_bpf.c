// SPDX-License-Identifier: MIT OR GPL-2.0
// Not PolyForm Noncommercial like the rest of dcfs (russ's ruling,
// 2026-12-04, row F1380): the program calls bpf_probe_read_kernel and
// bpf_probe_read_kernel_str (read_kernel and read_string below), which
// the kernel marks gpl_only, so cost_attribution_main.cc loads it as
// "Dual MIT/GPL", this header's licence. The kernel symbols, the release
// read and why it is never shipped: docs/rules/licenses/spdx-licenses.md.
#include "cost_bpf.h"

typedef unsigned long long u64;
typedef long long s64;
typedef unsigned int u32;
typedef unsigned short u16;

// Linux include/uapi/linux/bpf.h, enum bpf_func_id and helper descriptions.
static void *(*const lookup)(void *, const void *) = (void *)1;
static long (*const update)(void *, const void *, const void *,
                            u64) = (void *)2;
static long (*const delete_elem)(void *, const void *) = (void *)3;
static long (*const read_kernel)(void *, u32, const void *) = (void *)113;
static long (*const read_string)(void *, u32, const void *) = (void *)115;
static u64 (*const current_cgroup)(void) = (void *)80;
static u64 (*const current_pid_tgid)(void) = (void *)14;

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

// Read-side ownership is best effort: an unavailable mapping is explicitly
// unattributed, never an error in the existing write-budget collector.
INLINE u64 read_pointer(u64 base, u32 offset) {
  u64 value = 0;
  if (!base || read_kernel(&value, sizeof(value), (void *)(base + offset)))
    return 0;
  return value;
}

INLINE struct CostConfig *config(void) {
  u32 zero = 0;
  return lookup((void *)kCostMapConfig, &zero);
}

// Linux v6.18 include/uapi/asm-generic/errno-base.h: EEXIST (no libc here).
enum { kEexist = 17 };

INLINE void add(struct CostKey *key, u64 bytes) {
  // Documentation/bpf/map_hash.rst, "Examples": atomic sums, no LRU
  // eviction. Unlike the illustrative example, handle *every* insert error.
  struct CostSum *value = lookup((void *)kCostMapSums, key);
  if (value) {
    __sync_fetch_and_add(&value->bytes, bytes);
    __sync_fetch_and_add(&value->count, 1);
    return;
  }
  struct CostSum initial = {bytes, 1};
  long error = update((void *)kCostMapSums, key, &initial, 1);  // BPF_NOEXIST
  if (!error) return;
  // EEXIST means another CPU initialized the entry. Entries are never deleted
  // during collection; one lookup resolves that race, without a retry loop.
  if (error == -kEexist) {
    value = lookup((void *)kCostMapSums, key);
    if (value) {
      __sync_fetch_and_add(&value->bytes, bytes);
      __sync_fetch_and_add(&value->count, 1);
      return;
    }
  }
  lost();  // Including E2BIG (full map), ENOMEM and failed race resolution.
}

// The VFS meter's rows use the same atomic-sum logic but their own map, so a
// full bio map cannot crowd out a VFS row and vice versa. The map id is a
// literal in each lookup/update: the loader relocates only a direct LD_IMM64,
// so it cannot be passed as a parameter.
INLINE void add_vfs(struct CostKey *key, u64 bytes) {
  struct CostSum *value = lookup((void *)kCostMapVfsSums, key);
  if (value) {
    __sync_fetch_and_add(&value->bytes, bytes);
    __sync_fetch_and_add(&value->count, 1);
    return;
  }
  struct CostSum initial = {bytes, 1};
  long error =
      update((void *)kCostMapVfsSums, key, &initial, 1);  // BPF_NOEXIST
  if (!error) return;
  if (error == -kEexist) {
    value = lookup((void *)kCostMapVfsSums, key);
    if (value) {
      __sync_fetch_and_add(&value->bytes, bytes);
      __sync_fetch_and_add(&value->count, 1);
      return;
    }
  }
  lost();
}

INLINE struct CostKey identity(u64 inode, const struct CostConfig *c) {
  struct CostKey key = {};
  key.dev = word(pointer(inode, c->offsets[kInodeSb]), c->offsets[kSbDev]);
  key.inode = pointer(inode, c->offsets[kInodeNumber]);
  key.generation = word(inode, c->offsets[kInodeGeneration]);
  return key;
}

// A file on tmpfs has neither a name nor a per-file row: the reports drop its
// rows (SumVfsFiles: tmpfs has no device of its own), no bio is its own, and a
// harness that makes a new file at every write (the testonly daemon's
// counters, dcfs/testonly/cost_counter.cc) would otherwise fill the maps. The
// VFS meter's total still counts its calls. Only tmpfs: btrfs and the other
// filesystems of an anonymous device number keep both.
// include/uapi/linux/magic.h: TMPFS_MAGIC.
INLINE int on_tmpfs(u64 inode, const struct CostConfig *c) {
  return pointer(pointer(inode, c->offsets[kInodeSb]), c->offsets[kSbMagic]) ==
         0x01021994;
}

__attribute__((section("file_open"))) int on_file_open(u64 *regs) {
  struct CostConfig *c = config();
  if (!c) {
    lost();
    return 0;
  }
  // Linux arch/x86/include/asm/ptrace.h, pt_regs: di is the 15th u64.
  u64 file = regs[14];
  if (current_cgroup() != c->cgroup) return 0;
  u64 inode = pointer(file, c->offsets[kFileInode]);
  if (on_tmpfs(inode, c)) return 0;
  struct CostKey key = identity(inode, c);
  u64 name = pointer(file, c->offsets[kFileDentry]) + c->offsets[kDentryName];
  u32 length = word(name, c->offsets[kNameLength]);
  // Four literal bytes in SQLite's '-shm' suffix, independent of filename
  // delimiters, locale or the trace formatter's string truncation.
  struct CostName value = {};
  u64 text = pointer(name, c->offsets[kNamePointer]);
  if (length >= 4) value.shm = word(text + length - 4, 0) == 0x6d68732d;
  if (read_string(value.name, sizeof(value.name), (void *)text) < 0) lost();
  if (update((void *)kCostMapNames, &key, &value, 0)) lost();  // BPF_ANY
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
  if ((op & 255) != 0 && (!(op & 1) || (op & 255) == c->offsets[kDiscardOp]))
    return 0;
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
  key.read = (op & 255) == 0;
  key.dev =
      word(pointer(bio, c->offsets[kBioDevice]), c->offsets[kDeviceNumber]);
  if (!lookup((void *)kCostMapDevices, &key.dev)) return 0;
  u64 bytes = word(bio, c->offsets[kBioSize]);
  add(&key, bytes);  // inode zero is the raw per-device io.stat charge.
  if (key.read) {
    // ext4_mpage_readpages (Linux v6.18.60 fs/ext4/readpage.c)
    // builds a bio from one inode's folios. DM's __map_bio replaces end_io
    // (drivers/md/dm.c), so use page ownership, not the callback.
    if ((op & (1U << c->offsets[kMetadataBit])) || !bytes) return 0;
    u64 page = read_pointer(read_pointer(bio, c->offsets[kBioVectors]),
                            c->offsets[kVectorPage]);
    // include/linux/page-flags.h, _compound_head: bit 0 of the word marks
    // a tail. Linux v6.18.60: the rest is the head's address, head =
    // word - 1. Linux v7.3.9 with compound_info_has_mask(): the rest is a
    // mask, head = page & word (bit 0 of page is clear). The loader says
    // which (ChoosePageHead).
    u64 head = read_pointer(page, c->offsets[kPageHead]);
    if (head & 1) page = c->page_head_mask ? page & head : head - 1;
    u64 mapping = read_pointer(page, c->offsets[kPageMapping]);
    // include/linux/page-flags.h (Linux v6.18.60), FOLIO_MAPPING_FLAGS:
    // anonymous/KSM mappings are tagged, not address_space pointers.
    if (!mapping || (mapping & 3)) return 0;
    u64 inode = read_pointer(mapping, c->offsets[kMappingHost]);
    u16 mode = 0;
    if (read_kernel(&mode, sizeof(mode),
                    (void *)(inode + c->offsets[kInodeMode]))) {
      return 0;
    }
    // UAPI stat.h S_IFMT/S_IFREG: block-device page cache is metadata,
    // not the backing or database file whose lookup caused that I/O.
    if ((mode & 0170000) != 0100000) return 0;
    key = identity(inode, c);
    key.read = 1;
    add(&key, bytes);
    return 0;
  }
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

// include/uapi/linux/bpf.h (Linux v6.18), BPF_FUNC_get_current_pid_tgid
// packs tgid:u32, pid:u32; the stash is keyed by the thread's pid alone.
static const u64 kPidMask = 0xFFFFFFFFULL;

// The VFS meter counts what the syscall returned, not what it asked for: a
// short read is its actual bytes, and a negative (error) return is a counted
// call of 0 bytes. The total row is the meter's own key (no device, no
// inode); the per-file row reuses the bio attribution's (dev, inode,
// generation) identity.
INLINE void vfs_add(u64 *regs, struct CostTask *task, u64 pid, u32 read) {
  s64 ret = (s64)regs[10];  // arch/x86/include/asm/ptrace.h (Linux v6.18),
                            // pt_regs ax, the 11th u64.
  u64 bytes = ret < 0 ? 0 : (u64)ret;
  struct CostKey total = {};
  total.read = read;
  total.vfs = 1;
  add_vfs(&total, bytes);
  if (task->inode != 0) {
    struct CostKey key = {};
    key.dev = task->dev;
    key.generation = task->generation;
    key.inode = task->inode;
    key.read = read;
    key.vfs = 1;
    add_vfs(&key, bytes);
  }
  if (delete_elem((void *)kCostMapPerTask, &pid)) lost();
}

// One entry probe on vfs_read/vfs_write and their vectored twins: the four
// syscalls' common funnel (Linux v6.18 fs/read_write.c), reached
// exactly once per call. read_code (fs/exec.c) also calls vfs_read but
// compiles only for BINFMT_FLAT/ELF_FDPIC, neither set in the x86_64 guest.
// It stashes the file identity per thread: a thread's calls are the only
// nesting the pair follows and it cannot exit between entry and return, so
// its pid is unique among the stashes. BPF_ANY overwrites a stale stash (a
// task in the cgroup at entry that left the cgroup by return), so a leftover
// entry never fails the meter; the return probe skips a missing stash for the
// same reason.
__attribute__((section("vfs_entry"))) int on_vfs_entry(u64 *regs) {
  struct CostConfig *c = config();
  if (!c) {
    lost();
    return 0;
  }
  u64 file = regs[14];  // arch/x86/include/asm/ptrace.h (Linux v6.18),
                        // pt_regs di, the 15th u64.
  if (current_cgroup() != c->cgroup) return 0;
  u64 inode = pointer(file, c->offsets[kFileInode]);
  // Per-file rows are for regular files, as the bio meter's are (UAPI stat.h
  // S_IFMT/S_IFREG). A pipe, socket or other anonymous inode is a fresh
  // identity per open that no name labels, so a row for each would grow with
  // the number of them a workload makes (a shell pipeline's pipes) and fill
  // the map. Inode zero keeps the call in the total row only (vfs_add).
  u16 mode = 0;
  if (read_kernel(&mode, sizeof(mode),
                  (void *)(inode + c->offsets[kInodeMode])))
    lost();
  struct CostTask task = {};
  if ((mode & 0170000) == 0100000) {
    if (!on_tmpfs(inode, c)) {
      struct CostKey key = identity(inode, c);
      task.dev = key.dev;
      task.inode = key.inode;
      task.generation = key.generation;
    }
  }
  u64 pid = current_pid_tgid() & kPidMask;
  if (update((void *)kCostMapPerTask, &pid, &task, 0)) lost();  // BPF_ANY
  return 0;
}

// The return probes read the return value and drop the stashed entry. The
// cgroup check precedes the lookup so a return from outside the cgroup is
// skipped, not a missed-entry error. A missing stash is not an error either:
// the entry probe stashes only for a task already in the cgroup, so a task
// that migrates in mid-call (the cgroup.procs write that starts the test)
// returns with none, and its call is not the cgroup's to count. A real miss
// is caught where it happens: a full stash map at entry, a kprobe the kernel
// could not install. mmap'd access (SQLite -shm) is not a read or write call
// and is never counted here. `read` names the direction: 1 for the vfs_read
// and vfs_readv returns, 0 for the write pair.
INLINE void vfs_return(u64 *regs, u32 read) {
  struct CostConfig *c = config();
  if (!c) {
    lost();
    return;
  }
  if (current_cgroup() != c->cgroup) return;
  u64 pid = current_pid_tgid() & kPidMask;
  struct CostTask *task = lookup((void *)kCostMapPerTask, &pid);
  if (!task) return;  // The entry was outside the cgroup; nothing to count.
  vfs_add(regs, task, pid, read);
}

__attribute__((section("vfs_read_return"))) int on_vfs_read_return(u64 *regs) {
  vfs_return(regs, 1);
  return 0;
}

__attribute__((section("vfs_write_return"))) int on_vfs_write_return(
    u64 *regs) {
  vfs_return(regs, 0);
  return 0;
}
