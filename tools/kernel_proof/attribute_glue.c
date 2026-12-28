// SPDX-License-Identifier: GPL-2.0-only
// Compiled as a file of the kernel (kernel_bitcode.bzl), with its headers and
// its flags: the entry to the calls that change attributes for the proof of the
// stand-ins, and what lies below fs/open.c, fs/utimes.c, fs/attr.c and
// security/commoncap.c, which the proof does not take from the kernel: the walk
// to a path, the permission bits, the mount, xattrs, the clock, signals and a
// file system.

#include <linux/capability.h>
#include <linux/cred.h>
#include <linux/err.h>
#include <linux/fdtable.h>
#include <linux/fs.h>
#include <linux/init_task.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/syscalls.h>
#include <linux/time_namespace.h>
#include <linux/timekeeping.h>
#include <linux/uaccess.h>
#include <linux/user_namespace.h>
#include <linux/version.h>
#include <linux/xattr.h>

// These two read what the ones above define.
// clang-format off
#include <asm/host_ops.h>
#include <asm/thread_info.h>
// clang-format on

#include "dcfs_attribute_glue.h"
#include "dcfs_error_pointers.h"

static struct KernelProofAttributes state;
static struct super_block filesystem;
static struct inode inode;
static struct dentry dentry;
static struct vfsmount mount;
static struct file file;

/* A file system that has the kernel's common code change what is in memory, as
 * fs/libfs.c:simple_setattr, or refuses. A truncate(2) sets the times where it
 * changes the size, as POSIX has it and ext4 does.
 */
static int set(struct mnt_idmap *ids, struct dentry *of, struct iattr *attr) {
  int refused = setattr_prepare(ids, of, attr);

  if (refused) return refused;
  if (state.refusal) return state.refusal;
  if (attr->ia_valid & ATTR_SIZE) {
    if (attr->ia_size != inode.i_size)
      attr->ia_valid |= ATTR_MTIME | ATTR_CTIME;
    inode.i_size = attr->ia_size;
  }
  setattr_copy(ids, &inode, attr);
  return 0;
}
static const struct inode_operations operations = {.setattr = set};

/* The walk to a path, which ends at the object. */
static int walk(struct path *path) {
  path->mnt = &mount;
  path->dentry = &dentry;
  return 0;
}
int user_path_at(int from, const char __user *name, unsigned int flags,
                 struct path *path) {
  return walk(path);
}
int filename_lookup(int from, struct filename *name, unsigned int flags,
                    struct path *path, const struct path *root) {
  return walk(path);
}
struct filename *getname_flags(const char __user *name, int flags) {
  return NULL;
}
struct filename *getname_uflags(const char __user *name, int flags) {
  return NULL;
}
void putname(struct filename *name) {}
void path_put(const struct path *path) {}

int inode_permission(struct mnt_idmap *ids, struct inode *of, int mask) {
  return mask & MAY_WRITE ? state.write_refusal : 0;
}
int mnt_want_write(struct vfsmount *of) { return state.mount_refusal; }
void mnt_drop_write(struct vfsmount *of) {}

/* The one xattr that these calls ask for: "security.capability". */
ssize_t __vfs_getxattr(struct dentry *of, struct inode *object,
                       const char *name, void *value, size_t size) {
  return state.has_capability ? 1 : -ENODATA;
}
int __vfs_removexattr(struct mnt_idmap *ids, struct dentry *of,
                      const char *name) {
  state.has_capability = 0;
  return 0;
}

/* The clock, which stands still for a call. */
static void tell_now(struct timespec64 *to) {
  to->tv_sec = state.now.seconds;
  to->tv_nsec = state.now.nanoseconds;
}
void ktime_get_coarse_real_ts64(struct timespec64 *to) { tell_now(to); }
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
void ktime_get_coarse_real_ts64_mg(struct timespec64 *to) { tell_now(to); }
#endif

/* The caller's memory, all of whose addresses are good. */
int get_timespec64(struct timespec64 *to,
                   const struct __kernel_timespec __user *from) {
  const struct __kernel_timespec *time = (const void __force *)from;

  to->tv_sec = time->tv_sec;
  to->tv_nsec = time->tv_nsec;
  return 0;
}

int send_sig(int signal, struct task_struct *to, int privileged) {
  if (signal == SIGXFSZ && to == current) state.size_signal = 1;
  return 0;
}

/* There is one thread. */
void down_write(struct rw_semaphore *lock) { atomic_long_set(&lock->count, 1); }
int down_write_killable(struct rw_semaphore *lock) {
  down_write(lock);
  return 0;
}
void up_write(struct rw_semaphore *lock) { atomic_long_set(&lock->count, 0); }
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

/* Room for the one group that the flexible array has. */
static union {
  struct group_info info;
  char room[sizeof(struct group_info) + sizeof(kgid_t)];
} groups;

