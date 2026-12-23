// Known-bad input of char_pointer_string.query. This file is neither an exit
// file nor dcfs/fuse_ops.cc, so even a libfuse callback is checked.
#include <array>
#include <cstddef>
#include <vector>

#include "absl/container/fixed_array.h"

struct fuse_req;
using fuse_req_t = fuse_req *;

struct Holder {
  char *name;  // HIT
  const char *label;  // HIT
  char *const fixed;  // HIT
  const char *const kLabel;  // HIT
  const volatile char *flag;  // HIT
  char **names;  // HIT
};

const char *Returned();  // HIT
char *ReturnedMutable();  // HIT
const char *const *ReturnedNames();  // HIT
void Parameter(const char *name);  // HIT
void ParameterBuffer(char *buffer, std::size_t size);  // HIT
void ParameterNames(const char *const *names);  // HIT
void ParameterArray(const char *names[]);  // HIT
int NotTheEntryPoint(int argc, char **argv);  // HIT

const char *global = "global";  // HIT

void BadLocals() {
  const char *local = "local";  // HIT
  char *mutable_local = nullptr;  // HIT
  const char *table[] = {"a", "b"};  // HIT
  auto lambda = [](const char *name) { return name == nullptr; };  // HIT
  (void)local;
  (void)mutable_local;
  (void)table;
  (void)lambda;
}

// Only dcfs/fuse_ops.cc exempts a callback's parameters.
const char *CallbackReturn(fuse_req_t req, const char *name);  // HIT

void BadLookup(fuse_req_t req, unsigned long parent, const char *name) {  // HIT
  const char *copy = name;  // HIT
  (void)req;
  (void)parent;
  (void)copy;
}

// A char * as a template argument is a char * held in the container. The
// alias is not reported, the declarations that use it are.
using Argv = std::vector<char *>;

std::vector<char *> global_vector;  // HIT
Argv aliased;  // HIT

struct TemplateHolder {
  std::array<const char *, 2> names;  // HIT
  absl::FixedArray<char *> args;  // HIT
};

std::vector<char *> TemplateReturn();  // HIT
void TemplateParameter(const absl::FixedArray<char *> &args);  // HIT

void TemplateLocals() {
  std::vector<char *> local;  // HIT
  auto deduced = TemplateReturn();  // HIT
  (void)local;
  (void)deduced;
}

template <typename T>
struct Box {
  T value;
};

void InstantiatedWithCharPointer() {
  Box<const char *> box{"box"};  // HIT
  (void)box;
}

// The span of argv is the boundary in main only.
void ArgvSpanOutsideMain(char **argv) {  // HIT
  std::span<char *> args(argv, 1);  // HIT
  (void)args;
}
