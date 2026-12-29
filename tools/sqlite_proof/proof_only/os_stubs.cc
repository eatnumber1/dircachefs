// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Linux and the C library for SQLite (its os_unix.c and the rest of the
// amalgamation are the real ones): all that a proof over SQLite trusts of them.
//
// 1. Files. kFiles of them in memory, in one directory, each up to kCapacity
//    bytes. A read gives what was last written and a write lands whole, or the
//    call fails and nothing is written (os_ghost.h says which call fails). An
//    mmap is the file's own bytes, so what one writes there the other reads.
//    What a crash leaves is LosePower's; without it a sync is only noted
//    (AllSynced).
// 2. One process, one thread. No other holds a lock, so a lock is given and
//    one asked about is free; the pthread calls do nothing, and no thread can
//    be started.
// 3. The time stands still, no variable of the environment is set, no library
//    can be loaded.
// 4. The C library's functions on strings, written out: the real ones read
//    whole words, past the end of their strings, which is an error to crux.
//
// Each has the C symbol it stands for as its `__asm__` name and a name of ours,
// so that a header's declaration (noexcept, nonnull) is not in the way.

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <iterator>
#include <span>
#include <utility>

#include "absl/base/nullability.h"
#include "bedrock/proof/crucible.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {

constinit OsGhost g_os;

// NOLINTNEXTLINE(misc-use-internal-linkage): heap.cc defines it, by this name.
void *absl_nonnull NewMemory(size_t count, size_t size) __asm__("calloc");

// One operation to crux, and not one for each byte as std::copy is here.
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names.
void *absl_nonnull CopyBytes(void *absl_nonnull to,
                             const void *absl_nonnull from,
                             size_t size) __asm__("memcpy");
void *absl_nonnull FillBytes(void *absl_nonnull to, int byte,
                             size_t size) __asm__("memset");
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr int kFiles = 5;
constexpr int kDescriptors = 12;
// The first descriptor given out: SQLite closes and opens again one below.
constexpr int kFirstDescriptor = 3;
constexpr int64_t kCapacity = int64_t{512} * 1024;
constexpr size_t kLongestName = 64;
constexpr time_t kNow = 1'800'000'000;
constexpr int kPageSize = 4096;
// The bytes of the log's index that stand for the locks on its read marks
// (sqlite3.c: UNIX_SHM_BASE, WAL_READ_LOCK, SQLITE_SHM_NLOCK).
constexpr int64_t kFirstMark = 123;
constexpr int64_t kLastMark = 127;

struct File {
  bool exists = false;
  std::array<uint8_t, kLongestName> name = {};
  int64_t size = 0;
  uint8_t *absl_nullable data = nullptr;
  bool unsynced = false;  // written while g_os.armed, and not synced since
};

// A write since the last sync of the one file that has any.
struct Write {
  int64_t start = 0;
  int64_t end = 0;
};
// More than the most that a run has (BUILD.bazel).
constexpr size_t kMostWrites = 32;

// What the disk has of that file.
struct Disk {
  bool noted = false;
  File *absl_nullable file = nullptr;
  // It, as of the last sync.
  File synced;
  std::array<Write, kMostWrites> writes = {};
  size_t count = 0;
  // What is left once the power has gone.
  bool cut = false;
  std::array<File, kFiles> left = {};
};

struct Descriptor {
  bool open = false;
  int file = 0;
};

constinit std::array<File, kFiles> g_files = {
    File{.exists = true, .name = {'/'}}};
constinit std::array<Descriptor, kDescriptors> g_descriptors;
constinit int g_errno = 0;
// The read mark that is locked exclusively, by its byte, or 0.
constinit int64_t g_exclusive_mark = 0;

constinit Disk g_disk;

int Error(int error) {
  g_errno = error;
  return -1;
}

// Whether this call is the one that fails.
bool Fails() {
  if (!g_os.armed || g_os.calls++ != g_os.fail_at) return false;
  g_os.failed = true;
  g_errno = EIO;
  if (g_os.no_memory) g_errno = ENOMEM;
  if (g_os.not_now) g_errno = EAGAIN;
  return true;
}

