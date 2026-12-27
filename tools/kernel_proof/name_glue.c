// SPDX-License-Identifier: GPL-2.0-only
// Compiled as a file of the kernel (kernel_bitcode.bzl), with its headers and
// its flags: the entry to the calls on names for the proof of the stand-ins,
// and what lies below the file system code (fs/namei.c, fs/dcache.c,
// fs/namespace.c, ramfs), which the proof does not take from the kernel.

#include <linux/cred.h>
#include <linux/err.h>
#include <linux/fdtable.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/idr.h>
#include <linux/init_task.h>
#include <linux/list_lru.h>
#include <linux/memblock.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/nsproxy.h>
#include <linux/percpu.h>
#include <linux/ramfs.h>
#include <linux/rbtree.h>
#include <linux/sched.h>
#include <linux/shrinker.h>
#include <linux/slab.h>
#include <linux/syscalls.h>
#include <linux/task_work.h>
#include <linux/user_namespace.h>
#include <linux/version.h>
#include <linux/vmstat.h>
#include <linux/xarray.h>

// These read what the ones above define.
// clang-format off
#include <asm/host_ops.h>
#include <asm/thread_info.h>

#include "mount.h"
// clang-format on

#include "dcfs_name_glue.h"

extern signed char crucible_int8_t(const char *name);
extern s64 crucible_int64_t(const char *name);
extern void crucible_havoc_memory(void *memory, unsigned long size);
/* The prover's, like the C library's. */
extern void *malloc(unsigned long size);

/* A pointer that is an errno (ERR_PTR) is a number at the end of the address
 * space, and the prover compares no pointer with a number but 0. So here it is
 * a pointer into this array (names.bzl has the kernel call these three). No
 * file defines the array: to read or write there ends the proof with an error,
 * as it would end the kernel.
 */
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
/* The kernel asks for the errno of an address too, before it looks whether it
 * is one: that is any number.
 */
long kernel_proof_error_of(const void *pointer) {
  if (!pointer) return 0;
  if (kernel_proof_is_error(pointer)) return errors - (const char *)pointer;
  return crucible_int64_t("errno-of-an-address");
}

/* What crux-llvm 0.12 lacks of LLVM's own functions (kernel_bitcode.bzl). */
unsigned long kernel_proof_uadd_sat(unsigned long one, unsigned long other) {
  unsigned long sum = one + other;

  return sum < one ? ULONG_MAX : sum;
}
unsigned long kernel_proof_usub_sat(unsigned long from, unsigned long less) {
  return from < less ? 0 : from - less;
}
void *kernel_proof_returnaddress(int level) { return NULL; }

/* Memory: any bytes, or zeros where the caller asks for them, or none. */
static bool may_refuse;
static bool refused;

static void *any_memory(size_t size, gfp_t flags) {
  void *memory;

  if (may_refuse && (crucible_int8_t("allocation") & 1)) {
    refused = true;
    return NULL;
  }
  memory = malloc(size);
  if (flags & __GFP_ZERO)
    __builtin_memset(memory, 0, size);
  else
    crucible_havoc_memory(memory, size);
  return memory;
}

struct cache {
  size_t size;
  void (*constructor)(void *object);
};

struct kmem_cache *__kmem_cache_create_args(const char *name, unsigned int size,
                                            struct kmem_cache_args *args,
                                            slab_flags_t flags) {
  struct cache *cache = malloc(sizeof(*cache));

  cache->size = size;
  cache->constructor = args ? args->ctor : NULL;
  return (struct kmem_cache *)cache;
}

static void *any_object(struct kmem_cache *of, gfp_t flags) {
  struct cache *cache = (struct cache *)of;
  void *object = any_memory(cache->size, flags);

  if (object && cache->constructor) cache->constructor(object);
  return object;
}

void *kmem_cache_alloc_noprof(struct kmem_cache *cache, gfp_t flags) {
  return any_object(cache, flags);
}
void *kmem_cache_alloc_lru_noprof(struct kmem_cache *cache,
                                  struct list_lru *lru, gfp_t flags) {
  return any_object(cache, flags);
}

