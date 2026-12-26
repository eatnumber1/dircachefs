/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/pidfd.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

#include "tools/base/testutil.h"

static void print_err(int err) {
  const char *name = strerrorname_np(err);

  printf("ERR %s\n", name ? name : "UNKNOWN");
}

/* The event source for a process: a pidfd, readable once it has exited.
 * Returns -1 with *gone set when there is none to watch because it is already
 * gone (or no pid was given: *gone stays 0). */
int watch_pid(const char *pid_str, int *gone) {
  long pid = pid_str == NULL ? 0 : atol(pid_str);
  int fd;

  *gone = 0;
  if (pid <= 0) return -1;
  fd = pidfd_open((pid_t)pid, 0);
  if (fd == -1) *gone = 1;
  return fd;
}

int cmd_waitexit(char *const pids[], int count) {
  int k;

  for (k = 0; k < count; k++) {
    struct pollfd p;
    int gone, pfd = watch_pid(pids[k], &gone);

    if (gone) continue;
    if (pfd == -1) {
      fprintf(stderr, "testutil waitexit: not a pid: %s\n", pids[k]);
      return 2;
    }
    p = (struct pollfd){.fd = pfd, .events = POLLIN};
    for (;;) {
      p.revents = 0;
      int rc = poll(&p, 1, -1);
      if (rc == -1) {
        if (errno == EINTR) continue;
        print_err(errno);
        close(pfd);
        return 2;
      }
      if (rc > 0 && (p.revents & (POLLIN | POLLHUP | POLLERR))) {
        break;
      }
    }
    close(pfd);
  }
  return 0;
}

/* waitcount: a predicate over a counters file of lines "<key> <decimal>".
 * KEY>=N and KEY==N compare one counter; A-a0==B-b0 compares two counters
 * each less its own starting value. No predicate holds of a file that is not
 * there yet or is empty; a key that a file with text lacks is an error: the
 * daemon writes a line for each counter from the start, 0 too, so an absent one
 * is a mistake or a broken counter (F4076). */
struct count_pred {
  const char *text;
  char left[256];
  char right[256];
  int diff;
  int at_least;
  long long left_base, right_base, n;
};

static int parse_count(const char *s, long long *out) {
  char *end;

  if (*s < '0' || *s > '9') return 0;
  errno = 0;
  *out = strtoll(s, &end, 10);
  return errno == 0 && *end == '\0';
}

/* "KEY-N" into key and N: the split is at the last '-'. */
static int parse_keyed(const char *s, size_t len, char *key, long long *base) {
  char buf[256];
  const char *dash;

  if (len == 0 || len >= sizeof(buf)) return 0;
  memcpy(buf, s, len);
  buf[len] = '\0';
  dash = strrchr(buf, '-');
  if (dash == NULL || dash == buf || !parse_count(dash + 1, base)) return 0;
  memcpy(key, buf, (size_t)(dash - buf));
  key[dash - buf] = '\0';
  return 1;
}

static int parse_pred(const char *text, struct count_pred *p) {
  const char *op = strstr(text, ">=");
  size_t klen;

  memset(p, 0, sizeof(*p));
  p->text = text;
  if (op != NULL) {
    p->at_least = 1;
  } else {
    op = strstr(text, "==");
    if (op == NULL) return 0;
  }
  klen = (size_t)(op - text);
  if (klen == 0 || klen >= sizeof(p->left)) return 0;
  if (parse_count(op + 2, &p->n)) {
    memcpy(p->left, text, klen);
    return 1;
  }
  if (p->at_least) return 0;
  p->diff = 1;
  return parse_keyed(text, klen, p->left, &p->left_base) &&
         parse_keyed(op + 2, strlen(op + 2), p->right, &p->right_base);
}

static void say_line(void (*fill)(FILE *line, const void *arg),
                     const void *arg);

/* A counters file and what was read of it. */
struct counters {
  const char *file, *text;
};

struct absent {
  const char *file, *key;
  int klen;
  const char *lacks; /* what the file has not: "counter", say */
  int is_absent;
};

static void fill_absent(FILE *line, const void *arg) {
  const struct absent *a = arg;

  if (a->key == NULL)
    fprintf(line, "testutil: no counters in %s\n", a->file);
  else
    fprintf(line, "testutil: %s has no %s %.*s%s\n", a->file, a->lacks, a->klen,
            a->key, a->is_absent ? ": an absent counter is not 0" : "");
}

/* Ends testutil with status 2, saying what `a.file` lacks: no caller can go on
 * with a number then. */