template <typename T>
T At(const T *absl_nonnull text, size_t i) {
  return *std::next(text, static_cast<ptrdiff_t>(i));
}

// Takes or gives back `lock`, unless this call fails.
int SetLock(const struct flock &lock) {
  bool of_mark = lock.l_start >= kFirstMark && lock.l_start <= kLastMark;
  if (Fails()) {
    g_os.mark_kept_locked =
        lock.l_type == F_UNLCK && of_mark && lock.l_start == g_exclusive_mark;
    return -1;
  }
  if (of_mark) g_exclusive_mark = lock.l_type == F_WRLCK ? lock.l_start : 0;
  return 0;
}

bool SameText(const uint8_t *absl_nonnull a, const uint8_t *absl_nonnull b) {
  size_t i = 0;
  while (At(a, i) != 0 && At(a, i) == At(b, i)) ++i;
  return At(a, i) == At(b, i);
}

// The number of the file `name`, or -1 (ENOENT).
int FileNamed(const uint8_t *absl_nonnull name) {
  for (size_t i = 0; i < g_files.size(); ++i) {
    if (g_files[i].exists && SameText(g_files[i].name.data(), name)) {
      return static_cast<int>(i);
    }
  }
  return Error(ENOENT);
}

File &FileOf(int fd) {
  return g_files[static_cast<size_t>(
      g_descriptors[static_cast<size_t>(fd)].file)];
}

// Whether a descriptor has the file, which it may after an unlink.
bool IsOpen(size_t file) {
  return std::ranges::any_of(g_descriptors, [&](const Descriptor &descriptor) {
    return descriptor.open && std::cmp_equal(descriptor.file, file);
  });
}

int Create(const uint8_t *absl_nonnull name) {
  for (size_t i = 0; i < g_files.size(); ++i) {
    File &file = g_files[i];
    if (file.exists || IsOpen(i)) continue;
    // Not an old file's bytes, which a file grown by a write far on would show.
    file.data = static_cast<uint8_t *>(NewMemory(1, size_t{kCapacity}));
    size_t end = 0;
    for (; At(name, end) != 0; ++end) file.name[end] = At(name, end);
    file.name[end] = 0;
    file.size = 0;
    file.exists = true;
    return static_cast<int>(i);
  }
  return Error(ENOSPC);
}

bool EndsWithShm(const uint8_t *absl_nonnull name) {
  constexpr std::array<uint8_t, 5> kEnd = {'-', 's', 'h', 'm', 0};
  size_t size = 0;
  while (At(name, size) != 0) ++size;
  return size >= kEnd.size() &&
         SameText(
             std::next(name, static_cast<ptrdiff_t>(size + 1 - kEnd.size())),
             kEnd.data());
}

int StatOf(int file, struct stat64 &st) {
  constexpr mode_t kMode = 0600;
  st = {};
  st.st_mode = S_IFREG | kMode;
  st.st_nlink = 1;
  st.st_dev = 1;
  st.st_ino = static_cast<ino64_t>(file) + 1;
  st.st_size = g_files[static_cast<size_t>(file)].size;
  st.st_blksize = kPageSize;
  return 0;
}

int Order(uint8_t a, uint8_t b) { return a < b ? -1 : static_cast<int>(a > b); }

// Where the first `byte` of the string `text` is, its end counted.
const uint8_t *absl_nullable Find(const uint8_t *absl_nonnull text,
                                  uint8_t byte) {
  size_t i = 0;
  while (At(text, i) != byte && At(text, i) != 0) ++i;
  return At(text, i) == byte ? std::next(text, static_cast<ptrdiff_t>(i))
                             : nullptr;
}

// How many bytes `text` starts with that are in `set`, or that are not.
size_t Span(const uint8_t *absl_nonnull text, const uint8_t *absl_nonnull set,
            bool in) {
  size_t size = 0;
  for (; At(text, size) != 0; ++size) {
    if ((Find(set, At(text, size)) != nullptr) != in) break;
  }
  return size;
}

