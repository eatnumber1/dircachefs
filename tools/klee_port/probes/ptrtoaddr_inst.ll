; LLVM 22: ptrtoaddr as an instruction. Expected from KLEE 3.3: "illegal instruction".
declare void @klee_report_error(ptr, i32, ptr, ptr)
@msg = private constant [5 x i8] c"here\00"
define i32 @main() {
  %p = alloca i32
  %a = ptrtoaddr ptr %p to i64
  %c = icmp eq i64 %a, 0
  br i1 %c, label %bad, label %ok
bad:
  call void @klee_report_error(ptr @msg, i32 1, ptr @msg, ptr @msg)
  ret i32 1
ok:
  ret i32 0
}