static void begin_caller(void) {
  struct cred *cred = (struct cred *)current->cred;
  u64 capabilities = 0;

  groups.info.ngroups = 1;
  groups.info.gid[0] = KGIDT_INIT(state.other_group);
  cred->group_info = &groups.info;
  cred->fsuid = KUIDT_INIT(state.fsuid);
  cred->fsgid = KGIDT_INIT(state.fsgid);
  capabilities |= (u64)state.cap_chown << CAP_CHOWN;
  capabilities |= (u64)state.cap_fowner << CAP_FOWNER;
  capabilities |= (u64)state.cap_fsetid << CAP_FSETID;
  cred->cap_effective.val = capabilities;
  current->signal->rlim[RLIMIT_FSIZE].rlim_cur = state.size_limit;
}

static struct timespec64 time_of(struct KernelProofTime time) {
  return (struct timespec64){.tv_sec = time.seconds,
                             .tv_nsec = time.nanoseconds};
}
static struct KernelProofTime of_time(struct timespec64 time) {
  return (struct KernelProofTime){.seconds = time.tv_sec,
                                  .nanoseconds = time.tv_nsec};
}

void kernel_proof_begin(const struct KernelProofAttributes *all) {
  _current_thread_info = &boot_thread_info;
  state = *all;
  begin_caller();

  filesystem.s_user_ns = &init_user_ns;
  filesystem.s_maxbytes = state.largest;
  filesystem.s_time_min = state.earliest;
  filesystem.s_time_max = state.latest;
  filesystem.s_time_gran = state.whole_seconds ? NSEC_PER_SEC : 1;
  inode.i_sb = &filesystem;
  inode.i_op = &operations;
  inode.i_mode = state.mode;
  inode.i_uid = KUIDT_INIT(state.owner);
  inode.i_gid = KGIDT_INIT(state.group);
  inode.i_size = state.size;
  inode_set_atime_to_ts(&inode, time_of(state.atime));
  inode_set_mtime_to_ts(&inode, time_of(state.mtime));
  inode_set_ctime_to_ts(&inode, time_of(state.ctime));
  inode.i_flags = (state.immutable ? S_IMMUTABLE : 0) |
                  (state.append_only ? S_APPEND : 0) |
                  (state.verity ? S_VERITY : 0) | (state.swap ? S_SWAPFILE : 0);
  /* Below 0 are the programs that run from it. */
  atomic_set(&inode.i_writecount, state.executed ? -1 : 0);
  dentry.d_sb = &filesystem;
  dentry.d_inode = &inode;
  mount.mnt_sb = &filesystem;
  mount.mnt_idmap = &nop_mnt_idmap;
  file.f_mode = FMODE_READ | (state.writable ? FMODE_WRITE : 0);
  file.f_flags = O_LARGEFILE;
  file.f_inode = &inode;
  *(struct dentry **)&file.f_path.dentry = &dentry;
  *(struct vfsmount **)&file.f_path.mnt = &mount;
  rcu_assign_pointer(init_files.fd_array[0], &file);
}

void kernel_proof_read(struct KernelProofAttributes *all) {
  *all = state;
  all->mode = inode.i_mode;
  all->owner = inode.i_uid.val;
  all->group = inode.i_gid.val;
  all->size = inode.i_size;
  all->atime = of_time(inode_get_atime(&inode));
  all->mtime = of_time(inode_get_mtime(&inode));
  all->ctime = of_time(inode_get_ctime(&inode));
}

int32_t kernel_proof_truncate_asks_the_mount_first(void) {
  return LINUX_VERSION_CODE < KERNEL_VERSION(6, 18, 0);
}

/* What SYSCALL_DEFINEx (include/linux/syscalls.h) defines for each. */
long __se_sys_fchmodat2(long from, long name, long mode, long flags);
long __se_sys_fchownat(long from, long name, long owner, long group,
                       long flags);
long __se_sys_utimensat(long from, long name, long times, long flags);
long __se_sys_truncate(long name, long size);
long __se_sys_ftruncate(long descriptor, long size);

static const char name[1];

int64_t kernel_proof_fchmodat2(uint32_t mode, uint32_t flags) {
  return __se_sys_fchmodat2(0, (long)name, mode, flags);
}
int64_t kernel_proof_fchownat(uint32_t owner, uint32_t group, uint32_t flags) {
  return __se_sys_fchownat(0, (long)name, owner, group, flags);
}
int64_t kernel_proof_utimensat(const struct KernelProofTime *times,
                               uint32_t flags) {
  return __se_sys_utimensat(0, (long)name, (long)times, flags);
}
int64_t kernel_proof_truncate(int64_t size) {
  return __se_sys_truncate((long)name, size);
}
int64_t kernel_proof_ftruncate(int64_t size) {
  return __se_sys_ftruncate(0, size);
}
