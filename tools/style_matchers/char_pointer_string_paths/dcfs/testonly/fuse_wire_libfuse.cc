// Fixture of char_pointer_string.query for a path it exempts in part: a file
// named dcfs/testonly/fuse_wire_libfuse.cc, where only the parameters of a
// libfuse callback (a function whose first parameter is a fuse_req_t) are
// exempt. The HIT marks are the whole report (style_checks.fixture_problems).
#include <vector>

struct fuse_req;
using fuse_req_t = fuse_req *;

void Callback(fuse_req_t req, const char *name, char **names);
void CallbackTemplate(fuse_req_t req, const std::vector<char *> &args);

void Lookup(fuse_req_t req, unsigned long parent, const char *name) {
  const char *copy = name;  // HIT
  (void)req;
  (void)parent;
  (void)copy;
}

const char *CallbackReturn(fuse_req_t req, const char *name);  // HIT
void NotACallback(const char *name);                           // HIT
void NotACallbackTemplate(const std::vector<char *> &args);    // HIT
