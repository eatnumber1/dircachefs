// Known-good input of adl_hook_not_hidden.query: the hooks are hidden
// friends, and a member `swap` is not an ADL hook.
#include <ostream>
#include <utility>

namespace dcfs {

class Gadget {
 public:
  template <typename Sink>
  friend void AbslStringify(Sink &sink, const Gadget &gadget) {
    sink.Append("gadget");
  }
  template <typename H>
  friend H AbslHashValue(H hash, const Gadget &gadget) {
    return hash;
  }
  friend void swap(Gadget &left, Gadget &right) {
    std::swap(left.value, right.value);
  }
  friend std::ostream &operator<<(std::ostream &out, const Gadget &gadget) {
    return out << gadget.value;
  }
  void swap(Gadget &other) { std::swap(value, other.value); }

 private:
  int value = 0;
};

using GadgetAlias = Gadget;

// An enum has no class to hold its hook: it stands at namespace scope.
enum class Mode { kOne, kTwo };
using ModeAlias = Mode;

template <typename Sink>
void AbslStringify(Sink &sink, Mode mode) {
  sink.Append(mode == Mode::kOne ? "one" : "two");
}

template <typename Sink>
void AbslStringify(Sink &sink, ModeAlias mode, int);

}  // namespace dcfs
