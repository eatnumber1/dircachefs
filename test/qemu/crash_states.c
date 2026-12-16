/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * crash_states - the crash states of the cache database's disk, for
 * guest/sqlite_durability.sh (plan step 12.14): reads a dm-log-writes log,
 * writes a chosen subset of its entries to a device, and reads, cuts and
 * forges SQLite WAL files and fingerprints the database a WAL recovers to.
 *
 * Written from the formats' descriptions, not from other tools' code: the
 * dm-log-writes log as the kernel's drivers/md/dm-log-writes.c lays it out
 * (Documentation/admin-guide/device-mapper/log-writes.rst), the WAL as
 * https://www.sqlite.org/fileformat2.html#walformat describes it.
 *
 * Subcommands (each exits 0 on success; on failure it says why on stderr
 * and exits 1):
 *
 *   crash_states log-info <log>
 *       "entries=<n> sectorsize=<n>": the log's entry count and the sector
 *       size its entries count in.
 *   crash_states log-list <log>
 *       One line per entry of the log, in log order: "<index> <sector>
 *       <sectors> <flags>[ <mark>]", <flags> the names of the entry's flags
 *       joined by "|" (FLUSH, FUA, DISCARD, MARK, METADATA; NONE for none),
 *       <mark> a MARK entry's name with every byte outside printable ASCII
 *       (and the backslash) written as \xHH.
 *   crash_states log-apply <log> <device> [<index>[:<from>-<to>]...]
 *       Writes the data of the entries named to <device>, in log order
 *       whatever the order of the arguments (a later write to a sector
 *       wins, as on the disk); with :<from>-<to>, only the sectors
 *       [from, to) of the entry's data, counted from its first (a write the
 *       disk tore: it promises no order or atomicity within one request);
 *       a DISCARD, a MARK or an empty FLUSH writes
 *       nothing (a discarded range keeps its old content, one of the two it
 *       may read back as; replay-log --no-discard does the same). Then
 *       fsync(2)s <device>.
 *   crash_states log-range-image <log> <device> <from> <to> <out>
 *       <out> holds a hash of every 64 KiB block of the whole of <device>
 *       (zero for a block of zeros), then what <device> has at the sectors
 *       the entries [from, to) write (the union of their ranges, sorted by
 *       sector, each sector once): what log-apply or replay-log left there.
 *   crash_states log-range-diff <log> <from> <to> <image> <device>
 *       Compares <image> (log-range-image's) with <device>: every block's
 *       hash, then the same sectors one by one. Prints nothing and exits 0
 *       if they are equal. Else it prints each differing block (the first
 *       16: its sectors, both hashes and the entries of [from, to) covering
 *       it), each run of differing sectors (the entries covering its first
 *       sector, with whose data each is there: the image's, the device's,
 *       both or neither, which names the writer that won on each side),
 *       the entries [from, to) in full (index, sector, sectors, flags) and
 *       each pair of them that write a common sector (a pair of a FUA
 *       write, with or without FLUSH, and an ordinary one is marked:
 *       dm-log-writes logs the first when it completes and the second only
 *       at the next FLUSH, so their log order is not their completion
 *       order), and exits 1. Exits 1 and says why if it cannot compare.
 *   crash_states log-cross-check <log> <replay> <cow> <from> <to>
 *                 <dmsetup> <replay-log> <mapper-dir> <snapshot-name>
 *       Both replayers on the entries [from, to): log-apply (the same
 *       function) onto a dm-snapshot of <replay> (its store <cow>) that
 *       <dmsetup> makes as <snapshot-name> and finds at <mapper-dir>/<name>,
 *       its image taken and the snapshot removed, then <replay-log> onto
 *       <replay> itself (whatever became of the snapshot: the disk must reach
 *       the epoch's end), and log-range-diff's comparison of the two. Silent
 *       and exit 0 if they agree; else it prints what differs, or which step
 *       failed, and exits 1.
 *   crash_states copy-sparse <src> <dst>
 *       Creates the file <dst> the size of <src> (a device or a file) with
 *       <src>'s content, writing only the 64 KiB blocks that are not all
 *       zeros: the rest stays a hole, which reads as zeros and on tmpfs
 *       takes no memory.
 *   crash_states wal-info <wal>
 *       "frames=<n> commits=<n> pagesize=<n> ckptseq=<n> salt=<hex>-<hex>
 *       beyond=<n> aftergap=<n>": the frames and commits SQLite's recovery
 *       accepts (below); all zero when the header is not valid (SQLite then
 *       ignores the file). beyond: the frames past the recovered ones that
 *       carry the header's salts (written in this WAL generation, but not
 *       recovered); aftergap: those of them that lie after a frame that
 *       does not (a later frame that landed while an earlier one did not).
 *   crash_states wal-commits <wal>
 *       One line per accepted commit: "<k> <end offset> <pages>", <k> from
 *       1, <end offset> the byte just past its commit frame, <pages> the
 *       page numbers its frames write, joined by ",".
 *   crash_states wal-truncate <wal> <k> <out>
 *       <out> is <wal> cut just after its k-th accepted commit (k = 0: the
 *       header only): the WAL a power loss leaves when commits after the
 *       k-th never reached the disk.
 *   crash_states wal-skip <wal> <j> <out>
 *       <out> holds commits 1..j-1 of <wal>, then commit j+1 with its
 *       frames' checksums recomputed so that SQLite accepts it, and nothing
 *       after: a WAL in which commit j was lost and commit j+1 survived,
 *       which the chained checksums make impossible for a real power loss
 *       (the oracle's known-bad input). Prints the pages commit j wrote and
 *       commit j+1 does not (which keep their content from before commit
 *       j), and fails if there are none (the result would be a prefix).
 *   crash_states db-fingerprint <db>
 *       Opens <db> read-write (a scratch copy: SQLite recovers its -wal
 *       beside it, as dcfs's next start would), requires PRAGMA
 *       integrity_check to say "ok", checkpoints every recovered frame into
 *       <db> (PRAGMA wal_checkpoint(TRUNCATE)) and closes it: the file's
 *       bytes are then the recovered database, page for page, and its
 *       md5sum the state's fingerprint.
 *
 * WAL recovery as SQLite does it: the 32-byte header is valid if its magic
 * is 0x377f0682 or 0x377f0683 (the low bit set: checksums over big-endian
 * words, else little-endian), its version 3007000, its page size a power of
 * two from 512 to 65536 and its checksum right. A frame (a 24-byte header,
 * then one page) is accepted if its page number is not 0, its salts are the
 * header's and its checksum is right, the checksum being chained: the sums
 * run on from the previous frame's (the header's for the first), over the
 * frame header's first 8 bytes and then the page. Recovery stops at the
 * first frame not accepted and keeps the frames up to the last commit frame
 * (a nonzero "database size after commit") before it.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int fail_errno(const char *what, const char *path) {
  fprintf(stderr, "crash_states: %s %s: %s\n", what, path, strerror(errno));
  return 1;
}

static int fail_msg(const char *what) {
  fprintf(stderr, "crash_states: %s\n", what);
  return 1;
}

/* Reads all of <path> into memory; NULL (errno set) on failure. */
static unsigned char *read_file(const char *path, size_t *len) {
  struct stat st;
  unsigned char *buf;
  size_t got = 0;
  int fd = open(path, O_RDONLY | O_CLOEXEC);

  if (fd < 0) return NULL;
  if (fstat(fd, &st) != 0) {
    close(fd);
    return NULL;
  }
  buf = malloc(st.st_size > 0 ? (size_t)st.st_size : 1);
  if (buf == NULL) {
    close(fd);
    return NULL;
  }
  while (got < (size_t)st.st_size) {
    ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);

    if (n <= 0) {
      if (n == 0) errno = EIO;
      free(buf);
      close(fd);
      return NULL;
    }
    got += (size_t)n;
  }
  close(fd);
  *len = got;
  return buf;
}

static int write_file(const char *path, const unsigned char *buf, size_t len) {
  size_t done = 0;
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);

  if (fd < 0) return fail_errno("open", path);
  while (done < len) {
    ssize_t n = write(fd, buf + done, len - done);

    if (n <= 0) {
      if (n == 0) errno = EIO;
      close(fd);
      return fail_errno("write", path);
    }
    done += (size_t)n;
  }
  if (close(fd) != 0) return fail_errno("close", path);
  return 0;
}

