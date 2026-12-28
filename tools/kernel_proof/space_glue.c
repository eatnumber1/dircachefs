// SPDX-License-Identifier: GPL-2.0-only
// Compiled as a file of the kernel (kernel_bitcode.bzl), with its headers and
// its flags: the entry to fallocate and copy_file_range for the proof of the
// stand-ins, and what lies below fs/open.c and fs/read_write.c, which the proof
// does not take from the kernel: the file system, the copy by a read and a
// write (fs/splice.c), and signals.

#include <linux/cred.h>
#include <linux/err.h>
#include <linux/falloc.h>
#include <linux/fdtable.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/init_task.h>
#include <linux/percpu-rwsem.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/splice.h>
#include <linux/syscalls.h>
#include <linux/version.h>

// These two read what the ones above define.
// clang-format off
#include <asm/host_ops.h>
#include <asm/thread_info.h>
// clang-format on

#include "dcfs_space_glue.h"

/* The files' places in `inodes`, `files` and among the descriptors. */
enum { IN, OUT, FILES };
/* space_calls.h: CopyFrom, CopyWay */
enum { SAME_FILE, SAME_FILE_SYSTEM, SAME_TYPE, ANOTHER_TYPE };
enum { READ_AND_WRITE, CLONE, OWN, WAYS };

static struct KernelProofSpace state;
static struct KernelProofSpaceDone done;
static struct super_block filesystems[FILES];
static struct inode inodes[FILES];
static struct dentry dentries[FILES];
static struct file files[FILES];
static unsigned int freezers[SB_FREEZE_LEVELS];

static long allocate(struct file *file, int mode, loff_t offset,
                     loff_t length) {
  done.allocations++;
  done.of_the_files = file == &files[OUT];
  done.mode = mode;
  done.offset = offset;
  done.length = length;
  return state.refusal;
}

static ssize_t moved(struct file *in, loff_t from, struct file *out, loff_t to,
                     u64 bytes) {
  struct inode *inode = file_inode(out);

  if (!bytes) return 0;
  done.of_the_files = in == &files[IN] && out == &files[OUT];
  done.from = from;
  done.to = to;
  done.bytes = bytes;
  if (to + (loff_t)bytes > i_size_read(inode)) {
    i_size_write(inode, to + bytes);
  }
  return bytes;
}

static ssize_t copy(struct file *in, loff_t from, struct file *out, loff_t to,
                    size_t length, unsigned int flags) {
  if (state.refusal) return state.refusal;
  return moved(in, from, out, to, min_t(u64, state.taken, length));
}

/* Of a file system of another type. */
static ssize_t another_copy(struct file *in, loff_t from, struct file *out,
                            loff_t to, size_t length, unsigned int flags) {
  return -EIO;
}

static loff_t share(struct file *in, loff_t from, struct file *out, loff_t to,
                    loff_t length, unsigned int flags) {
  if (state.shared <= 0) return state.shared;
  done.shared = 1;
  return moved(in, from, out, to, min_t(u64, state.shared, length));
}

ssize_t do_splice_direct(struct file *in, loff_t *from, struct file *out,
                         loff_t *to, size_t length, unsigned int flags) {
  return copy(in, *from, out, *to, length, flags);
}

static const struct file_operations operations[WAYS] = {
    [READ_AND_WRITE] = {.fallocate = allocate},
    [CLONE] = {.fallocate = allocate, .remap_file_range = share},
    [OWN] = {.fallocate = allocate, .copy_file_range = copy},
};
static const struct file_operations of_another_type = {
    .copy_file_range = another_copy,
};
/* A file system without fallocate. */
static const struct file_operations without = {};

int send_sig(int signal, struct task_struct *to, int from_the_kernel) {
  done.signalled |= signal == SIGXFSZ && to == current;
  return 0;
}

unsigned long kernel_proof_copy_to_user(void __user *to, const void *from,
                                        unsigned long length) {
  __builtin_memcpy((void *)to, from, length);
  return 0;
}

