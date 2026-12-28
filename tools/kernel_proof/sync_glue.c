// SPDX-License-Identifier: GPL-2.0-only
// Compiled as a file of the kernel (kernel_bitcode.bzl), with its headers and
// its flags: the entry to the calls that write out for the proof of the
// stand-ins, and what lies below fs/sync.c, mm/filemap.c, fs/libfs.c and
// lib/errseq.c, which the proof does not take from the kernel: the pages, the
// writing of an inode, the disk, and the file system's own part.

#include <linux/backing-dev.h>
#include <linux/blkdev.h>
#include <linux/buffer_head.h>
#include <linux/cred.h>
#include <linux/err.h>
#include <linux/fdtable.h>
#include <linux/fs.h>
#include <linux/init_task.h>
#include <linux/pagemap.h>
#include <linux/sched.h>
#include <linux/syscalls.h>
#include <linux/version.h>
#include <linux/writeback.h>

// These two read what the ones above define.
// clang-format off
#include <asm/host_ops.h>
#include <asm/thread_info.h>
// clang-format on

#include "dcfs_sync_glue.h"

extern signed char crucible_int8_t(const char *name);
extern s32 crucible_int32_t(const char *name);
extern void crucible_assume(unsigned char condition, const char *file,
                            int line);

static struct super_block filesystem;
static struct inode inode;
static struct dentry dentry;
static struct file files[2];
static struct backing_dev_info disk = {.capabilities = BDI_CAP_WRITEBACK};

static struct KernelProofFates fates;
/* The part of the call that the pages belong to now, and whether that ends with
 * a wait for them (sync_file_range).
 */
static struct KernelProofFate *pages_part = &fates.first;
static bool part_ends_with_wait;

/* What is not on the disk yet. Of the file: pages that nobody writes yet, pages
 * that are being written, the blocks that say where the pages are (before 7.0),
 * and the inode, whose own bits (I_DIRTY_DATASYNC) say whether the data need
 * it.
 */
static bool pages_wait;
static bool pages_under_way;
static bool buffers_wait;
static bool inode_waits;
static bool inode_waits_for_data;
/* And how far a syncfs came: all inodes, the file system, the disk. */
static bool inodes_written;
static bool filesystem_synced;
static bool filesystem_written;
static bool disk_flushed;

static bool either(const char *name) { return crucible_int8_t(name) & 1; }

static int an_error(const char *name) {
  int error = crucible_int32_t(name);

  crucible_assume(error < 0 && error >= -MAX_ERRNO, __FILE__, 0);
  return error;
}

/* Anything below may find that a write of before has failed, of this file or of
 * another, and may fail itself, with any error, if it can answer at all. (Of
 * several writes that fail before anybody looks, the records keep the last.)
 */
static int step(struct KernelProofFate *fate, bool answers) {
  int error = 0;

  fates.asked = 1;
  if (either("a-write-failed")) {
    fate->filesystem_error = an_error("write-error");
    if (either("of-the-file")) {
      fate->file_error = fate->filesystem_error;
      mapping_set_error(&inode.i_data, fate->file_error);
    } else {
      errseq_set(&filesystem.s_wb_err, fate->filesystem_error);
    }
  }
  if (answers && either("step-fails")) error = an_error("step-error");
  if (!fate->refusal) fate->refusal = error;
  return error;
}

void kernel_proof_fates(struct KernelProofFates *to) { *to = fates; }

/* The pages: whether there are any, and any to write, is for the prover. */
int do_writepages(struct address_space *mapping,
                  struct writeback_control *control) {
  int error = step(pages_part, true);

  if (error) return error;
  pages_under_way |= pages_wait;
  /* Without WB_SYNC_ALL, a page that is busy is left out. */
  if (control->sync_mode == WB_SYNC_ALL && control->range_start == 0 &&
      control->range_end == LLONG_MAX)
    pages_wait = false;
  return 0;
}
/* The next page that is being written, for which mm/filemap.c would wait: none
 * from the first index on up to `most`, for this is the whole wait. (It has no
 * answer.)
 */
void *xas_find_marked(struct xa_state *state, unsigned long most,
                      xa_mark_t mark) {
  step(pages_part, false);
  if (mark == PAGECACHE_TAG_WRITEBACK && state->xa_index == 0 &&
      most >= (LLONG_MAX >> PAGE_SHIFT))
    pages_under_way = false;
  if (part_ends_with_wait) pages_part = &fates.second;
  return NULL;
}

/* The inode and its other blocks. */
#if LINUX_VERSION_CODE < KERNEL_VERSION(7, 0, 0)
int sync_mapping_buffers(struct address_space *mapping) {
  int error = step(&fates.second, true);

  if (!error) buffers_wait = false;
  return error;
}
#endif
int sync_inode_metadata(struct inode *of, int wait) {
  int error = step(&fates.second, true);

  if (!error && wait) inode_waits = inode_waits_for_data = false;
  return error;
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0)
/* No inode here waits for its times alone. */
bool sync_lazytime(struct inode *of) { return false; }
#endif

/* The file system: fs/fs-writeback.c writes every inode, and says of no error
 * but in the records; the rest is its own.
 */
void writeback_inodes_sb(struct super_block *of, enum wb_reason reason) {
  step(&fates.first, false);
}
void sync_inodes_sb(struct super_block *of) {
  step(&fates.first, false);
  inodes_written = true;
}
static int sync_fs(struct super_block *of, int wait) {
  int error = step(&fates.first, true);

  if (!error && wait && inodes_written) filesystem_synced = true;
  return error;
}