/* kmalloc picks one of these for a size, and passes it to the next. */
kmem_buckets kmalloc_caches[NR_KMALLOC_TYPES];
void *__kmalloc_cache_noprof(struct kmem_cache *cache, gfp_t flags,
                             size_t size) {
  return any_memory(size, flags);
}
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0)
void *__kmalloc_noprof(DECL_TOKEN_PARAMS(size, token), gfp_t flags) {
  return any_memory(size, flags);
}
void *__kmalloc_node_track_caller_noprof(DECL_KMALLOC_PARAMS(size, bucket,
                                                             token),
                                         gfp_t flags, int node,
                                         unsigned long caller) {
  return any_memory(size, flags);
}
#else
void *__kmalloc_noprof(size_t size, gfp_t flags) {
  return any_memory(size, flags);
}
void *__kmalloc_node_track_caller_noprof(DECL_BUCKET_PARAMS(size, bucket),
                                         gfp_t flags, int node,
                                         unsigned long caller) {
  return any_memory(size, flags);
}
#endif
/* mm/percpu.c zeroes it, whatever the flags. */
void __percpu *pcpu_alloc_noprof(size_t size, size_t align, bool reserved,
                                 gfp_t flags) {
  return (void __percpu *)any_memory(size, flags | __GFP_ZERO);
}

/* Nothing is freed, so nothing is used after it was freed unseen: the proof
 * does not say that the kernel's memory is safe.
 */
void kmem_cache_free(struct kmem_cache *cache, void *object) {}
void kfree(const void *object) {}
void kvfree(const void *address) {}
void free_percpu(void __percpu *memory) {}
void call_rcu(struct rcu_head *head, rcu_callback_t function) {}

/* The hash tables of the boot, with two chains each. */
void *alloc_large_system_hash(const char *name, unsigned long bucket_size,
                              unsigned long entries, int scale, int flags,
                              unsigned int *shift, unsigned int *mask,
                              unsigned long low, unsigned long high) {
  if (shift) *shift = 1;
  if (mask) *mask = 1;
  return any_memory(2 * bucket_size, __GFP_ZERO);
}

/* What the boot sizes its limits by: no limit is reached. */
atomic_long_t _totalram_pages = ATOMIC_LONG_INIT(16384);
atomic_long_t vm_zone_stat[NR_VM_ZONE_STAT_ITEMS];

/* The lists of what may be freed when memory is short, which it never is. */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
int __list_lru_init(struct list_lru *lru, bool memcg_aware,
                    struct shrinker *shrinker) {
  return 0;
}
#else
int __list_lru_init(struct list_lru *lru, bool memcg_aware,
                    struct lock_class_key *key, struct shrinker *shrinker) {
  return 0;
}
#endif
void list_lru_destroy(struct list_lru *lru) {}
bool list_lru_add_obj(struct list_lru *lru, struct list_head *item) {
  return true;
}
bool list_lru_del_obj(struct list_lru *lru, struct list_head *item) {
  return true;
}
struct shrinker *shrinker_alloc(unsigned int flags, const char *format, ...) {
  return any_memory(sizeof(struct shrinker), __GFP_ZERO);
}
void shrinker_register(struct shrinker *shrinker) {}
void shrinker_free(struct shrinker *shrinker) {}

/* There is one thread: every lock is free, and nobody waits. The kernel's own
 * locks keep bits in a pointer, and order two of them by address.
 */
void mutex_lock(struct mutex *lock) {}
void mutex_unlock(struct mutex *lock) {}
int mutex_trylock(struct mutex *lock) { return 1; }
void down_read(struct rw_semaphore *lock) {}
int down_read_trylock(struct rw_semaphore *lock) { return 1; }
int down_read_killable(struct rw_semaphore *lock) { return 0; }
void up_read(struct rw_semaphore *lock) {}
void down_write(struct rw_semaphore *lock) {}
int down_write_trylock(struct rw_semaphore *lock) { return 1; }
int down_write_killable(struct rw_semaphore *lock) { return 0; }
void up_write(struct rw_semaphore *lock) {}
void downgrade_write(struct rw_semaphore *lock) {}
void lock_two_nondirectories(struct inode *one, struct inode *other) {}
void unlock_two_nondirectories(struct inode *one, struct inode *other) {}
void wake_up_var(void *variable) {}
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
void wake_up_bit(unsigned long *word, int bit) {}
#else
void wake_up_bit(void *word, int bit) {}
#endif
int __wake_up(struct wait_queue_head *head, unsigned int mode, int count,
              void *key) {
  return 0;
}
int __cond_resched(void) { return 0; }
/* What a call leaves for later, once the caller has its answer: here the rest
 * of the close of a file that was opened in vain (fs/file_table.c, ____fput),
 * which changes no name. It is not done.
 */
int task_work_add(struct task_struct *task, struct callback_head *work,
                  enum task_work_notify_mode mode) {
  return 0;
}

/* The mounts, which no call here changes: their ids, and the tree of them. The
 * kernel's own keep bits in pointers. The one mount can be written.
 */
