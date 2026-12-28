// SPDX-License-Identifier: GPL-2.0-only
// Compiled as a file of the kernel (kernel_bitcode.bzl), with its headers and
// its flags: the entry to the calls on extended attributes for the proof of the
// stand-ins, and what lies below fs/xattr.c and security/commoncap.c, which the
// proof does not take from the kernel: the permission bits, the mount, memory,
// the caller's, and a file system's own part.

#include <linux/capability.h>
#include <linux/cred.h>
#include <linux/err.h>
#include <linux/fdtable.h>
#include <linux/fs.h>
#include <linux/init_task.h>
#include <linux/mount.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/syscalls.h>
#include <linux/uaccess.h>
#include <linux/user_namespace.h>
#include <linux/version.h>
#include <linux/xattr.h>

// These two read what the ones above define.
// clang-format off
#include <asm/host_ops.h>
#include <asm/thread_info.h>
// clang-format on

#include "dcfs_xattr_glue.h"

extern s64 crucible_int64_t(const char *name);

/* A pointer that is an errno: as in name_glue.c. */
extern const char errors[MAX_ERRNO + 1];

void *kernel_proof_error(long error) {
  if (error < 0 && error >= -MAX_ERRNO) return (void *)&errors[-error];
  return (void *)error;
}
bool kernel_proof_is_error(const void *pointer) {
  static const char no_error;
  /* Only another address can be compared with one. */
  const char *at = pointer ? pointer : &no_error;

  return at >= errors && at <= errors + MAX_ERRNO;
}
long kernel_proof_error_of(const void *pointer) {
  if (!pointer) return 0;
  if (kernel_proof_is_error(pointer)) return errors - (const char *)pointer;
  return crucible_int64_t("errno-of-an-address");
}

static struct KernelProofXattrs state;
static struct super_block filesystem;
static struct inode inode;
static struct dentry dentry;
static struct vfsmount mount;
static struct file file;

/* The bytes that are followed of what is `length` long. */
static void copy_bytes(char *to, const char *from, u64 length) {
  if (length > 0) to[0] = from[0];
  if (length > 1) to[1] = from[1];
}

/* A file system's own part, as getxattr(2), setxattr(2) and listxattr(2) have
 * it, or it refuses.
 */
static ssize_t tell(const struct KernelProofBytes *from, void *to,
                    size_t size) {
  if (state.refusal) return state.refusal;
  if (size == 0) return from->length;
  if (from->length > size) return -ERANGE;
  copy_bytes(to, from->first, from->length);
  return from->length;
}
static const char *named_prefix;
static const char *named_rest;
/* fs/xattr.c gives a handler the name without the prefix. */
static bool is_named(const struct xattr_handler *handler, const char *name) {
  return strcmp(handler->prefix, named_prefix) == 0 &&
         strcmp(name, named_rest) == 0;
}
static int get(const struct xattr_handler *handler, struct dentry *of,
               struct inode *object, const char *name, void *value,
               size_t size) {
  if (state.refusal) return state.refusal;
  if (!is_named(handler, name) || !state.there) return -ENODATA;
  return tell(&state.value, value, size);
}
static int set(const struct xattr_handler *handler, struct mnt_idmap *ids,
               struct dentry *of, struct inode *object, const char *name,
               const void *value, size_t size, int flags) {
  bool there = is_named(handler, name) && state.there;

  if (state.refusal) return state.refusal;
  if (there && (flags & XATTR_CREATE)) return -EEXIST;
  if (!there && (flags & XATTR_REPLACE)) return -ENODATA;
  state.there = value != NULL;
  if (!value) return 0;
  state.value.length = size;
  copy_bytes(state.value.first, value, size);
  return 0;
}
static ssize_t list(struct dentry *of, char *names, size_t size) {
  return tell(&state.names, names, size);
}

static const struct xattr_handler handler_of_user = {
    .prefix = XATTR_USER_PREFIX, .get = get, .set = set};
static const struct xattr_handler handler_of_trusted = {
    .prefix = XATTR_TRUSTED_PREFIX, .get = get, .set = set};
static const struct xattr_handler handler_of_security = {
    .prefix = XATTR_SECURITY_PREFIX, .get = get, .set = set};
static const struct xattr_handler handler_of_system = {
    .prefix = XATTR_SYSTEM_PREFIX, .get = get, .set = set};
/* Without the one that is named, where the file system has none for it. */
static const struct xattr_handler *handlers[5];

static const struct inode_operations operations = {.listxattr = list};

/* One whose read from the disk failed. */
bool is_bad_inode(struct inode *of) { return false; }

/* The caller. */
bool capable(int capability) {
  return capability == CAP_SYS_ADMIN && state.admin;
}
bool ns_capable(struct user_namespace *of, int capability) {
  return of == &init_user_ns && capable(capability);
}
bool inode_owner_or_capable(struct mnt_idmap *ids, const struct inode *of) {
  return state.owner;
}
int inode_permission(struct mnt_idmap *ids, struct inode *of, int mask) {
  return mask & MAY_WRITE ? state.write_refusal : state.read_refusal;
}

