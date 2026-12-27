// Known-good input of raw_fd_access.query: a descriptor passed on as a
// descriptor, asked whether it is valid, and handed over by move, and the
// operator* and Release of other classes.
#include <memory>
#include <utility>

namespace bedrock {

class FdKey {};

class FileDescriptor {
 public:
  int operator*(FdKey) const;
  int Release(FdKey) &&;
  bool valid() const;
};

class Counter {
 public:
  int operator*() const { return count_; }
  int Release() && { return count_; }

 private:
  int count_ = 0;
};

void Use(const FileDescriptor &fd);

bool Borrow(const FileDescriptor &fd) {
  Use(fd);
  return fd.valid();
}

FileDescriptor Hand(FileDescriptor fd) { return fd; }

int Count(const Counter &counter) { return *counter; }

int Take(Counter counter) { return std::move(counter).Release(); }

int Pointer(std::unique_ptr<int> p) {
  int *raw = p.release();
  int value = *raw;
  delete raw;
  return value;
}

}  // namespace bedrock
