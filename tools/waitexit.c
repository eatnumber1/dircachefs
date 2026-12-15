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
#include <unistd.h>

#include "tools/testutil.h"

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
 * each less its own starting value. A key missing from the file is 0. */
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

static long long counter_value(const char *text, const char *key);

/* The sum of the counters of "A+B+..." (a key that has no '+' is one). */
static long long counter_sum(const char *text, const char *keys) {
  char part[256];
  const char *plus;
  long long total = 0;

  while ((plus = strchr(keys, '+')) != NULL) {
    size_t len = (size_t)(plus - keys);

    if (len >= sizeof(part)) len = sizeof(part) - 1;
    memcpy(part, keys, len);
    part[len] = '\0';
    total += counter_value(text, part);
    keys = plus + 1;
  }
  return total + counter_value(text, keys);
}

static long long counter_value(const char *text, const char *key) {
  size_t klen = strlen(key);
  const char *line = text;

  while (*line != '\0') {
    if (strncmp(line, key, klen) == 0 && line[klen] == ' ')
      return strtoll(line + klen + 1, NULL, 10);
    line = strchr(line, '\n');
    if (line == NULL) break;
    line++;
  }
  return 0;
}

static int pred_holds(const char *text, const struct count_pred *p) {
  long long v = counter_sum(text, p->left) - p->left_base;

  if (p->diff) return v == counter_sum(text, p->right) - p->right_base;
  return p->at_least ? v >= p->n : v == p->n;
}

/* The text of the counters file `path` into `text` (empty if it is not
 * there: every key is then 0). */
static void read_counters(const char *path, char *text, size_t size) {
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

/* count: prints the value of one counter of the file (0 if missing). */
int cmd_count(char *const args[], int count) {
  static char contents[1 << 20];

  if (count != 2) {
    fprintf(stderr, "testutil count: usage: count FILE KEY\n");
    return 2;
  }
  read_counters(args[0], contents, sizeof(contents));
  printf("%lld\n", counter_value(contents, args[1]));
  return 0;
}

/* waithandles: waits until every OPEN, CREATE and OPENDIR the daemon
 * replied since the counters file BEFORE has its RELEASE and RELEASEDIR
 * ended. A failed OPEN or CREATE is counted in request.* and has no RELEASE:
 * the wait is exact only where every one of them succeeded. A key of a
 * predicate may be a sum "A+B". With NODES, lookup_nodes==NODES must hold too:
 * the FORGETs after a drop_caches or an unlink. */
int cmd_waithandles(char *const args[], int count) {
  static char before[1 << 20];
  char file_pred[2][128];
  char *wait_args[4];
  char nodes_pred[64];

  if (count != 2 && count != 3) {
    fprintf(stderr,
            "testutil waithandles: usage: waithandles FILE BEFORE [NODES]\n");
    return 2;
  }
  read_counters(args[1], before, sizeof(before));
  snprintf(file_pred[0], sizeof(file_pred[0]),
           "ended.RELEASE-%lld==request.OPEN+request.CREATE-%lld",
           counter_value(before, "ended.RELEASE"),
           counter_sum(before, "request.OPEN+request.CREATE"));
  snprintf(file_pred[1], sizeof(file_pred[1]),
           "ended.RELEASEDIR-%lld==request.OPENDIR-%lld",
           counter_value(before, "ended.RELEASEDIR"),
           counter_value(before, "request.OPENDIR"));
  wait_args[0] = args[0];
  wait_args[1] = file_pred[0];
  wait_args[2] = file_pred[1];
  if (count == 3) {
    snprintf(nodes_pred, sizeof(nodes_pred), "lookup_nodes==%s", args[2]);
    wait_args[3] = nodes_pred;
  }
  return cmd_waitcount(wait_args, count + 1);
}

int cmd_waitcount(char *const args[], int count) {
  static char contents[1 << 20];
  struct count_pred *preds;
  char *dir_copy;
  int k, ifd, said = 0;

  if (count < 2) {
    fprintf(stderr, "testutil waitcount: usage: waitcount FILE PRED...\n");
    return 2;
  }
  preds = calloc((size_t)count, sizeof(*preds));
  if (preds == NULL) return 2;
  for (k = 1; k < count; k++) {
    if (!parse_pred(args[k], &preds[k])) {
      fprintf(stderr, "testutil waitcount: malformed predicate: %s\n", args[k]);
      free(preds);
      return 2;
    }
  }
  dir_copy = strdup(args[0]);
  ifd = inotify_init1(IN_CLOEXEC);
  /* The watch is in place before the first read, so a change after this
   * read wakes the read of the events below. */
  if (dir_copy == NULL || ifd == -1 ||
      inotify_add_watch(ifd, dirname(dir_copy),
                        IN_MODIFY | IN_CLOSE_WRITE | IN_CREATE | IN_MOVED_TO) ==
          -1) {
    fprintf(stderr, "testutil waitcount: %s: %s\n", args[0], strerror(errno));
    free(dir_copy);
    free(preds);
    return 2;
  }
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
    for (k = 1; k < count && holds; k++)
      holds = pred_holds(contents, &preds[k]);
    if (holds) break;
    if (!said) {
      fprintf(stderr, "testutil waitcount: waiting for %s:", args[0]);
      for (k = 1; k < count; k++) fprintf(stderr, " %s", args[k]);
      fprintf(stderr, "\n");
      said = 1;
    }
    if (read(ifd, ev, sizeof(ev)) < 0 && errno != EINTR) {
      print_err(errno);
      close(ifd);
      free(dir_copy);
      free(preds);
      return 2;
    }
  }
  close(ifd);
  free(dir_copy);
  free(preds);
  return 0;
}
