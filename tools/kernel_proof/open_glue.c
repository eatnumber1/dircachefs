// SPDX-License-Identifier: GPL-2.0-only
// Compiled as a file of the kernel (kernel_bitcode.bzl), with its headers and
// its flags: the entry to openat for the proof of the stand-in, and what lies
// below fs/open.c, fs/namei.c, fs/file.c, fs/file_table.c and
// security/commoncap.c, which the proof does not take from the kernel: the
// cache of names, which has the one object, the mount, memory, the truncation
// and a file system.

#include <linux/capability.h>
#include <linux/cred.h>
#include <linux/dcache.h>
#include <linux/err.h>
#include <linux/fdtable.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/init_task.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/syscalls.h>
#include <linux/task_work.h>
#include <linux/user_namespace.h>
#include <linux/version.h>

// These read what the ones above define.
// clang-format off
#include <asm/host_ops.h>
#include <asm/thread_info.h>

#include "mount.h"
// clang-format on

#include "dcfs_error_pointers.h"
#include "dcfs_open_glue.h"

static struct KernelProofOpen state;
static int32_t truncated;
static struct super_block filesystem;
static struct inode directory;
static struct inode inode;
static struct dentry parent;
static struct dentry dentry;
static struct mount mount;
static struct file file;

/* The file system's (or the device's) own part of an open, and its operations,
 * of which openat only asks whether they are there.
 */
static int open(struct inode *of, struct file *file) {
  if (state.direct) file->f_mode |= FMODE_CAN_ODIRECT;
  return state.refusal;
}
static const struct file_operations operations = {.open = open};
static const struct inode_operations object_operations = {};
static const struct address_space_operations pages = {};

/* The truncation, which attribute_glue.c has. */
int do_truncate(struct mnt_idmap *ids, struct dentry *of, loff_t length,
                unsigned int times, struct file *file) {
  if (state.truncate_refusal) return state.truncate_refusal;
  truncated = of == &dentry && length == 0 && file != NULL;
  return 0;
}

/* The cache of names: the directory has the object under any name. */
struct dentry *__d_lookup_rcu(const struct dentry *in, const struct qstr *name,
                              unsigned int *sequence) {
  *sequence = 0;
  return &dentry;
}
struct dentry *__d_lookup(const struct dentry *in, const struct qstr *name) {
  return &dentry;
}
void dput(struct dentry *of) {}

int __legitimize_mnt(struct vfsmount *of, unsigned int sequence) { return 0; }
struct vfsmount *mntget(struct vfsmount *of) { return of; }
void mntput(struct vfsmount *of) {}
int mnt_want_write(struct vfsmount *of) { return state.mount_refusal; }
void mnt_drop_write(struct vfsmount *of) {}
int mnt_get_write_access(struct vfsmount *of) { return state.mount_refusal; }
void mnt_put_write_access(struct vfsmount *of) {}

/* The caller's name, at a good address. */
static struct filename name = {.name = "f"};
struct filename *getname_flags(const char __user *from, int flags) {
  return &name;
}
void putname(struct filename *of) {}

/* Memory is never refused. The one thing here that asks for it is a try of
 * path_openat, for its file, and it lets go of that before the next try.
 */
void *kmem_cache_alloc_noprof(struct kmem_cache *cache, gfp_t flags) {
  return &file;
}
/* The one file by its name, if it is `of` (opens.bzl). Anything else is none,
 * which ends the proof with an error as soon as the kernel reads it.
 */
struct file *kernel_proof_known_file(struct file *of) {
  return of == &file ? &file : NULL;
}
void kmem_cache_free(struct kmem_cache *cache, void *object) {}
void kfree(const void *object) {}

/* What a call leaves for later, once the caller has its answer: the rest of the
 * close of a file that was opened in vain (____fput). Here it is done at once.
 */
int task_work_add(struct task_struct *task, struct callback_head *work,
                  enum task_work_notify_mode mode) {
  work->func(work);
  return 0;
}

int __cond_resched(void) { return 0; }
/* There is one thread: no name and no mount changes meanwhile, and nobody waits
 * for a lock.
 */
seqlock_t mount_lock;
seqlock_t rename_lock;
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0)
void mutex_init_generic(struct mutex *lock) {}
#else
void __mutex_init(struct mutex *lock, const char *of,
                  struct lock_class_key *key) {}