int __xa_alloc(struct xarray *array, u32 *id, void *entry,
               struct xa_limit limit, gfp_t flags) {
  static u32 last;

  *id = ++last;
  return 0;
}
int ida_alloc_range(struct ida *ida, unsigned int min, unsigned int max,
                    gfp_t flags) {
  static int last;

  return ++last;
}
int proc_alloc_inum(unsigned int *number) {
  *number = 1;
  return 0;
}
void rb_insert_color(struct rb_node *node, struct rb_root *root) {}
void rb_erase(struct rb_node *node, struct rb_root *root) {}
int mnt_get_write_access(struct vfsmount *mount) { return 0; }
void mnt_put_write_access(struct vfsmount *mount) {}
int mnt_want_write(struct vfsmount *mount) { return 0; }
void mnt_drop_write(struct vfsmount *mount) {}

/* No page of a file is cached: the page cache is an xarray. So a symlink's
 * target, which ramfs keeps there, is not looked at.
 */
int page_symlink(struct inode *inode, const char *target, int length) {
  return any_memory(1, 0) ? 0 : -ENOMEM;
}
void truncate_inode_pages_final(struct address_space *pages) {}
void file_ra_state_init(struct file_ra_state *ahead,
                        struct address_space *pages) {}
void inode_wait_for_writeback(struct inode *inode) {}
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0)
void inode_io_list_del(struct inode *inode) {}
/* No mount here has "lazytime", so no inode is in this state: one that was
 * would be tried again without end.
 */
bool sync_lazytime(struct inode *inode) {
  return inode_state_read_once(inode) & I_DIRTY_TIME;
}
#elif LINUX_VERSION_CODE < KERNEL_VERSION(6, 18, 0)
int inode_has_buffers(struct inode *inode) { return 0; }
#endif

/* File systems that the boot starts besides. */
void kernfs_init(void) {}
int sysfs_init(void) { return 0; }
void shmem_init(void) {}
void bdev_cache_init(void) {}
void chrdev_init(void) {}
struct kobject *kobject_create_and_add(const char *name,
                                       struct kobject *parent) {
  return NULL;
}

/* A clock that stands: no time is looked at. */
static void read_clock(struct timespec64 *time) {
  time->tv_sec = 1000;
  time->tv_nsec = 0;
}
void ktime_get_coarse_real_ts64(struct timespec64 *time) { read_clock(time); }
void ktime_get_coarse_real_ts64_mg(struct timespec64 *time) {
  read_clock(time);
}
void ktime_get_real_ts64_mg(struct timespec64 *time) { read_clock(time); }

/* The kernel's own copy whole words, past the end of the text. */
ssize_t sized_strscpy(char *to, const char *from, size_t size) {
  size_t at;

  for (at = 0; at < size; at++) {
    to[at] = from[at];
    if (!from[at]) return at;
  }
  if (size) to[size - 1] = 0;
  return -E2BIG;
}
long strncpy_from_user(char *to, const char __user *from, long size) {
  long at;

  for (at = 0; at < size; at++) {
    to[at] = ((const char *)from)[at];
    if (!to[at]) return at;
  }
  return size;
}

int _printk(const char *format, ...) { return 0; }

int suid_dumpable;

static void *host_memcpy(void *to, const void *from, unsigned long size) {
  return __builtin_memcpy(to, from, size);
}
static void *host_memmove(void *to, const void *from, unsigned long size) {
  return __builtin_memmove(to, from, size);
}
static void *host_memset(void *to, int byte, unsigned long size) {
  return __builtin_memset(to, byte, size);
}
static struct lkl_host_operations host = {
    .memcpy = host_memcpy,
    .memmove = host_memmove,
    .memset = host_memset,
};
struct lkl_host_operations *lkl_ops = &host;

/* The kernel's linker script lays this out. */
static struct thread_info boot_thread_info = INIT_THREAD_INFO(init_task);

extern void vfs_caches_init_early(void);
extern void vfs_caches_init(void);

void kernel_proof_boot(void) {
  int type;

  _current_thread_info = &boot_thread_info;
  /* As kernel/fork.c:fork_init, which has a number for it. */
  for (type = 0; type < UCOUNT_COUNTS; type++)
    init_user_ns.ucount_max[type] = 1024;
  /* The caller is a process, as the boot's first thread is from
   * fs/exec.c:begin_new_exec on.
   */
  current->flags &= ~PF_KTHREAD;
  vfs_caches_init_early();
  vfs_caches_init();
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0)
  /* As fs/fs_struct.c:init_userspace_fs: the boot's own root is a file system
   * that stays empty, with the ramfs mounted on it.
   */
  {
    struct mount *top = topmost_overmount(current->nsproxy->mnt_ns->root);
    struct path root = {.mnt = &top->mnt, .dentry = top->mnt.mnt_root};

    set_fs_root(current->fs, &root);
    set_fs_pwd(current->fs, &root);
  }
