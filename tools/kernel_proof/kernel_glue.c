// SPDX-License-Identifier: GPL-2.0-only
// Compiled as a file of the kernel (kernel_bitcode.bzl), with its headers and
// its flags: the entry to the calls for the proof of the stand-ins, and what
// lies below the credentials code, which the proof does not take from the
// kernel: the allocator, RCU's wait, the console and the host that LKL runs on.

#include <linux/capability.h>
#include <linux/cred.h>
#include <linux/fs_struct.h>
#include <linux/sched.h>
#include <linux/securebits.h>
#include <linux/slab.h>
#include <linux/syscalls.h>
#include <linux/version.h>

// These two read what the ones above define.
// clang-format off
#include <asm/host_ops.h>
#include <asm/thread_info.h>
// clang-format on

#include "dcfs_kernel_glue.h"

extern signed char crucible_int8_t(const char *name);
/* The prover's, like the C library's. */
extern void *malloc(unsigned long size);

static bool may_refuse;
static bool refused;

/* Memory that holds nothing anyone may read yet, or none. */
static void *any_memory(size_t size) {
  if (may_refuse && (crucible_int8_t("allocation") & 1)) {
    refused = true;
    return NULL;
  }
  return malloc(size);
}

/* The one cache that the calls allocate from is the credentials'. */
void *kmem_cache_alloc_noprof(struct kmem_cache *cache, gfp_t flags) {
  return any_memory(sizeof(struct cred));
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0)
void *__kmalloc_noprof(DECL_TOKEN_PARAMS(size, token), gfp_t flags) {
  return any_memory(size);
}
void *__kvmalloc_node_noprof(DECL_KMALLOC_PARAMS(size, bucket, token),
                             unsigned long align, gfp_t flags, int node) {
  return any_memory(size);
}
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
void *__kmalloc_noprof(size_t size, gfp_t flags) { return any_memory(size); }
void *__kvmalloc_node_noprof(DECL_BUCKET_PARAMS(size, bucket),
                             unsigned long align, gfp_t flags, int node) {
  return any_memory(size);
}
#else
void *__kmalloc_noprof(size_t size, gfp_t flags) { return any_memory(size); }
void *__kvmalloc_node_noprof(DECL_BUCKET_PARAMS(size, bucket), gfp_t flags,
                             int node) {
  return any_memory(size);
}
#endif

/* Nothing is freed, so nothing is used after it was freed unseen: the proof
 * does not say that the kernel's memory is safe.
 */
void kfree(const void *object) {}
void kvfree(const void *address) {}
void call_rcu(struct rcu_head *head, rcu_callback_t function) {}

int _printk(const char *format, ...) { return 0; }

int suid_dumpable;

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

static struct cred *credentials(void) { return (struct cred *)current->cred; }

void kernel_proof_begin(const struct KernelProofThread *thread) {
  struct group_info *groups;

  _current_thread_info = &boot_thread_info;
  groups = groups_alloc(1);
  groups->gid[0] = KGIDT_INIT(thread->group);
  credentials()->group_info = groups;
  credentials()->fsuid = KUIDT_INIT(thread->fsuid);
  credentials()->fsgid = KGIDT_INIT(thread->fsgid);
  credentials()->cap_effective.val = thread->effective;
  credentials()->cap_permitted.val = thread->permitted;
  current->fs->umask = thread->umask;
  may_refuse = true;
}

void kernel_proof_read(struct KernelProofThread *thread) {
  const struct cred *now = credentials();

  thread->fsuid = now->fsuid.val;
  thread->fsgid = now->fsgid.val;
  thread->group_count = now->group_info->ngroups;
  thread->group = now->group_info->gid[0].val;
  thread->umask = current->fs->umask;
  thread->effective = now->cap_effective.val;
  thread->permitted = now->cap_permitted.val;
  thread->rest_unchanged =
      now->uid.val == 0 && now->euid.val == 0 && now->suid.val == 0 &&
      now->gid.val == 0 && now->egid.val == 0 && now->sgid.val == 0 &&
      now->cap_inheritable.val == 0 && now->cap_ambient.val == 0 &&
      now->cap_bset.val == CAP_FULL_SET.val &&
      now->securebits == SECUREBITS_DEFAULT && now->user == INIT_USER &&
      now->user_ns == &init_user_ns && now->ucounts == &init_ucounts &&
      current->real_cred == current->cred;
}

int32_t kernel_proof_refused(void) { return refused; }

/* What SYSCALL_DEFINEx (include/linux/syscalls.h) defines for each. */
long __se_sys_setfsuid(long uid);
long __se_sys_setfsgid(long gid);
long __se_sys_setgroups(long count, long groups);
long __se_sys_getgroups(long size, long groups);
long __se_sys_umask(long mask);
long __se_sys_capget(long header, long data);
long __se_sys_capset(long header, long data);

int64_t kernel_proof_setfsuid(int64_t uid) { return __se_sys_setfsuid(uid); }
int64_t kernel_proof_setfsgid(int64_t gid) { return __se_sys_setfsgid(gid); }
int64_t kernel_proof_setgroups(int64_t count, const void *groups) {
  return __se_sys_setgroups(count, (long)groups);
}
int64_t kernel_proof_getgroups(int64_t size, void *groups) {
  return __se_sys_getgroups(size, (long)groups);
}
int64_t kernel_proof_umask(int64_t mask) { return __se_sys_umask(mask); }
int64_t kernel_proof_capget(void *header, void *data) {
  return __se_sys_capget((long)header, (long)data);
}
int64_t kernel_proof_capset(void *header, const void *data) {
  return __se_sys_capset((long)header, (long)data);
}