static void __attribute__((noreturn)) fail_absent(struct absent a) {
  say_line(fill_absent, &a);
  exit(2);
}

/* The value of the counter whose name is the `klen` bytes at `key`; ends
 * testutil if it is not there, or is no number that ends its line (a text cut
 * short in one). */
static long long counter_named(struct counters from, const char *key,
                               size_t klen) {
  const char *line = from.text;

  while (*line != '\0') {
    if (strncmp(line, key, klen) == 0 && line[klen] == ' ') {
      const char *digits = line + klen + 1;
      char *end;
      long long value = strtoll(digits, &end, 10);

      if (end == digits || *end != '\n')
        fail_absent((struct absent){.file = from.file,
                                    .key = key,
                                    .klen = (int)klen,
                                    .lacks = "number for the counter"});
      return value;
    }
    line = strchr(line, '\n');
    if (line == NULL) break;
    line++;
  }
  fail_absent((struct absent){.file = from.file,
                              .key = key,
                              .klen = (int)klen,
                              .lacks = "counter",
                              .is_absent = 1});
}

static long long counter_value(struct counters from, const char *key) {
  return counter_named(from, key, strlen(key));
}

/* The sum of the counters of "A+B+..." (a key that has no '+' is one). */
static long long counter_sum(struct counters from, const char *keys) {
  const char *plus;
  long long total = 0;

  while ((plus = strchr(keys, '+')) != NULL) {
    total += counter_named(from, keys, (size_t)(plus - keys));
    keys = plus + 1;
  }
  return total + counter_value(from, keys);
}

static int pred_holds(struct counters now, const struct count_pred *p) {
  long long v;

  if (now.text[0] == '\0') return 0;
  v = counter_sum(now, p->left) - p->left_base;
  if (p->diff) return v == counter_sum(now, p->right) - p->right_base;
  return p->at_least ? v >= p->n : v == p->n;
}

/* The text of the file `path` into `text`, empty if it is not there. */
static void read_text(const char *path, char *text, size_t size) {
  size_t used = 0;
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  ssize_t n;

  if (fd != -1) {
    while (used < size - 1 && (n = read(fd, text + used, size - 1 - used)) > 0)
      used += (size_t)n;
    close(fd);
  }
  text[used] = '\0';
}

/* The counters of the file `path`, read into `text`; ends testutil if there are
 * none. */
static struct counters read_counters(const char *path, char *text,
                                     size_t size) {
  read_text(path, text, size);
  if (text[0] == '\0') fail_absent((struct absent){.file = path});
  return (struct counters){path, text};
}

/* What the main thread of process `pid` is in, into `where`: its state, and the
 * syscall and the file of its first argument, a descriptor in the calls a
 * freeze holds. Whether it sleeps uninterruptibly there and that file is on the
 * device `dev`: by device, since dcfs reaches the backing tree through a clone
 * of SOURCE's mount, whose descriptors /proc shows from the clone's root. */
static int held_on(const char *pid, dev_t dev, char *where, size_t size) {
  char path[64];
  char text[4096];
  char state[64] = "gone";
  char file[256] = "";
  char *args;
  const char *line;
  struct stat st;
  long call;
  ssize_t n;

  snprintf(path, sizeof(path), "/proc/%s/status", pid);
  read_text(path, text, sizeof(text));
  line = strstr(text, "State:\t");
  if (line != NULL)
    snprintf(state, sizeof(state), "%.*s", (int)strcspn(line + 7, "\n"),
             line + 7);
  snprintf(path, sizeof(path), "/proc/%s/syscall", pid);
  read_text(path, text, sizeof(text));
  call = strtol(text, &args, 10);
  snprintf(path, sizeof(path), "/proc/%s/fd/%llu", pid,
           strtoull(args, NULL, 16));
  n = readlink(path, file, sizeof(file) - 1);
  file[n > 0 ? n : 0] = '\0';
  snprintf(where, size, "%s in syscall %ld, fd -> %s", state, call, file);
  return state[0] == 'D' && stat(path, &st) == 0 && st.st_dev == dev;
}

/* waitheld: see testutil.c. Three looks 200 ms apart, as a syncfs or an fsync
 * that waits for its I/O sleeps so for a few milliseconds too. What the client
 * has done is asked before each look, so that a look after its end is one at a
 * daemon that has answered it. */