#endif
}

void kernel_proof_may_refuse(void) { may_refuse = true; }
int32_t kernel_proof_refused(void) { return refused; }

/* The objects that were asked for, by their number less 1. An inode is not used
 * again for another: none is freed.
 */
#define MAX_OBJECTS 8
static struct inode *objects[MAX_OBJECTS];
static uint64_t object_count;

static uint64_t number_of(struct inode *inode) {
  uint64_t at;

  for (at = 0; at < object_count; at++)
    if (objects[at] == inode) return at + 1;
  objects[object_count++] = inode;
  return object_count;
}

uint64_t kernel_proof_root(void) {
  return number_of(d_inode(current->fs->root.dentry));
}

/* A name in ramfs is a dentry of its directory's, and nothing else. */
static struct dentry *dentry_of(uint64_t object) {
  struct hlist_node *first = objects[object - 1]->i_dentry.first;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0)
  return hlist_entry_safe(first, struct dentry, d_alias);
#else
  return hlist_entry_safe(first, struct dentry, d_u.d_alias);
#endif
}

uint64_t kernel_proof_object_in(uint64_t directory, const void *name) {
  struct dentry *parent = dentry_of(directory);
  struct dentry *child;

  if (!parent) return 0;
  hlist_for_each_entry(child, &parent->d_children, d_sib) {
    if (simple_positive(child) && child->d_name.len == 1 &&
        child->d_name.name[0] == *(const unsigned char *)name)
      return number_of(d_inode(child));
  }
  return 0;
}

uint32_t kernel_proof_names_in(uint64_t object) {
  struct dentry *parent;
  struct dentry *child;
  uint32_t count = 0;

  if (!S_ISDIR(objects[object - 1]->i_mode)) return 0;
  parent = dentry_of(object);
  if (!parent) return 0;
  hlist_for_each_entry(child, &parent->d_children,
                       d_sib) if (simple_positive(child)) count++;
  return count;
}

uint32_t kernel_proof_links(uint64_t object) {
  return objects[object - 1]->i_nlink;
}
uint32_t kernel_proof_mode(uint64_t object) {
  return objects[object - 1]->i_mode;
}
uint64_t kernel_proof_opened(int64_t descriptor) {
  return number_of(file_inode(files_lookup_fd_raw(current->files, descriptor)));
}

/* What SYSCALL_DEFINEx (include/linux/syscalls.h) defines for each. */
long __se_sys_openat(long directory, long path, long flags, long mode);
long __se_sys_mkdirat(long directory, long path, long mode);
long __se_sys_mknodat(long directory, long path, long mode, long device);
long __se_sys_symlinkat(long target, long directory, long path);
long __se_sys_linkat(long from, long path, long to, long name, long flags);
long __se_sys_unlinkat(long directory, long path, long flags);
long __se_sys_renameat2(long from, long path, long to, long name, long flags);

int64_t kernel_proof_openat(int64_t directory, const void *path, int64_t flags,
                            int64_t mode) {
  return __se_sys_openat(directory, (long)path, flags, mode);
}
int64_t kernel_proof_mkdirat(int64_t directory, const void *path,
                             int64_t mode) {
  return __se_sys_mkdirat(directory, (long)path, mode);
}
int64_t kernel_proof_mknodat(int64_t directory, const void *path, int64_t mode,
                             int64_t device) {
  return __se_sys_mknodat(directory, (long)path, mode, device);
}
int64_t kernel_proof_symlinkat(const void *target, int64_t directory,
                               const void *path) {
  return __se_sys_symlinkat((long)target, directory, (long)path);
}
int64_t kernel_proof_linkat(int64_t from, const void *path, int64_t to,
                            const void *name, int64_t flags) {
  return __se_sys_linkat(from, (long)path, to, (long)name, flags);
}
int64_t kernel_proof_unlinkat(int64_t directory, const void *path,
                              int64_t flags) {
  return __se_sys_unlinkat(directory, (long)path, flags);
}
int64_t kernel_proof_renameat2(int64_t from, const void *path, int64_t to,
                               const void *name, int64_t flags) {
  return __se_sys_renameat2(from, (long)path, to, (long)name, flags);
}
