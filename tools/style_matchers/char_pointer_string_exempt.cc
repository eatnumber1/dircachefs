// Known-good input of char_pointer_string.query that is a program: the span of
// the entry point's argv, which SpanOf (bedrock/span_of.h) makes in main, is
// the boundary as main's own parameters are; in no other function.
#include <cstddef>
#include <span>

#include "bedrock/span_of.h"

int main(int argc, char **argv) {
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  return static_cast<int>(args.size());
}
