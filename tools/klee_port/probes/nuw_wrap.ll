; add nuw that overflows is poison in LangRef; KLEE computes the wrapped value
; and goes on. Reaching "wrapped" is the silent case.
declare void @klee_report_error(ptr, i32, ptr, ptr)
@msg = private constant [5 x i8] c"here\00"
define i32 @main() {
  %r = add nuw i32 4294967295, 2
  %c = icmp eq i32 %r, 1
  br i1 %c, label %wrapped, label %other
wrapped:
  call void @klee_report_error(ptr @msg, i32 1, ptr @msg, ptr @msg)
  ret i32 1
other:
  ret i32 0
}