static int parse_u64(const char *s, uint64_t *out) {
  char *end = NULL;

  errno = 0;
  *out = strtoull(s, &end, 10);
  return errno == 0 && end != s && *end == '\0' ? 0 : -1;
}

/* --- dm-log-writes ---------------------------------------------------- */

/*
 * The log: sector 0 holds the super (le64 magic, le64 version, le64 entry
 * count, le32 sector size); the entries follow from the second sector, each
 * a header sector (le64 sector, le64 sector count, le64 flags, le64 data
 * length; a MARK's name, data length bytes, follows the 32 header bytes in
 * the same sector) and then, unless it is a DISCARD, its sector count of
 * data sectors. Sectors here are the log's sector size, which the entries'
 * sector numbers on the data device count in too.
 */
#define LW_MAGIC 0x6a736677736872ULL
#define LW_VERSION 1
#define LW_FLUSH (1u << 0)
#define LW_FUA (1u << 1)
#define LW_DISCARD (1u << 2)
#define LW_MARK (1u << 3)
#define LW_METADATA (1u << 4)

struct lw_entry {
  uint64_t sector;
  uint64_t nr_sectors;
  uint64_t flags;
  uint64_t data_len;
  uint64_t offset; /* of the header sector in the log */
};

struct lw_log {
  int fd;
  uint64_t sectorsize;
  uint64_t nr_entries;
  struct lw_entry *entries;
};

static uint64_t le64(const unsigned char *p) {
  uint64_t v = 0;

  for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
  return v;
}

static uint32_t le32(const unsigned char *p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

static int pread_full(int fd, void *buf, size_t len, uint64_t off) {
  size_t done = 0;

  while (done < len) {
    ssize_t n = pread(fd, (char *)buf + done, len - done, (off_t)(off + done));

    if (n <= 0) {
      if (n == 0) errno = EIO;
      return -1;
    }
    done += (size_t)n;
  }
  return 0;
}

static int pwrite_full(int fd, const void *buf, size_t len, uint64_t off) {
  size_t done = 0;

  while (done < len) {
    ssize_t n =
        pwrite(fd, (const char *)buf + done, len - done, (off_t)(off + done));

    if (n <= 0) {
      if (n == 0) errno = EIO;
      return -1;
    }
    done += (size_t)n;
  }
  return 0;
}

/* Opens <path> and indexes every entry's header. */
static int lw_open(const char *path, struct lw_log *log) {
  unsigned char super[28];
  unsigned char head[32];
  uint64_t off;

  memset(log, 0, sizeof(*log));
  log->fd = open(path, O_RDONLY | O_CLOEXEC);
  if (log->fd < 0) return fail_errno("open", path);
  if (pread_full(log->fd, super, sizeof(super), 0) != 0)
    return fail_errno("read the super of", path);
  if (le64(super) != LW_MAGIC || le64(super + 8) != LW_VERSION) {
    fprintf(stderr,
            "crash_states: %s: not a dm-log-writes log "
            "(magic %#llx, version %llu)\n",
            path, (unsigned long long)le64(super),
            (unsigned long long)le64(super + 8));
    return 1;
  }
  log->nr_entries = le64(super + 16);
  log->sectorsize = le32(super + 24);
  if (log->sectorsize < 512 || (log->sectorsize & (log->sectorsize - 1)))
    return fail_msg(
        "the log's sector size is not a power of two "
        "of at least 512");
  log->entries =
      calloc(log->nr_entries ? log->nr_entries : 1, sizeof(*log->entries));
  if (log->entries == NULL) return fail_errno("allocate the entries of", path);
  off = log->sectorsize;
  for (uint64_t i = 0; i < log->nr_entries; i++) {
    struct lw_entry *e = &log->entries[i];

    if (pread_full(log->fd, head, sizeof(head), off) != 0)
      return fail_errno("read an entry of", path);
    e->sector = le64(head);
    e->nr_sectors = le64(head + 8);
    e->flags = le64(head + 16);
    e->data_len = le64(head + 24);
    e->offset = off;
    if (e->flags == 0 && e->nr_sectors == 0) {
      fprintf(stderr,
              "crash_states: %s: entry %llu of %llu "
              "is all zeros\n",
              path, (unsigned long long)i, (unsigned long long)log->nr_entries);
      return 1;
    }
    if (e->data_len > log->sectorsize - sizeof(head))
      return fail_msg(
          "an entry's data does not fit its "
          "header sector");
    off += log->sectorsize;
    if (!(e->flags & LW_DISCARD)) off += e->nr_sectors * log->sectorsize;
  }
  return 0;
}

static void lw_flags(uint64_t flags, char *buf, size_t len) {
  static const struct {
    uint64_t bit;
    const char *name;
  } names[] = {
      {LW_FLUSH, "FLUSH"}, {LW_FUA, "FUA"},           {LW_DISCARD, "DISCARD"},
      {LW_MARK, "MARK"},   {LW_METADATA, "METADATA"},
  };
  size_t at = 0;

  buf[0] = '\0';
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (!(flags & names[i].bit)) continue;
    at += (size_t)snprintf(buf + at, len - at, "%s%s", at ? "|" : "",
                           names[i].name);
    flags &= ~names[i].bit;
  }
  if (flags)
    at += (size_t)snprintf(buf + at, len - at, "%s%#llx", at ? "|" : "",
                           (unsigned long long)flags);
  if (at == 0) snprintf(buf, len, "NONE");
}

static int cmd_log_info(const char *path) {
  struct lw_log log;

  if (lw_open(path, &log) != 0) return 1;
  printf("entries=%llu sectorsize=%llu\n", (unsigned long long)log.nr_entries,
         (unsigned long long)log.sectorsize);
  return 0;
}