int cmd_waitheld(char *const args[], int count) {
  enum { kLooks = 3, kBetweenMs = 200 };
  char where[512];
  struct pollfd fds[2];
  struct stat dir;
  int gone[2], over = 0, looks = 0, rc = -1;

  if (count != 3 || stat(args[1], &dir) == -1) {
    fprintf(stderr, "testutil waitheld: usage: waitheld DAEMON DIR CLIENT\n");
    return 2;
  }
  for (int k = 0; k < 2; k++)
    fds[k] = (struct pollfd){.fd = watch_pid(args[k == 0 ? 0 : 2], &gone[k]),
                             .events = POLLIN};
  for (int pause = 0; rc == -1; pause = kBetweenMs) {
    if (poll(fds, 2, pause) == -1 && errno != EINTR) {
      print_err(errno);
      rc = 2;
    } else if (gone[0] || (fds[0].revents & POLLIN)) {
      printf("the daemon %s ended, where a freeze was to hold it\n", args[0]);
      rc = 1;
    } else {
      if (gone[1] || (fds[1].revents & POLLIN)) over = 1;
      looks =
          held_on(args[0], dir.st_dev, where, sizeof(where)) ? looks + 1 : 0;
      if (looks == kLooks) {
        printf("%s\n", where);
        rc = 0;
      } else if (looks == 0 && over) {
        printf("the client %s ended and the daemon %s is not held: %s\n",
               args[2], args[0], where);
        rc = 1;
      }
      /* (Else the next poll would not wait.) */
      if (over && fds[1].fd != -1) {
        close(fds[1].fd);
        fds[1].fd = -1;
      }
    }
  }
  for (int k = 0; k < 2; k++)
    if (fds[k].fd != -1) close(fds[k].fd);
  return rc;
}

/* count: prints the value of one counter of the file. */
int cmd_count(char *const args[], int count) {
  static char contents[1 << 20];

  if (count != 2) {
    fprintf(stderr, "testutil count: usage: count FILE KEY\n");
    return 2;
  }
  printf("%lld\n",
         counter_value(read_counters(args[0], contents, sizeof(contents)),
                       args[1]));
  return 0;
}

/* waithandles: waits until every OPEN, CREATE, TMPFILE and OPENDIR the
 * daemon replied since the counters file BEFORE has its RELEASE and RELEASEDIR
 * ended. It counts the replies without an error (ok.*): a failed open is in
 * request.* but has no RELEASE. A key of a predicate may be a sum "A+B".
 * With NODES, lookup_nodes==NODES must hold too: the FORGETs after a
 * drop_caches or an unlink. And work_left==0: what the daemon does after them,
 * a sync point too, has ended. The processes after "--" are waitcount's: the
 * wait ends with a failure if one ends first. BEFORE is /dev/null for "since
 * the daemon started", when each counter was 0. */
int cmd_waithandles(char *const args[], int count) {
  static char before[1 << 20];
  static char work_done[] = "work_left==0";
  static const char started[] =
      "ok.OPEN 0\nok.CREATE 0\nok.TMPFILE 0\nok.OPENDIR 0\n"
      "ended.RELEASE 0\nended.RELEASEDIR 0\n";
  struct counters since = {"/dev/null", started};
  char file_pred[2][128];
  char **wait_args;
  char nodes_pred[64];
  int head = 0, rc;

  while (head < count && strcmp(args[head], "--") != 0) head++;
  if (head != 2 && head != 3) {
    fprintf(stderr,
            "testutil waithandles: usage: waithandles FILE BEFORE [NODES] "
            "[-- PID...]\n");
    return 2;
  }
  wait_args = calloc((size_t)count + 3, sizeof(*wait_args));
  if (wait_args == NULL) return 2;
  if (strcmp(args[1], since.file) != 0)
    since = read_counters(args[1], before, sizeof(before));
  snprintf(file_pred[0], sizeof(file_pred[0]),
           "ended.RELEASE-%lld==ok.OPEN+ok.CREATE+ok.TMPFILE-%lld",
           counter_value(since, "ended.RELEASE"),
           counter_sum(since, "ok.OPEN+ok.CREATE+ok.TMPFILE"));
  snprintf(file_pred[1], sizeof(file_pred[1]),
           "ended.RELEASEDIR-%lld==ok.OPENDIR-%lld",
           counter_value(since, "ended.RELEASEDIR"),
           counter_value(since, "ok.OPENDIR"));
  wait_args[0] = args[0];
  wait_args[1] = file_pred[0];
  wait_args[2] = file_pred[1];
  wait_args[3] = work_done;
  if (head == 3) {
    snprintf(nodes_pred, sizeof(nodes_pred), "lookup_nodes==%s", args[2]);
    wait_args[4] = nodes_pred;
  }
  /* The predicates are head + 2 words with the file; "--" and the pids
   * follow as they came. */
  memcpy(wait_args + head + 2, args + head,
         (size_t)(count - head) * sizeof(*wait_args));
  rc = cmd_waitcount(wait_args, count + 2);
  free(wait_args);
  return rc;
}

