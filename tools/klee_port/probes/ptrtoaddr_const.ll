; LLVM 22: ptrtoaddr as a constant expression in an initializer and an operand.
declare void @klee_report_error(ptr, i32, ptr, ptr)
@msg = private constant [5 x i8] c"here\00"
@x = global i32 7
@addr = global i64 ptrtoaddr (ptr @x to i64)
define i32 @main() {
  %a = load i64, ptr @addr
  %c = icmp eq i64 %a, 0
  br i1 %c, label %bad, label %ok
bad:
  call void @klee_report_error(ptr @msg, i32 1, ptr @msg, ptr @msg)
  ret i32 1
ok:
  ret i32 0
}