static int cmd_log_list(const char *path) {
  struct lw_log log;
  unsigned char *sec;
  char flags[96];

  if (lw_open(path, &log) != 0) return 1;
  sec = malloc(log.sectorsize);
  if (sec == NULL) return fail_errno("allocate a sector for", path);
  for (uint64_t i = 0; i < log.nr_entries; i++) {
    const struct lw_entry *e = &log.entries[i];

    lw_flags(e->flags, flags, sizeof(flags));
    printf("%llu %llu %llu %s", (unsigned long long)i,
           (unsigned long long)e->sector, (unsigned long long)e->nr_sectors,
           flags);
    if ((e->flags & LW_MARK) && e->data_len > 0) {
      if (pread_full(log.fd, sec, log.sectorsize, e->offset) != 0)
        return fail_errno("read a mark of", path);
      putchar(' ');
      for (uint64_t b = 0; b < e->data_len; b++) {
        unsigned char c = sec[32 + b];

        if (c == '\0') break;
        if (c > ' ' && c < 0x7f && c != '\\')
          putchar(c);
        else
          printf("\\x%02x", c);
      }
    }
    putchar('\n');
  }
  free(sec);
  return ferror(stdout) ? fail_msg("writing stdout failed") : 0;
}

/* One entry of log-apply's list: the entry, and the sectors of its data to
 * write, [from, to) counted from its first. */
struct apply_item {
  uint64_t idx;
  uint64_t from;
  uint64_t to;
};

static int cmp_item(const void *a, const void *b) {
  const struct apply_item *x = a, *y = b;

  return x->idx < y->idx ? -1 : x->idx > y->idx;
}

/* Parses "<index>" or "<index>:<from>-<to>" against <log>. */
static int parse_item(const struct lw_log *log, const char *arg,
                      struct apply_item *it) {
  char idx_s[32], from_s[32], to_s[32];
  const char *colon = strchr(arg, ':');
  const char *dash = colon ? strchr(colon, '-') : NULL;

  if (colon == NULL) {
    if (parse_u64(arg, &it->idx) != 0 || it->idx >= log->nr_entries) return -1;
    it->from = 0;
    it->to = log->entries[it->idx].nr_sectors;
    return 0;
  }
  if (dash == NULL || (size_t)(colon - arg) >= sizeof(idx_s) ||
      (size_t)(dash - colon - 1) >= sizeof(from_s) ||
      strlen(dash + 1) >= sizeof(to_s))
    return -1;
  memcpy(idx_s, arg, (size_t)(colon - arg));
  idx_s[colon - arg] = '\0';
  memcpy(from_s, colon + 1, (size_t)(dash - colon - 1));
  from_s[dash - colon - 1] = '\0';
  strcpy(to_s, dash + 1);
  if (parse_u64(idx_s, &it->idx) != 0 || parse_u64(from_s, &it->from) != 0 ||
      parse_u64(to_s, &it->to) != 0 || it->idx >= log->nr_entries ||
      it->from >= it->to || it->to > log->entries[it->idx].nr_sectors)
    return -1;
  return 0;
}

/* Writes the data of <items> (sorted here into log order: a later write to a
 * sector must land last) to <out>, a file open on <dev>. */
static int apply_items(const struct lw_log *log, const char *path,
                       const char *dev, int out, struct apply_item *items,
                       int n) {
  unsigned char *buf = NULL;
  size_t buf_len = 0;

  qsort(items, (size_t)n, sizeof(*items), cmp_item);
  for (int i = 0; i < n; i++) {
    const struct lw_entry *e = &log->entries[items[i].idx];
    size_t len = (size_t)((items[i].to - items[i].from) * log->sectorsize);

    if ((e->flags & (LW_MARK | LW_DISCARD)) || len == 0) continue;
    if (len > buf_len) {
      free(buf);
      buf = malloc(len);
      if (buf == NULL) return fail_errno("allocate a write of", path);
      buf_len = len;
    }
    if (pread_full(log->fd, buf, len,
                   e->offset + (1 + items[i].from) * log->sectorsize) != 0)
      return fail_errno("read an entry's data from", path);
    if (pwrite_full(out, buf, len,
                    (e->sector + items[i].from) * log->sectorsize) != 0)
      return fail_errno("write", dev);
  }
  free(buf);
  return 0;
}

/* fsync(2)s and closes <out>, a file open on <dev>; it is closed whether the
 * fsync worked or not (a snapshot held open cannot be removed). */
static int finish_device(int out, const char *dev) {
  int synced = fsync(out) == 0;
  int saved = errno;
  int closed = close(out) == 0;

  if (!synced) {
    errno = saved;
    return fail_errno("fsync", dev);
  }
  if (!closed) return fail_errno("close", dev);
  return 0;
}

static int cmd_log_apply(const char *path, const char *dev, int n,
                         char **args) {
  struct lw_log log;
  struct apply_item *items;
  int out;

  if (lw_open(path, &log) != 0) return 1;
  items = calloc(n > 0 ? (size_t)n : 1, sizeof(*items));
  if (items == NULL) return fail_errno("allocate the entries for", path);
  for (int i = 0; i < n; i++) {
    if (parse_item(&log, args[i], &items[i]) != 0) {
      fprintf(stderr,
              "crash_states: no entry or sectors %s in "
              "%s (%llu entries)\n",
              args[i], path, (unsigned long long)log.nr_entries);
      return 1;
    }
  }
  out = open(dev, O_WRONLY | O_CLOEXEC);
  if (out < 0) return fail_errno("open", dev);
  if (apply_items(&log, path, dev, out, items, n) != 0) return 1;
  if (finish_device(out, dev) != 0) return 1;
  free(items);
  return 0;
}

/* The sectors the entries [from, to) write, as sorted runs without overlap
 * (a DISCARD, a MARK and an empty FLUSH write nothing). */
struct run {
  uint64_t sector;
  uint64_t count;
};

static int cmp_run(const void *a, const void *b) {
  const struct run *x = a, *y = b;

  return x->sector < y->sector ? -1 : x->sector > y->sector;
}

static int entry_writes(const struct lw_entry *e) {
  return !(e->flags & (LW_MARK | LW_DISCARD)) && e->nr_sectors > 0;
}

static int epoch_runs(const struct lw_log *log, uint64_t from, uint64_t to,
                      struct run **out, size_t *n_out) {
  struct run *runs;
  size_t n = 0, merged = 0;

  if (from > to || to > log->nr_entries)
    return fail_msg("the entries asked for are not in the log");
  runs = calloc(to - from ? to - from : 1, sizeof(*runs));
  if (runs == NULL) return fail_msg("allocating the runs failed");
  for (uint64_t i = from; i < to; i++) {
    if (!entry_writes(&log->entries[i])) continue;
    runs[n].sector = log->entries[i].sector;
    runs[n].count = log->entries[i].nr_sectors;
    n++;
  }
  qsort(runs, n, sizeof(*runs), cmp_run);
  for (size_t i = 0; i < n; i++) {
    if (merged > 0 &&
        runs[i].sector <= runs[merged - 1].sector + runs[merged - 1].count) {
      uint64_t end = runs[i].sector + runs[i].count;

      if (end > runs[merged - 1].sector + runs[merged - 1].count)
        runs[merged - 1].count = end - runs[merged - 1].sector;
    } else {
      runs[merged++] = runs[i];
    }
  }
  *out = runs;
  *n_out = merged;
  return 0;
}