/* barrier: waits until the daemon of the dcfs mount DIR has ended every
 * request it was sent before this call, the work after each reply included.
 * The checking daemon is single-threaded and writes its counters after each
 * request in request order, and the kernel never answers a STATFS from a
 * cache: so the barrier reads ended.STATFS, sends a STATFS of DIR, and waits
 * until ended.STATFS is one more and work_left is 0: a sync point goes on
 * between requests. The processes after "--" are waitcount's. */
int cmd_barrier(char *const args[], int count) {
  static char contents[1 << 20];
  static char work_done[] = "work_left==0";
  char pred[64];
  char **wait_args;
  struct statfs fs;
  int rc;

  if (count < 2 || (count > 2 && strcmp(args[2], "--") != 0)) {
    fprintf(stderr, "testutil barrier: usage: barrier FILE DIR [-- PID...]\n");
    return 2;
  }
  snprintf(pred, sizeof(pred), "ended.STATFS>=%lld",
           counter_value(read_counters(args[0], contents, sizeof(contents)),
                         "ended.STATFS") +
               1);
  if (statfs(args[1], &fs) == -1) {
    fprintf(stderr, "testutil barrier: statfs %s: %s\n", args[1],
            strerror(errno));
    return 1;
  }
  wait_args = calloc((size_t)count + 1, sizeof(*wait_args));
  if (wait_args == NULL) return 2;
  wait_args[0] = args[0];
  wait_args[1] = pred;
  wait_args[2] = work_done;
  /* "--" and the pids, as they came. */
  memcpy(wait_args + 3, args + 2, (size_t)(count - 2) * sizeof(*wait_args));
  rc = cmd_waitcount(wait_args, count + 1);
  free(wait_args);
  return rc;
}

/* A line of stderr goes out in one write(2): the console is shared with the
 * daemon, and another process's write must not land between its pieces.
 * stdio builds the line in memory first (open_memstream), so the bytes are
 * the ones the fprintf calls would have written. */
static void say_line(void (*fill)(FILE *, const void *), const void *arg) {
  char *buf = NULL;
  size_t len = 0;
  FILE *line = open_memstream(&buf, &len);

  if (line == NULL) return;
  fill(line, arg);
  fclose(line);
  (void)write(STDERR_FILENO, buf, len);
  free(buf);
}

struct pid_ended {
  const char *pid;
  struct counters now;
  const struct count_pred *preds;
  int first, end;
};

static void fill_pid_ended(FILE *line, const void *arg) {
  const struct pid_ended *p = arg;
  const char *sep = " before ";
  int k;

  fprintf(line, "testutil waitcount: pid %s ended", p->pid);
  for (k = p->first; k < p->end; k++) {
    if (pred_holds(p->now, &p->preds[k])) continue;
    fprintf(line, "%s%s (", sep, p->preds[k].text);
    sep = ", ";
    if (p->now.text[0] == '\0') {
      fprintf(line, "no counters in %s)", p->now.file);
      continue;
    }
    fprintf(line, "now %lld",
            counter_sum(p->now, p->preds[k].left) - p->preds[k].left_base);
    if (p->preds[k].diff)
      fprintf(line, " against %lld",
              counter_sum(p->now, p->preds[k].right) - p->preds[k].right_base);
    fprintf(line, ")");
  }
  fprintf(line, "\n");
}

/* The failure line of a wait that a watched process ended: the pid and each
 * predicate that did not hold, with the value it had. */
static void say_pid_ended(const char *pid, struct counters now,
                          const struct count_pred *preds, int first, int end) {
  struct pid_ended p = {pid, now, preds, first, end};

  say_line(fill_pid_ended, &p);
}

struct waiting {
  const char *file;
  char *const *preds;
  int npreds;
};

static void fill_waiting(FILE *line, const void *arg) {
  const struct waiting *w = arg;
  int k;

  fprintf(line, "testutil waitcount: waiting for %s:", w->file);
  for (k = 0; k < w->npreds; k++) fprintf(line, " %s", w->preds[k]);
  fprintf(line, "\n");
}

