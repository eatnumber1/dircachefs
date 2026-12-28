---
id: rule-forged-request-harness
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 130
layout: bullet
title: The forged-request harness
index: tests
index_order: 290
index_with: test-against-minimum-kernel
---

A test of the request layer must use the forged-request harness.

<!-- background -->

**The forged-request harness** (`dir_cache_fs_test.cc`, fusewire's
`fuse_request_channel_test.cc`): a real libfuse session with
`fuse_session_custom_io()` fed hand-built requests through
`fuse_session_process_buf()`: a real `FuseRequest`, no kernel mount. Use
it for request-layer behavior and the interleavings coroutines will
produce.
