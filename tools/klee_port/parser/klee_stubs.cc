// EXPERIMENT (klee-llvm22): symbols KLEE needs to find a definition of when it
// initialises the module's globals; libc++abi and libc are not in the bitcode.
// Never read on the decoder's paths (the run says so if they were: reading a
// zero where a table should be ends in an error or a wrong value, which is
// the reason to list them here and not hide them).
extern "C" {
void *stdin = nullptr;
void *stdout = nullptr;
void *stderr = nullptr;
// The guard of a function-local static (libc++abi): one thread, so the first
// caller initialises and the guard's first byte says it was done.
int __cxa_guard_acquire(long long *guard) {
  return *reinterpret_cast<char *>(guard) == 0;
}
void __cxa_guard_release(long long *guard) {
  *reinterpret_cast<char *>(guard) = 1;
}
// One thread: a lock is always free and taken by the caller. This is a model of
// the harness's execution, not of pthreads.
int pthread_mutex_lock(void *) { return 0; }
int pthread_mutex_unlock(void *) { return 0; }
int pthread_cond_broadcast(void *) { return 0; }
unsigned long pthread_self() { return 1; }
void *_ZTVN10__cxxabiv117__class_type_infoE[16];
void *_ZTVN10__cxxabiv120__si_class_type_infoE[16];
void *_ZTVN10__cxxabiv121__vmi_class_type_infoE[16];
}
