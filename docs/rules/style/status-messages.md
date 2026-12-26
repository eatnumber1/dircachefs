---
id: rule-status-messages
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.6
order: 60
layout: block
title: Status message accumulation
index: style
index_order: 380
index_text: A Status is never dropped from a message (russ, 2026-10-17: "*ALWAYS* include the Status"), and messages follow the accumulation rules.
---

The function that creates an error must name the failed operation. When a
function adds context to an error, the function must describe the failed call.
Added context must not repeat an argument of the failed call. An error message
must not end with a punctuation mark. Added context must start in lower case.

<!-- background -->

**Messages (russ's rules for accumulating Status messages).** A status
gathers text as it travels up the call chain, joined as `first; added;
added`, so each function adds only what the reader above it cannot know.

1. **The function that creates the error says what it was operating on,
   not why.** `ErrnoToStatus(errno, "openat(5, <name>)")` or
   `NotFoundErrorBuilder() << "No cached inode " << id`; never `"... while
   reading the directory"`: the callers add that.
2. **A function that passes a status through adds what it asked the
   failed callee to do, not what it is itself doing.** Describe the call
   (`"while opening the backing file"`), not the enclosing function (not
   `"while in Release"`), and not the arguments it passed: the callee
   names them if they matter. Describe an argument the function was given
   only if it did not pass it to the callee that failed and naming it
   makes the message easier to read.
3. **No terminal punctuation**, so that a caller can append.
4. **Capitalise the first error, not added context.** The first word of
   the first error is capitalised (`No cached inode 7`) unless it is an
   identifier: a syscall, function or flag name (`fstat`,
   `SourceIdentity::Parse: no identity`, `--cache_db is a symlink`). Context added
   later starts in lower case (`while opening the backing file`) and does
   not begin with `;` or a space.
5. **Not every function needs to add context**: a bare
   `RETURN_IF_ERROR(Foo())` is right when the callee's message
   already says it. Do not add a line that repeats the callee's.

A syscall failure names the call and the arguments that identify the
object: `openat(%d, <name>)` (`syscalls.cc:39`); a bare name when every
argument is a descriptor (`"fstat"`). A name, symlink target or xattr name
from the backing filesystem goes through `EscapeBytes` (`bedrock/escape.h`)
in every message and log line (`backing.cc:387`; `docs/design.md`, "File
names are bytes"). Paths dcfs builds (`/proc/self/fd/N`) and flag values
are text.

Example, with the helpers of this tree (`Seek` and `ReadContents` are
illustrative):

```
absl::StatusOr<std::string> Open(std::string_view path) {
  return NotFoundErrorBuilder() << "Could not find " << EscapeBytes(path);
}
absl::StatusOr<std::string> ReadAtOffset(const BackingFile &file,
                                         off_t offset) {
  RETURN_IF_ERROR(Seek(file, offset)) << "while seeking the file";
  ASSIGN_OR_RETURN(
      std::string contents, ReadContents(file),
      // `offset` is named because it was not passed to ReadContents
      _ << "while reading the file contents at offset " << offset);
  return contents;
}
```

A failure of `Open` reads `NOT_FOUND: Could not find <path>` plus whatever
its callers added; of `ReadContents`, `<callee's message>; while reading
the file contents at offset 4096`. The text recurses readably without
repeating itself, because each added piece says something new.
