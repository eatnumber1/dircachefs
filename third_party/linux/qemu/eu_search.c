// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Two functions that Debian's static libelf.a calls and does not contain: its
// own library's internal libeu.a is not installed (elfutils 0.192, libelf-dev
// 0.192-4). Written here to the interface they have in libelf's objects, a
// search tree that starts as one pointer, so that the kernel's objtool links
// statically against libelf (third_party/linux/qemu_kernel.bzl). objtool has
// one thread, so the tree has no lock.
#define _GNU_SOURCE
#include <search.h>
#include <stddef.h>

typedef struct {
  void *root;
} search_tree;

void eu_search_tree_init(search_tree *tree) { tree->root = NULL; }

void eu_search_tree_fini(search_tree *tree, void (*free_node)(void *)) {
  tdestroy(tree->root, free_node);
  tree->root = NULL;
}