static int parse_epoch(const char *from_s, const char *to_s, uint64_t *from,
                       uint64_t *to) {
  if (parse_u64(from_s, from) != 0 || parse_u64(to_s, to) != 0)
    return fail_msg("the entry range is not two numbers");
  return 0;
}

/*
 * What a replayer left on a disk, for comparing with what another left: a
 * hash of every 64 KiB block of the whole disk (zero for a block of zeros, so
 * most of a sparse disk costs a read and a compare), and the bytes of the
 * sectors the entries [from, to) write. In a file: the block count, the
 * hashes, then the bytes (all native 64-bit words and bytes).
 */
#define HASH_BLOCK (64 * 1024)

struct image {
  uint64_t nblocks;
  uint64_t *hashes;
  unsigned char *data;
  size_t data_len;
};

/* splitmix64's finalizer: a bit flipped in a word changes about half the
 * bits of what is mixed into the hash, so flips in several words do not
 * cancel. */
static uint64_t mix64(uint64_t z) {
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

/* FNV-1a over the block's words, each mixed, and where it is; zero for
 * zeros. */
static uint64_t block_hash(const unsigned char *buf, size_t len,
                           uint64_t index) {
  static const unsigned char zeros[HASH_BLOCK];
  uint64_t h = 1469598103934665603ULL;

  if (memcmp(buf, zeros, len) == 0) return 0;
  h = (h ^ mix64(index)) * 1099511628211ULL;
  for (size_t i = 0; i < len; i += 8) {
    uint64_t word = 0;

    memcpy(&word, buf + i, len - i < 8 ? len - i : 8);
    h = (h ^ mix64(word + i)) * 1099511628211ULL;
  }
  return h != 0 ? h : 1;
}

static int device_hashes(int fd, uint64_t **hashes, uint64_t *nblocks) {
  static unsigned char buf[HASH_BLOCK];
  off_t size = lseek(fd, 0, SEEK_END);

  if (size < 0) return -1;
  *nblocks = ((uint64_t)size + HASH_BLOCK - 1) / HASH_BLOCK;
  *hashes = calloc(*nblocks ? *nblocks : 1, sizeof(**hashes));
  if (*hashes == NULL) return -1;
  for (uint64_t b = 0; b < *nblocks; b++) {
    uint64_t off = b * HASH_BLOCK;
    size_t len = (uint64_t)size - off < HASH_BLOCK
                     ? (size_t)((uint64_t)size - off)
                     : HASH_BLOCK;

    if (pread_full(fd, buf, len, off) != 0) return -1;
    (*hashes)[b] = block_hash(buf, len, b);
  }
  return 0;
}

static int image_build(const struct lw_log *log, int fd, uint64_t from,
                       uint64_t to, struct image *img) {
  struct run *runs;
  size_t n, at = 0;

  memset(img, 0, sizeof(*img));
  if (epoch_runs(log, from, to, &runs, &n) != 0) return -1;
  for (size_t i = 0; i < n; i++)
    img->data_len += runs[i].count * log->sectorsize;
  img->data = malloc(img->data_len ? img->data_len : 1);
  if (img->data == NULL) return fail_msg("allocating the image failed");
  for (size_t i = 0; i < n; i++) {
    size_t bytes = runs[i].count * log->sectorsize;

    if (pread_full(fd, img->data + at, bytes,
                   runs[i].sector * log->sectorsize) != 0)
      return fail_msg("reading the sectors of the epoch failed");
    at += bytes;
  }
  free(runs);
  if (device_hashes(fd, &img->hashes, &img->nblocks) != 0)
    return fail_msg("hashing the disk failed");
  return 0;
}

/* Whether entry <e>'s data at <sector> is the <len> bytes at <bytes>. */
static int entry_has(const struct lw_log *log, const struct lw_entry *e,
                     uint64_t sector, const unsigned char *bytes, size_t len,
                     int *err) {
  unsigned char *data = malloc(len);
  int same;

  if (data == NULL ||
      pread_full(log->fd, data, len,
                 e->offset + (1 + sector - e->sector) * log->sectorsize) != 0) {
    free(data);
    *err = 1;
    return 0;
  }
  same = memcmp(data, bytes, len) == 0;
  free(data);
  return same;
}

/* Whether an entry lies between entries <i> and <j> that has a FLUSH. */
static int flush_between(const struct lw_log *log, uint64_t i, uint64_t j) {
  for (uint64_t k = i + 1; k < j; k++)
    if (log->entries[k].flags & LW_FLUSH) return 1;
  return 0;
}

/* Prints each pair of entries of [from, to) that write a common sector (the
 * earlier in the log first), with the sectors they share. A pair is marked if
 * their log order is not the order they completed in: one is a FUA write (with
 * or without FLUSH: dm-log-writes logs it when it completes) and the other an
 * ordinary one (logged at the next FLUSH, after every FUA write that
 * completed meanwhile), unless the ordinary one is the earlier in the log and
 * a FLUSH is logged between them: it was logged before that FLUSH, so it
 * completed before it, and the FUA write after it. Every marked pair is
 * printed, the others up to 64 and then a count. */
static void print_overlaps(const struct lw_log *log, uint64_t from,
                           uint64_t to) {
  enum { kMaxUnmarked = 64 };
  uint64_t unmarked = 0, not_shown = 0;

  for (uint64_t i = from; i < to; i++) {
    const struct lw_entry *a = &log->entries[i];

    if (!entry_writes(a)) continue;
    for (uint64_t j = i + 1; j < to; j++) {
      const struct lw_entry *b = &log->entries[j];
      uint64_t lo, hi;
      char fa[96], fb[96];
      int a_fua = (a->flags & LW_FUA) != 0;
      int b_fua = (b->flags & LW_FUA) != 0;
      int unordered = a_fua != b_fua && (a_fua || !flush_between(log, i, j));

      if (!entry_writes(b)) continue;
      lo = a->sector > b->sector ? a->sector : b->sector;
      hi = a->sector + a->nr_sectors < b->sector + b->nr_sectors
               ? a->sector + a->nr_sectors
               : b->sector + b->nr_sectors;
      if (lo >= hi) continue;
      if (!unordered && ++unmarked > kMaxUnmarked) {
        not_shown++;
        continue;
      }
      lw_flags(a->flags, fa, sizeof(fa));
      lw_flags(b->flags, fb, sizeof(fb));
      printf(
          "overlap: entry %llu (%s) and entry %llu (%s) both write sectors "
          "[%llu, %llu)%s\n",
          (unsigned long long)i, fa, (unsigned long long)j, fb,
          (unsigned long long)lo, (unsigned long long)hi,
          unordered ? ": a FUA write and an ordinary one, whose log "
                      "order is not their completion order"
                    : "");
    }
  }
  if (not_shown > 0)
    printf(
        "%llu more overlapping pairs, none of them a FUA write and an "
        "ordinary one, not shown\n",
        (unsigned long long)not_shown);
}

/* Compares <img> with what <fd> holds; prints what differs and returns 1 if
 * something does, 0 if not, -1 if reading failed. */
static int image_compare(const struct lw_log *log, uint64_t from, uint64_t to,
                         const struct image *img, int fd) {
  struct run *runs;
  size_t n, at = 0;
  uint64_t *hashes = NULL, nblocks = 0;
  unsigned char *disk;
  int differs = 0, err = 0, shown = 0;
  uint64_t bad_blocks = 0;

  if (device_hashes(fd, &hashes, &nblocks) != 0)
    return (fail_msg("hashing the device failed"), -1);
  if (nblocks != img->nblocks)
    return (fail_msg("the image and the device are not the same size"), -1);
  for (uint64_t b = 0; b < nblocks; b++) {
    uint64_t first_sector, last_sector;
    int covered = 0;

    if (hashes[b] == img->hashes[b]) continue;
    differs = 1;
    bad_blocks++;
    if (shown >= 16) continue;
    shown++;
    first_sector = b * HASH_BLOCK / log->sectorsize;
    last_sector = (b + 1) * HASH_BLOCK / log->sectorsize;
    printf(
        "differs: block %llu (sectors [%llu, %llu)): image (log-apply) "
        "%016llx, device (replay-log) %016llx; entries of [%llu, %llu) "
        "covering it:",
        (unsigned long long)b, (unsigned long long)first_sector,
        (unsigned long long)last_sector, (unsigned long long)img->hashes[b],
        (unsigned long long)hashes[b], (unsigned long long)from,
        (unsigned long long)to);
    for (uint64_t j = from; j < to; j++) {
      const struct lw_entry *e = &log->entries[j];

      if (!entry_writes(e) || e->sector >= last_sector ||
          e->sector + e->nr_sectors <= first_sector)
        continue;
      printf(" %llu", (unsigned long long)j);
      covered = 1;
    }
    printf("%s\n", covered ? "" : " none");
  }
  if (bad_blocks > 0)
    printf(
        "differs: %llu of %llu blocks of 64 KiB (%d shown); a block no "
        "entry covers was written by one replayer and not by the log\n",
        (unsigned long long)bad_blocks, (unsigned long long)nblocks, shown);
  free(hashes);
  if (epoch_runs(log, from, to, &runs, &n) != 0) return -1;
  disk = malloc(log->sectorsize);
  if (disk == NULL) return (fail_msg("allocating a sector failed"), -1);
  for (size_t i = 0; i < n; i++) {
    uint64_t bad_from = 0;
    int in_bad = 0;

    for (uint64_t k = 0; k <= runs[i].count; k++) {
      int bad = 0;
      uint64_t sector = runs[i].sector + k;

      if (k < runs[i].count) {
        if (pread_full(fd, disk, log->sectorsize, sector * log->sectorsize) !=
            0)
          return (fail_errno("read", "the device"), -1);
        bad = memcmp(disk, img->data + at + k * log->sectorsize,
                     log->sectorsize) != 0;
      }
      if (bad && !in_bad) {
        in_bad = 1;
        bad_from = sector;
      }
      if (!bad && in_bad) {
        const unsigned char *ours =
            img->data + at + (bad_from - runs[i].sector) * log->sectorsize;
        unsigned char *theirs = malloc(log->sectorsize);

        in_bad = 0;
        differs = 1;
        printf("differs: sectors [%llu, %llu) (%llu)\n",
               (unsigned long long)bad_from, (unsigned long long)sector,
               (unsigned long long)(sector - bad_from));
        if (theirs == NULL || pread_full(fd, theirs, log->sectorsize,
                                         bad_from * log->sectorsize) != 0)
          return (fail_msg("reading the first differing sector failed"), -1);
        printf(
            "  first sector %llu: image (log-apply) %02x%02x%02x%02x.., "
            "device (replay-log) %02x%02x%02x%02x..\n",
            (unsigned long long)bad_from, ours[0], ours[1], ours[2], ours[3],
            theirs[0], theirs[1], theirs[2], theirs[3]);
        for (uint64_t j = from; j < to; j++) {
          const struct lw_entry *e = &log->entries[j];
          int is_image, is_device;
          char flags[96];

          if (!entry_writes(e) || bad_from < e->sector ||
              bad_from >= e->sector + e->nr_sectors)
            continue;
          is_image = entry_has(log, e, bad_from, ours, log->sectorsize, &err);
          is_device =
              entry_has(log, e, bad_from, theirs, log->sectorsize, &err);
          lw_flags(e->flags, flags, sizeof(flags));
          printf(
              "  entry %llu: sector %llu, %llu sectors, %s: its data here is "
              "%s\n",
              (unsigned long long)j, (unsigned long long)e->sector,
              (unsigned long long)e->nr_sectors, flags,
              is_image && is_device ? "both"
              : is_image            ? "the image's"
              : is_device           ? "the device's"
                                    : "neither");
        }
        free(theirs);
      }
    }
    at += runs[i].count * log->sectorsize;
  }
  if (differs) {
    printf("entries [%llu, %llu) (index sector sectors flags):\n",
           (unsigned long long)from, (unsigned long long)to);
    for (uint64_t j = from; j < to; j++) {
      char flags[96];

      lw_flags(log->entries[j].flags, flags, sizeof(flags));
      printf("  %llu %llu %llu %s\n", (unsigned long long)j,
             (unsigned long long)log->entries[j].sector,
             (unsigned long long)log->entries[j].nr_sectors, flags);
    }
    print_overlaps(log, from, to);
  }
  free(disk);
  free(runs);
  if (err) return (fail_msg("reading an entry's data failed"), -1);
  return differs;
}

static int cmd_log_range_image(const char *path, const char *dev,
                               const char *from_s, const char *to_s,
                               const char *out_path) {
  struct lw_log log;
  struct image img;
  uint64_t from, to;
  unsigned char *file;
  size_t len, at;
  int fd, rc;

  if (parse_epoch(from_s, to_s, &from, &to) != 0) return 1;
  if (lw_open(path, &log) != 0) return 1;
  fd = open(dev, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return fail_errno("open", dev);
  if (image_build(&log, fd, from, to, &img) != 0) return 1;
  close(fd);
  len = sizeof(uint64_t) * (1 + img.nblocks) + img.data_len;
  file = malloc(len);
  if (file == NULL) return fail_msg("allocating the image file failed");
  memcpy(file, &img.nblocks, sizeof(uint64_t));
  at = sizeof(uint64_t);
  memcpy(file + at, img.hashes, sizeof(uint64_t) * img.nblocks);
  at += sizeof(uint64_t) * img.nblocks;
  memcpy(file + at, img.data, img.data_len);
  rc = write_file(out_path, file, len);
  free(file);
  return rc;
}

static int cmd_log_range_diff(const char *path, const char *from_s,
                              const char *to_s, const char *image_path,
                              const char *dev) {
  struct lw_log log;
  struct image img;
  struct run *runs;
  size_t n, file_len = 0, expected;
  uint64_t from, to;
  unsigned char *file;
  int fd, rc;

  if (parse_epoch(from_s, to_s, &from, &to) != 0) return 1;
  if (lw_open(path, &log) != 0) return 1;
  if (epoch_runs(&log, from, to, &runs, &n) != 0) return 1;
  memset(&img, 0, sizeof(img));
  for (size_t i = 0; i < n; i++) img.data_len += runs[i].count * log.sectorsize;
  file = read_file(image_path, &file_len);
  if (file == NULL) return fail_errno("read", image_path);
  if (file_len < sizeof(uint64_t)) return fail_msg("the image has no hashes");
  memcpy(&img.nblocks, file, sizeof(uint64_t));
  expected = sizeof(uint64_t) * (1 + img.nblocks) + img.data_len;
  if (img.nblocks > file_len || file_len != expected)
    return fail_msg(
        "the image is not the size of its hashes and the "
        "entries' sectors");
  img.hashes = (uint64_t *)(void *)(file + sizeof(uint64_t));
  img.data = file + sizeof(uint64_t) * (1 + img.nblocks);
  fd = open(dev, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return fail_errno("open", dev);
  rc = image_compare(&log, from, to, &img, fd);
  close(fd);
  return rc < 0 ? 1 : rc;
}

/* Runs <argv>, with its standard output on /dev/null if <quiet>; its exit
 * status, 127 if it could not be run, or -1 if it did not exit. */
static int run_program(char *const argv[], int quiet) {
  int status;
  pid_t pid;

  fflush(stdout);
  pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    if (quiet) {
      int null = open("/dev/null", O_WRONLY | O_CLOEXEC);

      if (null >= 0) dup2(null, 1);
    }
    execv(argv[0], argv);
    _exit(127);
  }
  if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return -1;
  return WEXITSTATUS(status);
}

/*
 * Both replayers on the epoch [from, to): the entries applied (by
 * apply_items, as log-apply applies them) to <name>, a dm-snapshot of
 * <replay> (its store <cow>) made and removed with <dmsetup> and found in
 * <mapper>, its image taken; then <replay_log> on <replay> itself; the two
 * disks compared as image_compare says. Exit 0 if they are equal (nothing
 * printed), 1 if not (what differs printed) or if a step failed (and why).
 * replay-log runs whatever became of the snapshot: the replay disk must reach
 * the epoch's end for the next epoch.
 */
static int cmd_log_cross_check(char **a) {
  const char *path = a[0], *replay = a[1], *cow = a[2];
  const char *dmsetup = a[5], *replay_log = a[6], *mapper = a[7];
  const char *name = a[8];
  struct lw_log log;
  struct image img;
  struct apply_item *items;
  uint64_t from, to;
  char table[512], start[32], limit[32], snapshot[512];
  int fd, failed = 0, created;
  off_t size;

  if (parse_epoch(a[3], a[4], &from, &to) != 0) return 1;
  if (lw_open(path, &log) != 0) return 1;
  if (from > to || to > log.nr_entries)
    return fail_msg("the entries asked for are not in the log");
  fd = open(replay, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return fail_errno("open", replay);
  size = lseek(fd, 0, SEEK_END);
  if (size < 0) return fail_errno("lseek", replay);
  snprintf(table, sizeof(table), "0 %llu snapshot %s %s N 8",
           (unsigned long long)size / 512, replay, cow);
  snprintf(snapshot, sizeof(snapshot), "%s/%s", mapper, name);
  items = calloc(to - from ? to - from : 1, sizeof(*items));
  if (items == NULL) return fail_msg("allocating the entries failed");
  for (uint64_t i = from; i < to; i++) {
    items[i - from].idx = i;
    items[i - from].to = log.entries[i].nr_sectors;
  }
  {
    char *create[] = {
        (char *)dmsetup, "create", "--noudevsync", (char *)name, "--table",
        table,           NULL};

    created = run_program(create, 0) == 0;
    if (!created) failed = fail_msg("dmsetup create of the snapshot failed");
  }
  if (created) {
    int out = open(snapshot, O_RDWR | O_CLOEXEC);

    if (out < 0) {
      failed = fail_errno("open", snapshot);
    } else if (apply_items(&log, path, snapshot, out, items,
                           (int)(to - from)) != 0) {
      close(out);
      failed = 1;
    } else if (finish_device(out, snapshot) != 0) {
      failed = 1;
    } else {
      int snap = open(snapshot, O_RDONLY | O_CLOEXEC);

      if (snap < 0) {
        failed = fail_errno("open", snapshot);
      } else {
        if (image_build(&log, snap, from, to, &img) != 0) failed = 1;
        close(snap);
      }
    }
    {
      char *remove[] = {(char *)dmsetup, "remove", "--noudevsync", (char *)name,
                        NULL};

      if (run_program(remove, 0) != 0)
        failed = fail_msg("dmsetup remove of the snapshot failed");
    }
  }
  free(items);
  if (to > from) {
    char *replay_log_argv[] = {(char *)replay_log,
                               "--log",
                               (char *)path,
                               "--replay",
                               (char *)replay,
                               "--no-discard",
                               "--start-entry",
                               start,
                               "--limit",
                               limit,
                               NULL};

    snprintf(start, sizeof(start), "%llu", (unsigned long long)from);
    snprintf(limit, sizeof(limit), "%llu", (unsigned long long)(to - from));
    if (run_program(replay_log_argv, 1) != 0)
      failed = fail_msg("replay-log failed");
  }
  if (failed) return 1;
  {
    int rc = image_compare(&log, from, to, &img, fd);

    close(fd);
    return rc < 0 ? 1 : rc;
  }
}

static int cmd_copy_sparse(const char *src, const char *dst) {
  enum { kBlock = 64 * 1024 };
  static unsigned char buf[kBlock];
  static const unsigned char zeros[kBlock];
  uint64_t size, off;
  int in, out;

  in = open(src, O_RDONLY | O_CLOEXEC);
  if (in < 0) return fail_errno("open", src);
  off = (uint64_t)lseek(in, 0, SEEK_END);
  if (off == (uint64_t)-1) return fail_errno("find the size of", src);
  size = off;
  out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (out < 0) return fail_errno("open", dst);
  if (ftruncate(out, (off_t)size) != 0) return fail_errno("size", dst);
  for (off = 0; off < size; off += kBlock) {
    size_t len = size - off < kBlock ? (size_t)(size - off) : kBlock;

    if (pread_full(in, buf, len, off) != 0) return fail_errno("read", src);
    if (memcmp(buf, zeros, len) == 0) continue;
    if (pwrite_full(out, buf, len, off) != 0) return fail_errno("write", dst);
  }
  if (close(out) != 0) return fail_errno("close", dst);
  close(in);
  return 0;
}

/* --- the WAL ---------------------------------------------------------- */

#define WAL_HEADER 32
#define WAL_FRAME_HEADER 24

static uint32_t be32(const unsigned char *p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 |
         (uint32_t)p[3];
}

static void put_be32(unsigned char *p, uint32_t v) {
  p[0] = (unsigned char)(v >> 24);
  p[1] = (unsigned char)(v >> 16);
  p[2] = (unsigned char)(v >> 8);
  p[3] = (unsigned char)v;
}

/* Runs SQLite's WAL checksum over <len> bytes (a multiple of 8) from the
 * sums in s[0], s[1]. */
static void wal_sum(int big_endian, const unsigned char *p, size_t len,
                    uint32_t s[2]) {
  for (size_t i = 0; i + 8 <= len; i += 8) {
    uint32_t x0 = big_endian ? be32(p + i) : le32(p + i);
    uint32_t x1 = big_endian ? be32(p + i + 4) : le32(p + i + 4);

    s[0] += x0 + s[1];
    s[1] += x1 + s[0];
  }
}

struct wal_commit {
  size_t first_frame; /* the commit's first frame, from 0 */
  size_t end_frame;   /* one past its commit frame */
};

struct wal {
  unsigned char *buf;
  size_t len;
  int valid;
  int big_endian;
  uint32_t pagesize;
  uint32_t ckptseq;
  uint32_t salt[2];
  size_t frames;   /* accepted, up to the last commit frame */
  size_t beyond;   /* frames after those with the header's salts */
  size_t aftergap; /* ... of them after one without */
  size_t ncommits;
  struct wal_commit *commits;
};

static size_t frame_size(const struct wal *w) {
  return WAL_FRAME_HEADER + w->pagesize;
}

static const unsigned char *frame_at(const struct wal *w, size_t i) {
  return w->buf + WAL_HEADER + i * frame_size(w);
}

/* Reads <path> and finds the frames and commits SQLite would recover. */
static int wal_read(const char *path, struct wal *w) {
  uint32_t s[2] = {0, 0};
  uint32_t magic;
  size_t cap = 16;
  size_t first = 0;

  memset(w, 0, sizeof(*w));
  w->buf = read_file(path, &w->len);
  if (w->buf == NULL) return fail_errno("read", path);
  w->commits = malloc(cap * sizeof(*w->commits));
  if (w->commits == NULL) return fail_errno("allocate the commits of", path);
  if (w->len < WAL_HEADER) return 0;
  magic = be32(w->buf);
  if (magic != 0x377f0682 && magic != 0x377f0683) return 0;
  w->big_endian = magic & 1;
  w->pagesize = be32(w->buf + 8);
  if (be32(w->buf + 4) != 3007000 || w->pagesize < 512 || w->pagesize > 65536 ||
      (w->pagesize & (w->pagesize - 1)))
    return 0;
  wal_sum(w->big_endian, w->buf, 24, s);
  if (s[0] != be32(w->buf + 24) || s[1] != be32(w->buf + 28)) return 0;
  w->valid = 1;
  w->ckptseq = be32(w->buf + 12);
  w->salt[0] = be32(w->buf + 16);
  w->salt[1] = be32(w->buf + 20);
  for (size_t i = 0; WAL_HEADER + (i + 1) * frame_size(w) <= w->len; i++) {
    const unsigned char *f = frame_at(w, i);

    if (be32(f) == 0 || be32(f + 8) != w->salt[0] || be32(f + 12) != w->salt[1])
      break;
    wal_sum(w->big_endian, f, 8, s);
    wal_sum(w->big_endian, f + WAL_FRAME_HEADER, w->pagesize, s);
    if (s[0] != be32(f + 16) || s[1] != be32(f + 20)) break;
    if (be32(f + 4) != 0) {
      if (w->ncommits == cap) {
        struct wal_commit *grown;

        cap *= 2;
        grown = realloc(w->commits, cap * sizeof(*w->commits));
        if (grown == NULL)
          return fail_errno(
              "allocate the "
              "commits of",
              path);
        w->commits = grown;
      }
      w->commits[w->ncommits].first_frame = first;
      w->commits[w->ncommits].end_frame = i + 1;
      w->ncommits++;
      w->frames = i + 1;
      first = i + 1;
    }
  }
  /* What lies past the recovered frames: this generation's frames that
   * recovery did not reach. */
  for (size_t i = w->frames, gap = 0;
       WAL_HEADER + (i + 1) * frame_size(w) <= w->len; i++) {
    const unsigned char *f = frame_at(w, i);

    if (be32(f) != 0 && be32(f + 8) == w->salt[0] &&
        be32(f + 12) == w->salt[1]) {
      w->beyond++;
      if (gap) w->aftergap++;
    } else {
      gap = 1;
    }
  }
  return 0;
}

static int cmd_wal_info(const char *path) {
  struct wal w;

  if (wal_read(path, &w) != 0) return 1;
  printf(
      "frames=%zu commits=%zu pagesize=%u ckptseq=%u "
      "salt=%08x-%08x beyond=%zu aftergap=%zu\n",
      w.frames, w.ncommits, w.pagesize, w.ckptseq, w.salt[0], w.salt[1],
      w.beyond, w.aftergap);
  return 0;
}

static int cmd_wal_commits(const char *path) {
  struct wal w;

  if (wal_read(path, &w) != 0) return 1;
  for (size_t k = 0; k < w.ncommits; k++) {
    const struct wal_commit *c = &w.commits[k];

    printf("%zu %zu ", k + 1, WAL_HEADER + c->end_frame * frame_size(&w));
    for (size_t i = c->first_frame; i < c->end_frame; i++)
      printf("%s%u", i > c->first_frame ? "," : "", be32(frame_at(&w, i)));
    putchar('\n');
  }
  return 0;
}

static int cmd_wal_truncate(const char *path, const char *k_str,
                            const char *out) {
  struct wal w;
  uint64_t k;

  if (wal_read(path, &w) != 0) return 1;
  if (!w.valid) return fail_msg("the WAL's header is not valid");
  if (parse_u64(k_str, &k) != 0 || k > w.ncommits) {
    fprintf(stderr, "crash_states: %s has %zu commits, not %s\n", path,
            w.ncommits, k_str);
    return 1;
  }
  return write_file(
      out, w.buf,
      WAL_HEADER + (k == 0 ? 0 : w.commits[k - 1].end_frame) * frame_size(&w));
}

static int page_in(const struct wal *w, const struct wal_commit *c,
                   uint32_t pgno) {
  for (size_t i = c->first_frame; i < c->end_frame; i++) {
    if (be32(frame_at(w, i)) == pgno) return 1;
  }
  return 0;
}

static int cmd_wal_skip(const char *path, const char *j_str, const char *out) {
  struct wal w;
  uint64_t j;
  const struct wal_commit *lost, *kept;
  unsigned char *forged;
  size_t at;
  uint32_t s[2] = {0, 0};
  int lost_pages = 0;

  if (wal_read(path, &w) != 0) return 1;
  if (!w.valid) return fail_msg("the WAL's header is not valid");
  if (parse_u64(j_str, &j) != 0 || j < 1 || j + 1 > w.ncommits) {
    fprintf(stderr,
            "crash_states: %s has %zu commits: no commit "
            "%s with one after it\n",
            path, w.ncommits, j_str);
    return 1;
  }
  lost = &w.commits[j - 1];
  kept = &w.commits[j];
  printf("lost pages:");
  for (size_t i = lost->first_frame; i < lost->end_frame; i++) {
    uint32_t pgno = be32(frame_at(&w, i));

    if (!page_in(&w, kept, pgno)) {
      printf(" %u", pgno);
      lost_pages++;
    }
  }
  putchar('\n');
  if (lost_pages == 0)
    return fail_msg(
        "commit j+1 rewrites every page commit j "
        "wrote: skipping j leaves a prefix");
  forged = malloc(WAL_HEADER +
                  (lost->first_frame + kept->end_frame - kept->first_frame) *
                      frame_size(&w));
  if (forged == NULL) return fail_errno("allocate the forged copy of", path);
  /* The header, and commits 1..j-1 as they are. */
  at = WAL_HEADER + lost->first_frame * frame_size(&w);
  memcpy(forged, w.buf, at);
  /* The chain's sums at the end of commit j-1. */
  s[0] = be32(w.buf + 24);
  s[1] = be32(w.buf + 28);
  if (lost->first_frame > 0) {
    const unsigned char *last = frame_at(&w, lost->first_frame - 1);

    s[0] = be32(last + 16);
    s[1] = be32(last + 20);
  }
  /* Commit j+1, its sums run on from commit j-1's. */
  for (size_t i = kept->first_frame; i < kept->end_frame; i++) {
    unsigned char *f = forged + at;

    memcpy(f, frame_at(&w, i), frame_size(&w));
    wal_sum(w.big_endian, f, 8, s);
    wal_sum(w.big_endian, f + WAL_FRAME_HEADER, w.pagesize, s);
    put_be32(f + 16, s[0]);
    put_be32(f + 20, s[1]);
    at += frame_size(&w);
  }
  return write_file(out, forged, at);
}

/* --- the database ----------------------------------------------------- */

static int cmd_db_fingerprint(const char *path) {
  sqlite3 *db = NULL;
  sqlite3_stmt *stmt = NULL;
  int rc, ok = 0, rows = 0;

  rc = sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL);
  if (rc != SQLITE_OK) {
    fprintf(stderr, "crash_states: open %s: %s\n", path,
            db ? sqlite3_errmsg(db) : sqlite3_errstr(rc));
    sqlite3_close(db);
    return 1;
  }
  rc = sqlite3_prepare_v2(db, "PRAGMA integrity_check", -1, &stmt, NULL);
  while (rc == SQLITE_OK && (rc = sqlite3_step(stmt)) == SQLITE_ROW) {
    const unsigned char *text = sqlite3_column_text(stmt, 0);

    rows++;
    ok = rows == 1 && text && strcmp((const char *)text, "ok") == 0;
    if (!ok)
      fprintf(stderr,
              "crash_states: integrity_check of %s: "
              "%s\n",
              path, text ? (const char *)text : "NULL");
    rc = SQLITE_OK;
  }
  if (rc != SQLITE_DONE || !ok) {
    if (rc != SQLITE_DONE)
      fprintf(stderr,
              "crash_states: integrity_check of %s: "
              "%s\n",
              path, sqlite3_errmsg(db));
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return 1;
  }
  sqlite3_finalize(stmt);
  rc = sqlite3_prepare_v2(db, "PRAGMA wal_checkpoint(TRUNCATE)", -1, &stmt,
                          NULL);
  if (rc == SQLITE_OK) rc = sqlite3_step(stmt);
  if (rc != SQLITE_ROW || sqlite3_column_int(stmt, 0) != 0) {
    fprintf(stderr, "crash_states: checkpoint of %s: %s\n", path,
            rc == SQLITE_ROW ? "busy" : sqlite3_errmsg(db));
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return 1;
  }
  sqlite3_finalize(stmt);
  if (sqlite3_close(db) != SQLITE_OK)
    return fail_msg("closing the database failed");
  return 0;
}

int main(int argc, char *argv[]) {
  if (argc == 3 && strcmp(argv[1], "log-info") == 0)
    return cmd_log_info(argv[2]);
  if (argc == 3 && strcmp(argv[1], "log-list") == 0)
    return cmd_log_list(argv[2]);
  if (argc >= 4 && strcmp(argv[1], "log-apply") == 0)
    return cmd_log_apply(argv[2], argv[3], argc - 4, argv + 4);
  if (argc == 7 && strcmp(argv[1], "log-range-image") == 0)
    return cmd_log_range_image(argv[2], argv[3], argv[4], argv[5], argv[6]);
  if (argc == 7 && strcmp(argv[1], "log-range-diff") == 0)
    return cmd_log_range_diff(argv[2], argv[3], argv[4], argv[5], argv[6]);
  if (argc == 11 && strcmp(argv[1], "log-cross-check") == 0)
    return cmd_log_cross_check(argv + 2);
  if (argc == 4 && strcmp(argv[1], "copy-sparse") == 0)
    return cmd_copy_sparse(argv[2], argv[3]);
  if (argc == 3 && strcmp(argv[1], "wal-info") == 0)
    return cmd_wal_info(argv[2]);
  if (argc == 3 && strcmp(argv[1], "wal-commits") == 0)
    return cmd_wal_commits(argv[2]);
  if (argc == 5 && strcmp(argv[1], "wal-truncate") == 0)
    return cmd_wal_truncate(argv[2], argv[3], argv[4]);
  if (argc == 5 && strcmp(argv[1], "wal-skip") == 0)
    return cmd_wal_skip(argv[2], argv[3], argv[4]);
  if (argc == 3 && strcmp(argv[1], "db-fingerprint") == 0)
    return cmd_db_fingerprint(argv[2]);
  fprintf(
      stderr,
      "usage: crash_states log-info <log>\n"
      "       crash_states log-list <log>\n"
      "       crash_states log-apply <log> <device> "
      "[<index>[:<from>-<to>]...]\n"
      "       crash_states log-range-image <log> <device> <from> <to> "
      "<out>\n"
      "       crash_states log-range-diff <log> <from> <to> <image> "
      "<device>\n"
      "       crash_states log-cross-check <log> <replay> <cow> <from> <to> "
      "<dmsetup> <replay-log> <mapper-dir> <snapshot-name>\n"
      "       crash_states copy-sparse <src> <dst>\n"
      "       crash_states wal-info <wal>\n"
      "       crash_states wal-commits <wal>\n"
      "       crash_states wal-truncate <wal> <k> <out>\n"
      "       crash_states wal-skip <wal> <j> <out>\n"
      "       crash_states db-fingerprint <db>\n");
  return 2;
}