int mnt_want_write_file(struct file *of) { return state.mount_refusal; }
void mnt_drop_write_file(struct file *of) {}

/* Memory: the bytes that are followed, zeros, or none. A call asks once. */
static char memory[2];
static void *any_memory(void) {
  if (state.no_memory) return NULL;
  memory[0] = memory[1] = 0;
  return memory;
}
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0)
void *__kvmalloc_node_noprof(DECL_KMALLOC_PARAMS(size, bucket, token),
                             unsigned long align, gfp_t flags, int node) {
  return any_memory();
}
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
void *__kvmalloc_node_noprof(DECL_BUCKET_PARAMS(size, bucket),
                             unsigned long align, gfp_t flags, int node) {
  return any_memory();
}
#else
void *__kvmalloc_node_noprof(DECL_BUCKET_PARAMS(size, bucket), gfp_t flags,
                             int node) {
  return any_memory();
}
#endif
void kvfree(const void *address) {}
void kfree(const void *address) {}
void *vmemdup_user(const void __user *from, size_t length) {
  char *copy = any_memory();

  if (!copy) return ERR_PTR(-ENOMEM);
  copy_bytes(copy, (const char __force *)from, length);
  return copy;
}

/* The caller's memory, all of whose addresses are good. */
long strncpy_from_user(char *to, const char __user *from, long size) {
  const char *text = (const char __force *)from;
  long at;

  for (at = 0; at < size; at++) {
    to[at] = text[at];
    if (!text[at]) break;
  }
  return at;
}
unsigned long kernel_proof_copy_to_user(void __user *to, const void *from,
                                        unsigned long length) {
  copy_bytes((char __force *)to, from, length);
  return 0;
}

/* The calls have no path, so there is no name of one to give back. */
void putname(struct filename *name) {}

/* There is one thread. */
void down_write(struct rw_semaphore *lock) {}
void up_write(struct rw_semaphore *lock) {}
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

void kernel_proof_begin(const struct KernelProofXattrs *xattrs,
                        const void *prefix, const void *rest) {
  static const struct xattr_handler *const all[] = {
      &handler_of_user, &handler_of_trusted, &handler_of_security,
      &handler_of_system};
  int count = 0;
  int at;

  _current_thread_info = &boot_thread_info;
  state = *xattrs;
  named_prefix = prefix;
  named_rest = rest;

  for (at = 0; at < ARRAY_SIZE(all); at++)
    if (strcmp(all[at]->prefix, prefix) != 0) handlers[count++] = all[at];
  if (state.has_prefix)
    for (at = 0; at < ARRAY_SIZE(all); at++)
      if (strcmp(all[at]->prefix, prefix) == 0) handlers[count] = all[at];

  filesystem.s_xattr = handlers;
  filesystem.s_user_ns = &init_user_ns;
  inode.i_mode = state.mode;
  inode.i_sb = &filesystem;
  inode.i_op = &operations;
  inode.i_opflags = state.has_xattrs ? IOP_XATTR : 0;
  inode.i_flags =
      (state.immutable ? S_IMMUTABLE : 0) | (state.append_only ? S_APPEND : 0);
  dentry.d_sb = &filesystem;
  dentry.d_inode = &inode;
  mount.mnt_sb = &filesystem;
  mount.mnt_idmap = &nop_mnt_idmap;
  file.f_mode = FMODE_READ | FMODE_WRITE;
  file.f_inode = &inode;
  *(struct dentry **)&file.f_path.dentry = &dentry;
  *(struct vfsmount **)&file.f_path.mnt = &mount;
  rcu_assign_pointer(init_files.fd_array[0], &file);
}

void kernel_proof_read(struct KernelProofXattrs *xattrs) { *xattrs = state; }

int32_t kernel_proof_sockets_have_users(void) {
  return LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0);
}

/* What SYSCALL_DEFINEx (include/linux/syscalls.h) defines for each. */
long __se_sys_fgetxattr(long descriptor, long name, long value, long size);
long __se_sys_fsetxattr(long descriptor, long name, long value, long size,
                        long flags);
long __se_sys_fremovexattr(long descriptor, long name);
long __se_sys_flistxattr(long descriptor, long names, long size);

int64_t kernel_proof_getxattr(const void *name, void *value, uint64_t size) {
  return __se_sys_fgetxattr(0, (long)name, (long)value, size);
}
int64_t kernel_proof_setxattr(const void *name, const void *value,
                              uint64_t size, uint32_t flags) {
  return __se_sys_fsetxattr(0, (long)name, (long)value, size, flags);
}
int64_t kernel_proof_removexattr(const void *name) {
  return __se_sys_fremovexattr(0, (long)name);
}
int64_t kernel_proof_listxattr(void *names, uint64_t size) {
  return __se_sys_flistxattr(0, (long)names, size);
}
