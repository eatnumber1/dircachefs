; LLVM 19: llvm.ucmp. KLEE 3.3 has no rule for it. A wrong answer would take
; the bad branch only if ucmp(7, 5) were not 1.
declare i8 @llvm.ucmp.i8.i32(i32, i32)
declare void @klee_report_error(ptr, i32, ptr, ptr)
@msg = private constant [5 x i8] c"here\00"
define i32 @main() {
  %r = call i8 @llvm.ucmp.i8.i32(i32 7, i32 5)
  %c = icmp eq i8 %r, 1
  br i1 %c, label %ok, label %bad
bad:
  call void @klee_report_error(ptr @msg, i32 1, ptr @msg, ptr @msg)
  ret i32 1
ok:
  ret i32 0
}
