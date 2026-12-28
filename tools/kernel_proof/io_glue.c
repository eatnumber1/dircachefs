// SPDX-License-Identifier: GPL-2.0-only
// Compiled as a file of the kernel (kernel_bitcode.bzl), with its headers and
// its flags: the entry to pread, pwrite and pwritev2 for the proof of the
// stand-ins, and what lies below fs/read_write.c and lib/iov_iter.c, which the
// proof does not take from the kernel: the pages, a file system that keeps to
// the kernel's common checks, its sync, and signals.

#include <linux/cred.h>
#include <linux/err.h>
#include <linux/fdtable.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/init_task.h>
#include <linux/percpu-rwsem.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/syscalls.h>
#include <linux/uio.h>
#include <linux/version.h>

// These two read what the ones above define.
// clang-format off
#include <asm/host_ops.h>
#include <asm/thread_info.h>
// clang-format on

#include "dcfs_io_glue.h"

static struct KernelProofIo state;
static struct KernelProofIoDone done;
static struct super_block filesystem;
static struct inode inode;
static struct dentry dentry;
static struct file file;
static unsigned int freezers[SB_FREEZE_LEVELS];

/* The caller's memory: only its address is looked at. */
static char memory[1];

/* The bytes that the file system takes or gives, of what it is asked for. */
static ssize_t move(struct kiocb *call, struct iov_iter *bytes, u64 most) {
  u64 moved = min3(state.taken, (u64)iov_iter_count(bytes), most);

  done.of_the_caller =
      iter_iov_addr(bytes) == (void __user *)memory && bytes->iov_offset == 0;
  done.place = call->ki_pos;
  done.bytes = moved;
  call->ki_pos += moved;
  bytes->count -= moved;
  return moved;
}

/* As mm/filemap.c:filemap_read, but for the pages. */
static ssize_t read_iter(struct kiocb *call, struct iov_iter *to) {
  loff_t size = i_size_read(&inode);

  if (!iov_iter_count(to) || call->ki_pos >= size) return 0;
  if (state.refusal) return state.refusal;
  return move(call, to, size - call->ki_pos);
}

/* As mm/filemap.c:generic_file_write_iter, but for the pages. */
static ssize_t write_iter(struct kiocb *call, struct iov_iter *from) {
  ssize_t taken = generic_write_checks(call, from);

  if (taken <= 0) return taken;
  if (state.refusal) return state.refusal;
  taken = move(call, from, U64_MAX);
  if (taken <= 0) return taken;
  if (call->ki_pos > i_size_read(&inode)) i_size_write(&inode, call->ki_pos);
  return generic_write_sync(call, taken);
}

int vfs_fsync_range(struct file *of, loff_t from, loff_t to, int data_alone) {
  if (state.sync_refusal) return state.sync_refusal;
  done.synced = of == &file && from <= done.place &&
                to >= done.place + (loff_t)done.bytes - 1;
  done.data_alone = data_alone != 0;
  return 0;
}

static const struct file_operations operations = {
    .read_iter = read_iter,
    .write_iter = write_iter,
};

int send_sig(int signal, struct task_struct *to, int from_the_kernel) {
  done.signalled |= signal == SIGXFSZ && to == current;
  return 0;
}

/* (Of pwritev2, no memory for its one iovec: nothing is freed.) */
void kfree(const void *object) {}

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

void kernel_proof_begin(const struct KernelProofIo *all) {
  int at;

  _current_thread_info = &boot_thread_info;
  state = *all;
  current->signal->rlim[RLIMIT_FSIZE].rlim_cur = state.limit;

  filesystem.s_maxbytes = state.most;
  /* Nobody freezes it. */
  for (at = 0; at < SB_FREEZE_LEVELS; at++)
    filesystem.s_writers.rw_sem[at].read_count =
        (unsigned int __percpu *)&freezers[at];
  inode.i_mode = S_IFREG;
  inode.i_sb = &filesystem;
  inode.i_mapping = &inode.i_data;
  inode.i_data.host = &inode;
  inode.i_size = state.size;
  inode.i_flags = (state.append_only ? S_APPEND : 0) |
                  (state.swap ? S_SWAPFILE : 0) |
                  (state.written_through ? S_SYNC : 0);

  dentry.d_sb = &filesystem;
  dentry.d_inode = &inode;
  /* As fs/open.c:do_dentry_open. */
  file.f_op = &operations;
  file.f_mode = FMODE_LSEEK | FMODE_PREAD | FMODE_PWRITE | FMODE_NONOTIFY;
  if (state.reads) file.f_mode |= FMODE_READ | FMODE_CAN_READ;
  if (state.writes) file.f_mode |= FMODE_WRITE | FMODE_CAN_WRITE;
  file.f_flags = state.status | O_LARGEFILE;
  file.f_mapping = &inode.i_data;
  file.f_inode = &inode;
  *(struct dentry **)&file.f_path.dentry = &dentry;
  file.f_iocb_flags = iocb_flags(&file);
  rcu_assign_pointer(init_files.fd_array[0], &file);
}

/* What SYSCALL_DEFINEx (include/linux/syscalls.h) defines for each. */
long __se_sys_pread64(long descriptor, long buffer, long count, long offset);
long __se_sys_pwrite64(long descriptor, long buffer, long count, long offset);
long __se_sys_pwritev2(long descriptor, long vectors, long length, long low,
                       long high, long flags);

int64_t kernel_proof_pread(uint64_t count, int64_t offset) {
  return __se_sys_pread64(0, (long)memory, count, offset);
}
int64_t kernel_proof_pwrite(uint64_t count, int64_t offset) {
  return __se_sys_pwrite64(0, (long)memory, count, offset);
}
int64_t kernel_proof_pwritev2(uint64_t count, int64_t offset, uint32_t flags) {
  struct iovec all = {.iov_base = memory, .iov_len = count};

  return __se_sys_pwritev2(0, (long)&all, 1, offset, 0, flags);
}

void kernel_proof_read(struct KernelProofIoDone *all) {
  *all = done;
  all->size = i_size_read(&inode);
}