int __cond_resched(void) { return 0; }

static void *host_memcpy(void *to, const void *from, unsigned long size) {
  return __builtin_memcpy(to, from, size);
}
static void *host_memset(void *to, int byte, unsigned long size) {
  return __builtin_memset(to, byte, size);
}
static struct lkl_host_operations host = {
    .memcpy = host_memcpy,
    .memset = host_memset,
};
struct lkl_host_operations *lkl_ops = &host;

/* The kernel's linker script lays this out. */
static struct thread_info boot_thread_info = INIT_THREAD_INFO(init_task);

static void begin_file(int at, const struct KernelProofSpaceFile *from,
                       struct inode *inode, struct super_block *filesystem) {
  struct file *file = &files[at];

  filesystem->s_maxbytes = from->most;
  inode->i_mode = S_IFREG;
  inode->i_sb = filesystem;
  inode->i_mapping = &inode->i_data;
  inode->i_data.host = inode;
  inode->i_size = from->size;
  inode->i_flags = (from->append_only ? S_APPEND : 0) |
                   (from->immutable ? S_IMMUTABLE : 0) |
                   (from->swap ? S_SWAPFILE : 0);

  dentries[at].d_sb = filesystem;
  dentries[at].d_inode = inode;
  /* As fs/open.c:do_dentry_open. */
  file->f_op = &operations[state.way];
  file->f_mode = FMODE_LSEEK | FMODE_PREAD | FMODE_PWRITE | FMODE_NONOTIFY;
  if (from->reads) file->f_mode |= FMODE_READ | FMODE_CAN_READ;
  if (from->writes) file->f_mode |= FMODE_WRITE | FMODE_CAN_WRITE;
  file->f_flags = (from->appends ? O_APPEND : 0) | O_LARGEFILE;
  file->f_mapping = &inode->i_data;
  file->f_inode = inode;
  *(struct dentry **)&file->f_path.dentry = &dentries[at];
  rcu_assign_pointer(init_files.fd_array[at], file);
}

void kernel_proof_begin(const struct KernelProofSpace *all) {
  int at;
  int level;

  _current_thread_info = &boot_thread_info;
  state = *all;
  current->signal->rlim[RLIMIT_FSIZE].rlim_cur = state.limit;

  /* Nobody freezes them. */
  for (at = 0; at < FILES; at++)
    for (level = 0; level < SB_FREEZE_LEVELS; level++)
      filesystems[at].s_writers.rw_sem[level].read_count =
          (unsigned int __percpu *)&freezers[level];

  begin_file(IN, &state.in, &inodes[state.where == SAME_FILE ? OUT : IN],
             &filesystems[state.where <= SAME_FILE_SYSTEM ? OUT : IN]);
  begin_file(OUT, &state.out, &inodes[OUT], &filesystems[OUT]);
  if (state.where == ANOTHER_TYPE) files[IN].f_op = &of_another_type;
  if (!state.allocates) files[OUT].f_op = &without;
}

/* What SYSCALL_DEFINEx (include/linux/syscalls.h) defines for each. */
long __se_sys_fallocate(long descriptor, long mode, long offset, long length);
long __se_sys_copy_file_range(long in, long from, long out, long to,
                              long length, long flags);

int64_t kernel_proof_fallocate(int32_t mode, int64_t offset, int64_t length) {
  return __se_sys_fallocate(OUT, mode, offset, length);
}
int64_t kernel_proof_copy_file_range(int64_t from, int64_t to, uint64_t count,
                                     uint32_t flags) {
  loff_t places[FILES] = {from, to};

  return __se_sys_copy_file_range(IN, (long)&places[IN], OUT,
                                  (long)&places[OUT], count, flags);
}

void kernel_proof_read(struct KernelProofSpaceDone *all) {
  *all = done;
  all->size = i_size_read(&inodes[OUT]);
}