#endif
/* Nobody asked for a signal of the file (fcntl(2), F_SETOWN). */
void file_f_owner_release(struct file *file) {}
void file_ra_state_init(struct file_ra_state *ahead, struct address_space *of) {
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

/* Room for the one group that the flexible array has. */
static union {
  struct group_info info;
  char room[sizeof(struct group_info) + sizeof(kgid_t)];
} groups;

static void begin_caller(void) {
  /* The descriptors that a caller may have. */
  const unsigned long most = 1;
  struct cred *cred = (struct cred *)current->cred;
  u64 capabilities = 0;

  groups.info.ngroups = 1;
  groups.info.gid[0] = KGIDT_INIT(state.other_group);
  cred->group_info = &groups.info;
  cred->fsuid = KUIDT_INIT(state.fsuid);
  cred->fsgid = KGIDT_INIT(state.fsgid);
  capabilities |= (u64)state.cap_dac_override << CAP_DAC_OVERRIDE;
  capabilities |= (u64)state.cap_dac_read_search << CAP_DAC_READ_SEARCH;
  capabilities |= (u64)state.cap_fowner << CAP_FOWNER;
  cred->cap_effective.val = capabilities;
  current->signal->rlim[RLIMIT_NOFILE].rlim_cur =
      state.no_descriptor ? 0 : most;
  /* As fs/exec.c:begin_new_exec, for a process. */
  current->flags &= ~PF_KTHREAD;
}

/* What fs/dcache.c:d_flags_for_inode notes of a type. */
static unsigned int type_of(uint32_t mode) {
  if (S_ISDIR(mode)) return DCACHE_DIRECTORY_TYPE;
  if (S_ISLNK(mode)) return DCACHE_SYMLINK_TYPE;
  if (S_ISREG(mode)) return DCACHE_REGULAR_TYPE;
  return DCACHE_SPECIAL_TYPE;
}

void kernel_proof_begin(const struct KernelProofOpen *all) {
  struct path root = {.mnt = &mount.mnt, .dentry = &parent};

  _current_thread_info = &boot_thread_info;
  state = *all;
  begin_caller();

  filesystem.s_user_ns = &init_user_ns;
  filesystem.s_flags = state.read_only ? SB_RDONLY : 0;
  directory.i_sb = &filesystem;
  directory.i_op = &object_operations;
  directory.i_mode = S_IFDIR | S_IRWXUGO;
  parent.d_sb = &filesystem;
  parent.d_parent = &parent;
  parent.d_inode = &directory;
  parent.d_flags = DCACHE_DIRECTORY_TYPE;

  inode.i_sb = &filesystem;
  inode.i_op = &object_operations;
  inode.i_fop = &operations;
  inode.i_mapping = &inode.i_data;
  inode.i_data.host = &inode;
  inode.i_data.a_ops = &pages;
  inode.i_mode = state.mode;
  inode.i_uid = KUIDT_INIT(state.owner);
  inode.i_gid = KGIDT_INIT(state.group);
  inode.i_flags =
      (state.immutable ? S_IMMUTABLE : 0) | (state.append_only ? S_APPEND : 0);
  atomic_set(&inode.i_writecount, state.writers);
  dentry.d_sb = &filesystem;
  dentry.d_parent = &parent;
  dentry.d_inode = &inode;
  dentry.d_flags = type_of(state.mode);
  parent.d_lockref.count = 1;
  dentry.d_lockref.count = 1;

  mount.mnt.mnt_sb = &filesystem;
  mount.mnt.mnt_root = &parent;
  mount.mnt.mnt_idmap = &nop_mnt_idmap;
  mount.mnt.mnt_flags = state.no_devices ? MNT_NODEV : 0;
  current->fs->root = root;
  current->fs->pwd = root;
}

/* What SYSCALL_DEFINEx (include/linux/syscalls.h) defines. */
long __se_sys_openat(long from, long path, long flags, long mode);

int64_t kernel_proof_openat(uint32_t flags, uint32_t mode) {
  return __se_sys_openat(AT_FDCWD, (long)name.name, flags, mode);
}

void kernel_proof_read(struct KernelProofOpened *all) {
  static const struct KernelProofOpened none;
  struct file *installed = rcu_dereference_raw(current->files->fdt->fd[0]);

  *all = none;
  all->truncated = truncated;
  all->writers = atomic_read(&inode.i_writecount);
  if (!installed) return;
  all->open = 1;
  all->status = installed->f_flags;
  all->reads = (installed->f_mode & FMODE_READ) != 0;
  all->writes = (installed->f_mode & FMODE_WRITE) != 0;
  all->path_only = (installed->f_mode & FMODE_PATH) != 0;
  all->close_on_exec = close_on_exec(0, current->files);
}