void Copy(uint8_t *absl_nullable to, const uint8_t *absl_nullable from,
          int64_t start, int64_t end) {
  if (start >= end || to == nullptr || from == nullptr) return;
  CopyBytes(std::next(to, start), std::next(from, start),
            static_cast<size_t>(end - start));
}
void Clear(File &file) {
  uint8_t *data = file.data;
  if (data != nullptr) FillBytes(data, 0, static_cast<size_t>(file.size));
}

// Its bytes are as well.
File CopyOf(const File &file) {
  File copy = file;
  if (file.data == nullptr) return copy;
  copy.data = static_cast<uint8_t *>(NewMemory(1, size_t{kCapacity}));
  Copy(copy.data, file.data, 0, file.size);
  return copy;
}

// Before `file` is written from `start` to `end`.
void NoteWrite(File &file, int64_t start, int64_t end) {
  if (!g_disk.noted || g_disk.cut) return;
  if (g_disk.file == nullptr) {
    g_disk.file = &file;
    g_disk.synced = CopyOf(file);
  }
  CrucibleAssert(g_disk.file == &file ? 1 : 0, "two-files-not-synced",
                 __LINE__);
  if (g_disk.file != &file || g_disk.count == kMostWrites) __builtin_trap();
  // Else what an earlier write gave would be gone from `file` (Leave).
  bool overlaps = std::ranges::any_of(
      std::span(g_disk.writes).first(g_disk.count), [&](const Write &write) {
        return start < write.end && write.start < end;
      });
  CrucibleAssert(overlaps ? 0 : 1, "two-writes-of-a-place", __LINE__);
  g_disk.writes[g_disk.count++] = {.start = start, .end = end};
}

// Puts what the disk may have of write `i` into `left`. If the file is not
// `longer`, it has nothing of those after the first that is lost.
void Leave(size_t i, bool longer, File &left) {
  Write write = g_disk.writes[i];
  if (g_os.lost < i || (g_os.lost == i && g_os.lost_is_any)) {
    if (!longer) return;
    CrucibleHavocMemory(std::next(left.data, write.start),
                        static_cast<size_t>(write.end - write.start));
  } else {
    if (g_os.lost == i) {
      if (CrucibleInt8("the disk has its first half") == 0) return;
      write.end = write.start + ((write.end - write.start) / 2);
    }
    Copy(left.data, g_disk.file->data, write.start, write.end);
  }
  left.size = std::max(left.size, write.end);
}

// Notes what the disk has when the power goes now, of every file: the program
// goes on, and may write to any.
void Cut() {
  if (g_disk.cut) return;
  g_disk.cut = true;
  g_os.unsynced_writes = g_disk.count;
  for (size_t i = 0; i < g_files.size(); ++i) {
    bool synced = &g_files[i] != g_disk.file;
    g_disk.left[i] = synced ? CopyOf(g_files[i]) : g_disk.synced;
    if (synced) continue;
    bool longer = CrucibleInt8("the disk has the size after it") != 0;
    for (size_t j = 0; j < g_disk.count; ++j) Leave(j, longer, g_disk.left[i]);
  }
}

}  // namespace

void NoteWrites() { g_disk.noted = true; }

void LosePower() {
  Cut();
  g_exclusive_mark = 0;
  for (size_t i = 0; i < g_files.size(); ++i) {
    File &file = g_files[i];
    if (!file.exists) continue;
    if (EndsWithShm(file.name.data())) {
      Clear(file);
      continue;
    }
    // The bytes stay where they are, which a mapping may know.
    const File &left = g_disk.left[i];
    CrucibleAssert(left.exists ? 1 : 0, "made-after-the-cut", __LINE__);
    Copy(file.data, left.data, 0, kCapacity);
    file.size = left.size;
  }
}

