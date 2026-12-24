// Known-bad input of context_not_first.query: a function that takes a
// dcfs::Context, `const` or not, written through an alias or not, with another
// parameter first.
namespace dcfs {

struct Context {
  int state = 0;
};

using Ctx = Context;

void Mutate(int id, Context &ctx);  // HIT

int Read(int id, const Context &ctx) {  // HIT
  return id + ctx.state;
}

void ReadThrough(int id, const Ctx &ctx);  // HIT

}  // namespace dcfs