/* The disk. */
int sync_blockdev_nowait(struct block_device *device) {
  return step(&fates.first, true);
}
int sync_blockdev(struct block_device *device) {
  int error = step(&fates.first, true);

  if (!error && filesystem_synced) filesystem_written = true;
  return error;
}
int blkdev_issue_flush(struct block_device *device) {
  int error = step(&fates.third, true);

  if (!error) disk_flushed = true;
  return error;
}

int32_t kernel_proof_data_written(void) {
  return !pages_wait && !pages_under_way && !buffers_wait &&
         !inode_waits_for_data && disk_flushed;
}
int32_t kernel_proof_file_written(void) {
  return kernel_proof_data_written() && !inode_waits;
}
int32_t kernel_proof_filesystem_written(void) { return filesystem_written; }

/* There is one thread. A lock only knows that it is held, which
 * sync_filesystem asks.
 */
void down_read(struct rw_semaphore *lock) { atomic_long_inc(&lock->count); }
void up_read(struct rw_semaphore *lock) { atomic_long_dec(&lock->count); }
void down_write(struct rw_semaphore *lock) { atomic_long_inc(&lock->count); }
void up_write(struct rw_semaphore *lock) { atomic_long_dec(&lock->count); }
int __cond_resched(void) { return 0; }

struct backing_dev_info *inode_to_bdi(struct inode *of) { return &disk; }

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

static const struct super_operations operations = {.sync_fs = sync_fs};
static const struct file_operations file_operations = {
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0)
    .fsync = simple_fsync,
#else
    .fsync = generic_file_fsync,
#endif
};

void kernel_proof_begin(const struct KernelProofErrors *errors,
                        int32_t read_only) {
  int at;

  _current_thread_info = &boot_thread_info;

  filesystem.s_op = &operations;
  filesystem.s_flags = read_only ? SB_RDONLY : 0;
  filesystem.s_wb_err = errors->of_filesystem;

  inode.i_mode = S_IFREG;
  inode.i_sb = &filesystem;
  inode.i_mapping = &inode.i_data;
  inode.i_data.host = &inode;
  inode.i_data.wb_err = errors->of_file;
  pages_wait = either("pages-wait");
  pages_under_way = either("pages-under-way");
#if LINUX_VERSION_CODE < KERNEL_VERSION(7, 0, 0)
  buffers_wait = either("buffers-wait");
#endif
  if (pages_wait || pages_under_way || either("pages-are-there"))
    inode.i_data.nrpages = 1;
  if (pages_wait)
    inode.i_data.i_pages.xa_flags |= XA_FLAGS_MARK(PAGECACHE_TAG_DIRTY);
  inode_waits_for_data = either("inode-waits-for-data");
  inode_waits = inode_waits_for_data || either("inode-waits");
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0)
  inode_state_assign_raw(&inode,
                         (inode_waits ? I_DIRTY_SYNC : 0) |
                             (inode_waits_for_data ? I_DIRTY_DATASYNC : 0));
#else
  inode.i_state = (inode_waits ? I_DIRTY_SYNC : 0) |
                  (inode_waits_for_data ? I_DIRTY_DATASYNC : 0);
#endif

  dentry.d_sb = &filesystem;
  dentry.d_inode = &inode;
  for (at = 0; at < ARRAY_SIZE(files); at++) {
    files[at].f_op = &file_operations;
    files[at].f_mode = FMODE_READ | FMODE_WRITE;
    files[at].f_mapping = &inode.i_data;
    files[at].f_inode = &inode;
    *(struct dentry **)&files[at].f_path.dentry = &dentry;
    files[at].f_wb_err = errors->file_seen[at];
    files[at].f_sb_err = errors->filesystem_seen[at];
    rcu_assign_pointer(init_files.fd_array[at], &files[at]);
  }
}

void kernel_proof_read(struct KernelProofErrors *errors) {
  int at;

  errors->of_file = inode.i_data.wb_err;
  errors->of_filesystem = filesystem.s_wb_err;
  for (at = 0; at < ARRAY_SIZE(files); at++) {
    errors->file_seen[at] = files[at].f_wb_err;
    errors->filesystem_seen[at] = files[at].f_sb_err;
  }
}

void kernel_proof_write(void) { step(&fates.first, false); }

/* As fs/open.c:do_dentry_open. */
void kernel_proof_open(int64_t descriptor) {
  struct file *file = &files[descriptor];

  file->f_wb_err = filemap_sample_wb_err(file->f_mapping);
  file->f_sb_err = file_sample_sb_err(file);
}

/* What SYSCALL_DEFINEx (include/linux/syscalls.h) defines for each. */
long __se_sys_fsync(long descriptor);
long __se_sys_fdatasync(long descriptor);
long __se_sys_syncfs(long descriptor);
long __se_sys_sync_file_range(long descriptor, long offset, long length,
                              long flags);

int64_t kernel_proof_fsync(int64_t descriptor) {
  return __se_sys_fsync(descriptor);
}
int64_t kernel_proof_fdatasync(int64_t descriptor) {
  return __se_sys_fdatasync(descriptor);
}
int64_t kernel_proof_syncfs(int64_t descriptor) {
  return __se_sys_syncfs(descriptor);
}
int64_t kernel_proof_sync_file_range(int64_t descriptor, int64_t offset,
                                     int64_t length, int64_t flags) {
  part_ends_with_wait = true;
  pages_part =
      (flags & SYNC_FILE_RANGE_WAIT_BEFORE) ? &fates.first : &fates.second;
  return __se_sys_sync_file_range(descriptor, offset, length, flags);
}