/* waitcount FILE PRED... [-- PID...]: the "--" ends the predicates (none has
 * one: each holds ">=" or "==") and starts the processes the count depends
 * on. If one ends while a predicate does not hold, the wait ends with 1. */
int cmd_waitcount(char *const args[], int count) {
  static char contents[1 << 20];
  struct count_pred *preds;
  struct pollfd *fds;
  char *dir_copy;
  int k, ifd, end = 1, npids, ended, status = 0, said = 0;

  while (end < count && strcmp(args[end], "--") != 0) end++;
  npids = end < count ? count - end - 1 : 0;
  if (end < 2) {
    fprintf(stderr,
            "testutil waitcount: usage: waitcount FILE PRED... [-- PID...]\n");
    return 2;
  }
  preds = calloc((size_t)end, sizeof(*preds));
  fds = calloc((size_t)npids + 1, sizeof(*fds));
  if (preds == NULL || fds == NULL) {
    free(preds);
    free(fds);
    return 2;
  }
  for (k = 1; k < end; k++) {
    if (!parse_pred(args[k], &preds[k])) {
      fprintf(stderr, "testutil waitcount: malformed predicate: %s\n", args[k]);
      free(preds);
      free(fds);
      return 2;
    }
  }
  /* fds[1+p] is the pidfd of args[end+1+p], or -1 if it was gone already
   * (watch_pid has no fd for one); a pidfd is readable once it has exited. */
  for (k = 0; k < npids; k++) {
    int gone, pfd = watch_pid(args[end + 1 + k], &gone);

    if (pfd == -1 && !gone) {
      fprintf(stderr, "testutil waitcount: not a pid: %s\n", args[end + 1 + k]);
      free(preds);
      free(fds);
      return 2;
    }
    fds[1 + k] = (struct pollfd){.fd = pfd, .events = POLLIN};
  }
  fds[0] = (struct pollfd){.events = POLLIN};
  dir_copy = strdup(args[0]);
  ifd = inotify_init1(IN_CLOEXEC);
  fds[0].fd = ifd;
  /* The watch is in place before the first read, so a change after this
   * read wakes the read of the events below. */
  if (dir_copy == NULL || ifd == -1 ||
      inotify_add_watch(ifd, dirname(dir_copy),
                        IN_MODIFY | IN_CLOSE_WRITE | IN_CREATE | IN_MOVED_TO) ==
          -1) {
    fprintf(stderr, "testutil waitcount: %s: %s\n", args[0], strerror(errno));
    free(dir_copy);
    free(preds);
    free(fds);
    return 2;
  }
  for (k = 0; k < npids && fds[1 + k].fd != -1; k++) {
  }
  ended = k < npids ? k : -1;
  for (;;) {
    char ev[4096];
    int fd = open(args[0], O_RDONLY | O_CLOEXEC);
    size_t used = 0;
    int holds = 1;

    contents[0] = '\0';
    if (fd != -1) {
      ssize_t n;

      while (used < sizeof(contents) - 1 &&
             (n = read(fd, contents + used, sizeof(contents) - 1 - used)) > 0)
        used += (size_t)n;
      contents[used] = '\0';
      close(fd);
    }
    for (k = 1; k < end && holds; k++)
      holds = pred_holds((struct counters){args[0], contents}, &preds[k]);
    if (holds) break;
    if (ended != -1) {
      say_pid_ended(args[end + 1 + ended], (struct counters){args[0], contents},
                    preds, 1, end);
      status = 1;
      break;
    }
    if (!said) {
      struct waiting w = {args[0], args + 1, end - 1};

      say_line(fill_waiting, &w);
      said = 1;
    }
    for (k = 0; k <= npids; k++) fds[k].revents = 0;
    if (poll(fds, (nfds_t)npids + 1, -1) == -1 && errno != EINTR) {
      print_err(errno);
      status = 2;
      break;
    }
    /* The events of the directory are drained, the file read again above. */
    if ((fds[0].revents & POLLIN) && read(ifd, ev, sizeof(ev)) < 0 &&
        errno != EINTR) {
      print_err(errno);
      status = 2;
      break;
    }
    for (k = 0; k < npids && ended == -1; k++)
      if (fds[1 + k].revents != 0) ended = k;
  }
  close(ifd);
  for (k = 0; k < npids; k++)
    if (fds[1 + k].fd != -1) close(fds[1 + k].fd);
  free(dir_copy);
  free(preds);
  free(fds);
  return status;
}
