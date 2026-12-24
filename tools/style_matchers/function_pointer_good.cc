// Known-good input of function_pointer.query: callables as absl::FunctionRef
// and absl::AnyInvocable, a reference to a function, and a pointer to a data
// member.
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"

namespace dcfs {

class Widget {
 public:
  int value = 0;
};

void Called(absl::FunctionRef<void(int)> callback);
void Stored(absl::AnyInvocable<void(int)> callback);
void Reference(void (&function)(int));

struct Holder {
  absl::AnyInvocable<void()> stored;
  int Widget::*data = &Widget::value;
};

using Callable = absl::AnyInvocable<int(const char *)>;

}  // namespace dcfs
