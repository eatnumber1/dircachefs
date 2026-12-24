// Known-bad input of function_pointer.query: a function pointer or a pointer
// to a member function in a parameter, a field, a variable and an alias, and
// where a type made by the alias is used.
namespace dcfs {

class Widget {
 public:
  void Poke() {}
};

using Callback = int (*)(const char *);  // HIT

void Take(void (*callback)(int));  // HIT

void TakeMember(void (Widget::*method)());  // HIT

void TakeAlias(Callback callback);  // HIT

struct Holder {
  void (*stored)(int);  // HIT
  int (Widget::*member)() const;  // HIT
};

void Local() {
  void (*local)() = nullptr;  // HIT
  (void)local;
}

}  // namespace dcfs
