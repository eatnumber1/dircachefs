; LLVM 22: llvm.masked.load without the alignment operand.
declare <2 x i32> @llvm.masked.load.v2i32.p0(ptr align 4, <2 x i1>, <2 x i32>)
declare void @klee_report_error(ptr, i32, ptr, ptr)
@msg = private constant [5 x i8] c"here\00"
@v = global [2 x i32] [i32 3, i32 4]
define i32 @main() {
  %r = call <2 x i32> @llvm.masked.load.v2i32.p0(ptr align 4 @v, <2 x i1> <i1 1, i1 0>, <2 x i32> <i32 9, i32 9>)
  %e = extractelement <2 x i32> %r, i32 1
  %c = icmp eq i32 %e, 9
  br i1 %c, label %ok, label %bad
bad:
  call void @klee_report_error(ptr @msg, i32 1, ptr @msg, ptr @msg)
  ret i32 1
ok:
  ret i32 0
}