bool AllSynced() {
  return std::ranges::none_of(
      g_files, [](const File &file) { return file.exists && file.unsynced; });
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the C library's functions they stand for (the `__asm__` of each).
// NOLINTBEGIN(cert-dcl50-cpp,modernize-avoid-variadic-functions): so are their
// arguments.

// SQLITE_TRANSIENT, as an address (module_text.h, step 2).
extern char g_transient __asm__("proof_minus_one");
char g_transient = 0;

int *absl_nonnull OsErrno() __asm__("__errno_location");
int *absl_nonnull OsErrno() { return &g_errno; }

// --- 1. Files ---

int OsOpen(const uint8_t *absl_nonnull name, int flags, ...) __asm__("open64");
int OsOpen(const uint8_t *absl_nonnull name, int flags, ...) {
  int file = FileNamed(name);
  if (file < 0 && (flags & O_CREAT) != 0) file = Create(name);
  if (file < 0) return -1;
  for (size_t fd = kFirstDescriptor; fd < g_descriptors.size(); ++fd) {
    if (g_descriptors[fd].open) continue;
    g_descriptors[fd] = {.open = true, .file = file};
    return static_cast<int>(fd);
  }
  return Error(EMFILE);
}

int OsClose(int fd) __asm__("close");
int OsClose(int fd) {
  g_descriptors[static_cast<size_t>(fd)].open = false;
  return 0;
}

int OsFstat(int fd, struct stat64 &st) __asm__("fstat64");
int OsFstat(int fd, struct stat64 &st) {
  return StatOf(g_descriptors[static_cast<size_t>(fd)].file, st);
}

int OsStat(const uint8_t *absl_nonnull name,
           struct stat64 &st) __asm__("stat64");
int OsStat(const uint8_t *absl_nonnull name, struct stat64 &st) {
  int file = FileNamed(name);
  return file < 0 ? -1 : StatOf(file, st);
}

int OsLstat(const uint8_t *absl_nonnull name,
            struct stat64 &st) __asm__("lstat64");
int OsLstat(const uint8_t *absl_nonnull name, struct stat64 &st) {
  return OsStat(name, st);
}

int OsAccess(const uint8_t *absl_nonnull name, int mode) __asm__("access");
int OsAccess(const uint8_t *absl_nonnull name, int /*mode*/) {
  return FileNamed(name) < 0 ? -1 : 0;
}

int OsUnlink(const uint8_t *absl_nonnull name) __asm__("unlink");
int OsUnlink(const uint8_t *absl_nonnull name) {
  int file = FileNamed(name);
  if (file < 0) return -1;
  g_files[static_cast<size_t>(file)].exists = false;
  return 0;
}

int64_t OsPread(int fd, uint8_t *absl_nonnull to, size_t size,
                int64_t at) __asm__("pread64");
int64_t OsPread(int fd, uint8_t *absl_nonnull to, size_t size, int64_t at) {
  if (Fails()) return -1;
  File &file = FileOf(fd);
  int64_t end = std::min(at + static_cast<int64_t>(size), file.size);
  if (at >= end) return 0;
  std::copy(std::next(file.data, at), std::next(file.data, end), to);
  return end - at;
}

int64_t OsPwrite(int fd, const uint8_t *absl_nonnull from, size_t size,
                 int64_t at) __asm__("pwrite64");
int64_t OsPwrite(int fd, const uint8_t *absl_nonnull from, size_t size,
                 int64_t at) {
  if (Fails()) return -1;
  File &file = FileOf(fd);
  int64_t end = at + static_cast<int64_t>(size);
  if (end > kCapacity) return Error(ENOSPC);
  NoteWrite(file, at, end);
  std::copy(from, std::next(from, static_cast<ptrdiff_t>(size)),
            std::next(file.data, at));
  file.size = std::max(file.size, end);
  file.unsynced = file.unsynced || g_os.armed;
  return static_cast<int64_t>(size);
}

int OsTruncate(int fd, int64_t size) __asm__("ftruncate64");
int OsTruncate(int fd, int64_t size) {
  if (Fails()) return -1;
  File &file = FileOf(fd);
  if (size > kCapacity) return Error(ENOSPC);
  // That a truncation is lost is not in here (NoteWrites).
  if (g_disk.noted && size < file.size) __builtin_trap();
  // Past the end there are zeros already (Create).
  for (int64_t i = size; i < file.size; ++i) *std::next(file.data, i) = 0;
  file.size = size;
  file.unsynced = file.unsynced || g_os.armed;
  return 0;
}

int OsSync(int fd) __asm__("fsync");
int OsSync(int fd) {
  if (Fails()) return -1;
  if (g_disk.noted) {
    int64_t sync = g_os.syncs++;
    if (sync == g_os.fail_at_sync) return Error(EIO);
    if (sync == g_os.cut_at_sync) Cut();
  }
  if (!g_disk.cut && g_disk.file == &FileOf(fd)) {
    // The next write notes the file as it is now.
    g_disk.file = nullptr;
    g_disk.count = 0;
  }
  FileOf(fd).unsynced = false;
  return 0;
}

void *absl_nonnull OsMap(void *absl_nullable where, size_t size, int protection,
                         int flags, int fd, int64_t at) __asm__("mmap64");
void *absl_nonnull OsMap(void *absl_nullable /*where*/, size_t /*size*/,
                         int /*protection*/, int /*flags*/, int fd,
                         int64_t at) {
  return std::next(FileOf(fd).data, at);
}

int OsUnmap(void *absl_nonnull memory, size_t size) __asm__("munmap");
int OsUnmap(void *absl_nonnull /*memory*/, size_t /*size*/) { return 0; }

// What SQLite asks for with mmap_size set only.
void *absl_nonnull OsRemap(void *absl_nonnull memory, size_t from, size_t to,
                           int flags, ...) __asm__("mremap");
void *absl_nonnull OsRemap(void *absl_nonnull /*memory*/, size_t /*from*/,
                           size_t /*to*/, int /*flags*/, ...) {
  return MAP_FAILED;
}

int64_t OsRead(int fd, void *absl_nonnull to, size_t size) __asm__("read");
int64_t OsRead(int /*fd*/, void *absl_nonnull /*to*/, size_t /*size*/) {
  return Error(EIO);
}

int64_t OsWrite(int fd, const void *absl_nonnull from,
                size_t size) __asm__("write");
int64_t OsWrite(int /*fd*/, const void *absl_nonnull /*from*/,
                size_t /*size*/) {
  return Error(EIO);
}

int64_t OsReadLink(const uint8_t *absl_nonnull name, uint8_t *absl_nonnull to,
                   size_t size) __asm__("readlink");
int64_t OsReadLink(const uint8_t *absl_nonnull /*name*/,
                   uint8_t *absl_nonnull /*to*/, size_t /*size*/) {
  return Error(EINVAL);
}

int OsMkdir(const uint8_t *absl_nonnull name, mode_t mode) __asm__("mkdir");
int OsMkdir(const uint8_t *absl_nonnull /*name*/, mode_t /*mode*/) {
  return Error(EACCES);
}
int OsRmdir(const uint8_t *absl_nonnull name) __asm__("rmdir");
int OsRmdir(const uint8_t *absl_nonnull /*name*/) { return Error(EACCES); }
int OsChmod(int fd, mode_t mode) __asm__("fchmod");
int OsChmod(int /*fd*/, mode_t /*mode*/) { return 0; }
int OsChown(int fd, uid_t uid, gid_t gid) __asm__("fchown");
int OsChown(int /*fd*/, uid_t /*uid*/, gid_t /*gid*/) { return 0; }
int OsUtimes(const uint8_t *absl_nonnull name,
             const void *absl_nullable times) __asm__("utimes");
int OsUtimes(const uint8_t *absl_nonnull /*name*/,
             const void *absl_nullable /*times*/) {
  return 0;
}

uint8_t *absl_nonnull OsDirectory(uint8_t *absl_nonnull to,
                                  size_t size) __asm__("getcwd");
uint8_t *absl_nonnull OsDirectory(uint8_t *absl_nonnull to, size_t /*size*/) {
  *to = '/';
  *std::next(to) = 0;
  return to;
}

// --- 2. One process, one thread ---

int OsControl(int fd, int command, ...) __asm__("fcntl64");
int OsControl(int /*fd*/, int command, ...) {
  if (command == F_GETLK || command == F_SETLK) {
    va_list arguments;
    va_start(arguments, command);
    struct flock &lock = *va_arg(arguments, struct flock *);
    va_end(arguments);
    if (command == F_SETLK) return SetLock(lock);
    lock.l_type = F_UNLCK;
    return 0;
  }
  return command == F_GETFD ? FD_CLOEXEC : 0;
}

uid_t OsUser() __asm__("geteuid");
uid_t OsUser() { return 0; }
pid_t OsProcess() __asm__("getpid");
pid_t OsProcess() { return 1; }

int ThreadCreate(void *absl_nonnull thread,
                 const void *absl_nullable attributes, void *absl_nonnull run,
                 void *absl_nullable argument) __asm__("pthread_create");
int ThreadCreate(void *absl_nonnull /*thread*/,
                 const void *absl_nullable /*attributes*/,
                 void *absl_nonnull /*run*/, void *absl_nullable /*argument*/) {
  return EAGAIN;
}
int ThreadJoin(uintptr_t thread,
               void *absl_nullable result) __asm__("pthread_join");
int ThreadJoin(uintptr_t /*thread*/, void *absl_nullable /*result*/) {
  return EINVAL;
}
int MutexInit(
    void *absl_nonnull mutex,
    const void *absl_nullable attributes) __asm__("pthread_mutex_init");
int MutexInit(void *absl_nonnull /*mutex*/,
              const void *absl_nullable /*attributes*/) {
  return 0;
}
int MutexDestroy(void *absl_nonnull mutex) __asm__("pthread_mutex_destroy");
int MutexDestroy(void *absl_nonnull /*mutex*/) { return 0; }
int MutexLock(void *absl_nonnull mutex) __asm__("pthread_mutex_lock");
int MutexLock(void *absl_nonnull /*mutex*/) { return 0; }
int MutexTryLock(void *absl_nonnull mutex) __asm__("pthread_mutex_trylock");
int MutexTryLock(void *absl_nonnull /*mutex*/) { return 0; }
int MutexUnlock(void *absl_nonnull mutex) __asm__("pthread_mutex_unlock");
int MutexUnlock(void *absl_nonnull /*mutex*/) { return 0; }
int AttributesInit(void *absl_nonnull attributes) __asm__(
    "pthread_mutexattr_init");
int AttributesInit(void *absl_nonnull /*attributes*/) { return 0; }
int AttributesDestroy(void *absl_nonnull attributes) __asm__(
    "pthread_mutexattr_destroy");
int AttributesDestroy(void *absl_nonnull /*attributes*/) { return 0; }
int AttributesSetType(void *absl_nonnull attributes,
                      int type) __asm__("pthread_mutexattr_settype");
int AttributesSetType(void *absl_nonnull /*attributes*/, int /*type*/) {
  return 0;
}

// --- 3. The time, the environment, libraries ---

int OsTimeOfDay(std::array<int64_t, 2> &now,
                void *absl_nullable zone) __asm__("gettimeofday");
int OsTimeOfDay(std::array<int64_t, 2> &now, void *absl_nullable /*zone*/) {
  now = {kNow, 0};  // a timeval: seconds and microseconds
  return 0;
}
time_t OsTime(time_t *absl_nullable now) __asm__("time");
time_t OsTime(time_t *absl_nullable now) {
  if (now != nullptr) *now = kNow;
  return kNow;
}
int OsSleep(const timespec *absl_nonnull time,
            timespec *absl_nullable left) __asm__("nanosleep");
int OsSleep(const timespec *absl_nonnull /*time*/,
            timespec *absl_nullable /*left*/) {
  return 0;
}
const tm *absl_nullable OsLocalTime(const time_t *absl_nonnull time) __asm__(
    "localtime");
const tm *absl_nullable OsLocalTime(const time_t *absl_nonnull /*time*/) {
  return nullptr;
}
int64_t OsConfiguration(int name) __asm__("sysconf");
int64_t OsConfiguration(int /*name*/) { return kPageSize; }
const uint8_t *absl_nullable OsVariable(
    const uint8_t *absl_nonnull name) __asm__("getenv");
const uint8_t *absl_nullable OsVariable(const uint8_t *absl_nonnull /*name*/) {
  return nullptr;
}
void *absl_nullable LibraryOpen(const uint8_t *absl_nullable name,
                                int flags) __asm__("dlopen");
void *absl_nullable LibraryOpen(const uint8_t *absl_nullable /*name*/,
                                int /*flags*/) {
  return nullptr;
}
int LibraryClose(void *absl_nullable library) __asm__("dlclose");
int LibraryClose(void *absl_nullable /*library*/) { return 0; }
const uint8_t *absl_nullable LibraryError() __asm__("dlerror");
const uint8_t *absl_nullable LibraryError() { return nullptr; }
void *absl_nullable LibrarySymbol(
    void *absl_nullable library,
    const uint8_t *absl_nonnull name) __asm__("dlsym");
void *absl_nullable LibrarySymbol(void *absl_nullable /*library*/,
                                  const uint8_t *absl_nonnull /*name*/) {
  return nullptr;
}

// --- 4. Strings ---

int StringCompare(const uint8_t *absl_nonnull a,
                  const uint8_t *absl_nonnull b) __asm__("strcmp");
int StringCompare(const uint8_t *absl_nonnull a,
                  const uint8_t *absl_nonnull b) {
  size_t i = 0;
  while (At(a, i) != 0 && At(a, i) == At(b, i)) ++i;
  return Order(At(a, i), At(b, i));
}

int StringCompareN(const uint8_t *absl_nonnull a, const uint8_t *absl_nonnull b,
                   size_t size) __asm__("strncmp");
int StringCompareN(const uint8_t *absl_nonnull a, const uint8_t *absl_nonnull b,
                   size_t size) {
  for (size_t i = 0; i < size; ++i) {
    if (At(a, i) != At(b, i) || At(a, i) == 0) return Order(At(a, i), At(b, i));
  }
  return 0;
}

int MemoryCompare(const uint8_t *absl_nonnull a, const uint8_t *absl_nonnull b,
                  size_t size) __asm__("memcmp");
int MemoryCompare(const uint8_t *absl_nonnull a, const uint8_t *absl_nonnull b,
                  size_t size) {
  for (size_t i = 0; i < size; ++i) {
    if (At(a, i) != At(b, i)) return Order(At(a, i), At(b, i));
  }
  return 0;
}

int MemoryDiffers(const uint8_t *absl_nonnull a, const uint8_t *absl_nonnull b,
                  size_t size) __asm__("bcmp");
int MemoryDiffers(const uint8_t *absl_nonnull a, const uint8_t *absl_nonnull b,
                  size_t size) {
  return MemoryCompare(a, b, size);
}

const uint8_t *absl_nullable StringFind(const uint8_t *absl_nonnull text,
                                        int byte) __asm__("strchr");
const uint8_t *absl_nullable StringFind(const uint8_t *absl_nonnull text,
                                        int byte) {
  return Find(text, static_cast<uint8_t>(byte));
}

const uint8_t *absl_nullable StringFindLast(const uint8_t *absl_nonnull text,
                                            int byte) __asm__("strrchr");
const uint8_t *absl_nullable StringFindLast(const uint8_t *absl_nonnull text,
                                            int byte) {
  const uint8_t *last = nullptr;
  for (const uint8_t *next = Find(text, static_cast<uint8_t>(byte));
       next != nullptr;
       next = *next == 0 ? nullptr
                         : Find(std::next(next), static_cast<uint8_t>(byte))) {
    last = next;
  }
  return last;
}

const uint8_t *absl_nullable MemoryFind(const uint8_t *absl_nonnull memory,
                                        int byte,
                                        size_t size) __asm__("memchr");
const uint8_t *absl_nullable MemoryFind(const uint8_t *absl_nonnull memory,
                                        int byte, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    if (At(memory, i) == static_cast<uint8_t>(byte)) {
      return std::next(memory, static_cast<ptrdiff_t>(i));
    }
  }
  return nullptr;
}

size_t StringSpan(const uint8_t *absl_nonnull text,
                  const uint8_t *absl_nonnull set) __asm__("strspn");
size_t StringSpan(const uint8_t *absl_nonnull text,
                  const uint8_t *absl_nonnull set) {
  return Span(text, set, true);
}
size_t StringSpanNot(const uint8_t *absl_nonnull text,
                     const uint8_t *absl_nonnull set) __asm__("strcspn");
size_t StringSpanNot(const uint8_t *absl_nonnull text,
                     const uint8_t *absl_nonnull set) {
  return Span(text, set, false);
}

// NOLINTEND(cert-dcl50-cpp,modernize-avoid-variadic-functions)
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
