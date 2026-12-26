---
id: rule-no-echo-docstrings
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.9
order: 40
layout: bullet
title: No echoing docstrings
index: style
index_order: 470
index_with: comments-self-explanatory
---

A docstring must not repeat the name of the function.

<!-- background -->

**Ban redundant method-name-echoing docstrings.** Never write a docstring
whose words simply mirror the function name and arguments. Bad (the real
declarations in dcfs/backing.h, with the echoing comment that would replace
their real ones):
- Bad: `// Syncs the file descriptor.`
  `absl::Status FsyncFd(int fd, bool datasync);`
- Bad: `// Unlinks the name in the parent.`
  `absl::Status UnlinkAt(Context &ctx, const Credentials &caller, InodeId parent, std::string_view name, int flags);`
- Bad: `// Returns the generation.`
  `absl::StatusOr<uint64_t> ReadGeneration(int opath_fd, mode_t mode);`
Only document a method if it has non-obvious lifetime bindings
(`ABSL_ATTRIBUTE_LIFETIME_BOUND`), transfer of ownership, side-effects, or
concurrency preconditions.
