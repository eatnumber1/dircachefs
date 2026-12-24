// Known-good input of context_not_first.query: the context first, no
// context at all, and the exception of the protocol-event scopes, which take
// the recorder (a ProtocolEvents or a class derived from it) first.
namespace dcfs {

struct Context {
  int state = 0;
};

struct ProtocolEvents {
  int events = 0;
};

struct Recorder : ProtocolEvents {};

using Ctx = Context;

void Mutate(Context &ctx, int id);
void ReadThrough(const Ctx &ctx, int id);
int NoContext(int id, int other);

void Scope(ProtocolEvents &events, Context &ctx);
void Step(Recorder &recorder, Context &ctx, int id);

}  // namespace dcfs
