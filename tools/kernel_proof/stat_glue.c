// SPDX-License-Identifier: GPL-2.0-only
// Compiled as a file of the kernel (kernel_bitcode.bzl), with its headers and
// its flags: the entry to statx for the proof of the stand-in, and what lies
// below fs/stat.c, which the proof does not take from the kernel: the walk to a
// path, the caller's memory, a block device's own part and a file system's.

#include <linux/blkdev.h>
#include <linux/cred.h>
#include <linux/fdtable.h>
#include <linux/fs.h>
#include <linux/init_task.h>
#include <linux/kdev_t.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/sched.h>
#include <linux/stat.h>
#include <linux/syscalls.h>
#include <linux/uaccess.h>
#include <linux/user_namespace.h>
#include <linux/version.h>

// These two read what the ones above define.
// clang-format off
#include <asm/host_ops.h>
#include <asm/thread_info.h>
// clang-format on

#include "dcfs_error_pointers.h"
#include "dcfs_stat_glue.h"
#include "mount.h"

static struct KernelProofStat state;
static struct super_block filesystem;
static struct inode inode;
static struct dentry dentry;
static struct dentry another;
static struct mount mount;
static struct file file;

static struct timespec64 time_of(struct KernelProofTime time) {
  return (struct timespec64){.tv_sec = time.seconds,
                             .tv_nsec = time.nanoseconds};
}

/* A file system that has the kernel fill in what is in memory, and adds what
 * the kernel has no place for in an inode, or refuses.
 */
static int get(struct mnt_idmap *ids, const struct path *path,
               struct kstat *stat, u32 asked, unsigned int flags) {
  if (state.refusal) return state.refusal;
  generic_fillattr(ids, asked, &inode, stat);
  stat->blksize = state.block_size;
  stat->btime = time_of(state.btime);
  stat->result_mask |= state.told;
  stat->attributes |= state.attributes;
  stat->attributes_mask |= state.known_attributes;
  return 0;
}
static const struct inode_operations operations = {.getattr = get};

#ifdef CONFIG_BLOCK
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
void bdev_statx(const struct path *path, struct kstat *stat, u32 asked) {}
#else
void bdev_statx(struct path *path, struct kstat *stat, u32 asked) {}
#endif
#endif

/* The walk to a path, which ends at the object. */
int filename_lookup(int from, struct filename *name, unsigned int flags,
                    struct path *path, const struct path *root) {
  path->mnt = &mount.mnt;
  path->dentry = &dentry;
  return 0;
}
static struct filename a_name;
struct filename *getname_flags(const char __user *name, int flags) {
  return &a_name;
}
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
struct filename *__getname_maybe_null(const char __user *name) {
  return *(const char __force *)name ? &a_name : NULL;
}
#endif
void putname(struct filename *name) {}
void path_put(const struct path *path) {}

/* The caller's memory, all of whose addresses are good. */
unsigned long kernel_proof_copy_to_user(void __user *to, const void *from,
                                        unsigned long length) {
  __builtin_memcpy((void __force *)to, from, sizeof(struct statx));
  return length != sizeof(struct statx);
}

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

void kernel_proof_begin(const struct KernelProofStat *all) {
  struct timespec64 ctime;

  _current_thread_info = &boot_thread_info;
  state = *all;

  filesystem.s_user_ns = &init_user_ns;
  filesystem.s_dev = state.device;
  filesystem.s_flags = state.without_atime ? SB_NOATIME : 0;
  inode.i_sb = &filesystem;
  inode.i_op = &operations;
  inode.i_mode = state.mode;
  inode.__i_nlink = state.links;
  inode.i_uid = KUIDT_INIT(state.owner);
  inode.i_gid = KGIDT_INIT(state.group);
  inode.i_ino = state.number;
  inode.i_rdev = state.rdev;
  inode.i_size = state.size;
  inode.i_blocks = state.blocks;
  inode_set_atime_to_ts(&inode, time_of(state.atime));
  inode_set_mtime_to_ts(&inode, time_of(state.mtime));
  ctime = time_of(state.ctime);
  inode.i_ctime_sec = ctime.tv_sec;
  inode.i_ctime_nsec = ctime.tv_nsec;
  inode.i_flags =
      (state.automount ? S_AUTOMOUNT : 0) | (state.verity ? S_VERITY : 0);
  dentry.d_sb = &filesystem;
  dentry.d_inode = &inode;
  mount.mnt_id = state.mount_number;
  mount.mnt_id_unique = state.unique_mount_number;
  mount.mnt.mnt_sb = &filesystem;
  mount.mnt.mnt_idmap = &nop_mnt_idmap;
  mount.mnt.mnt_root = state.is_mount_root ? &dentry : &another;
  file.f_mode = FMODE_READ;
  file.f_inode = &inode;
  *(struct dentry **)&file.f_path.dentry = &dentry;
  *(struct vfsmount **)&file.f_path.mnt = &mount.mnt;
  rcu_assign_pointer(init_files.fd_array[0], &file);
}

uint32_t kernel_proof_major(uint32_t device) { return MAJOR(device); }
uint32_t kernel_proof_minor(uint32_t device) { return MINOR(device); }

/* What SYSCALL_DEFINE5 (include/linux/syscalls.h) defines. */
long __se_sys_statx(long from, long path, long flags, long mask, long to);

int64_t kernel_proof_statx(const void *path, uint32_t flags, uint32_t mask,
                           void *to) {
  return __se_sys_statx(0, (long)path, flags, mask, (long)to);
}
