// EXPERIMENT (klee-llvm22): the closed lists of ir_tool's gate. A word of the
// module's text that is on none of them is refused. Each word was read in the
// bitcode of lane 113's harnesses (`ir_tool tokens`) and put in a list by what
// KLEE 3.3 does with it (notes/klee-llvm22-port-2026-12-24.md, section 3).
#ifndef TOOLS_KLEE_PORT_IR_LISTS_H_
#define TOOLS_KLEE_PORT_IR_LISTS_H_

#include <array>
#include <string_view>

namespace ir_lists {

// No meaning for the execution: layout, linkage, types, names of sections,
// the shape of the text.
inline constexpr std::array kSyntax = std::to_array<std::string_view>({
    "address", "address_is_null", "alias", "align", "appending", "argmem",
    "attributes", "c", "comdat", "constant", "datalayout", "declare", "define",
    "distinct", "double", "errnomem", "external", "false", "fastcc", "float",
    "global", "hidden", "iN", "inaccessiblemem", "internal", "label",
    "local_unnamed_addr", "memory", "metadata", "none", "null", "private",
    "provenance", "ptr", "read", "readwrite", "section", "source_filename",
    "splat", "target", "target_mem0", "target_mem1", "tail", "to", "triple",
    "true", "type", "unnamed_addr", "void", "weak", "write", "x", "x86_fp80",
    "zeroinitializer",
});

// Instructions and operations KLEE 3.3 executes, or lowers before it does
// (freeze, the atomics and the switch), and the words that go with them.
inline constexpr std::array kOpcodes = std::to_array<std::string_view>({
    "acq_rel", "acquire", "add", "alloca", "and", "ashr", "atomic",
    "atomicrmw", "bitcast", "br", "byval", "call", "cmpxchg", "eq",
    "extractelement", "extractvalue", "fcmp", "fdiv", "fmul", "fneg", "fptosi",
    "fptoui", "getelementptr", "icmp", "insertelement", "insertvalue",
    "inttoptr", "load", "lshr", "monotonic", "mul", "ne", "oeq", "olt", "or",
    "phi", "ptrtoint", "release", "ret", "sdiv", "select", "seq_cst", "sext",
    "sge", "sgt", "shl", "shufflevector", "sitofp", "sle", "slt", "sret",
    "srem", "store", "sub", "switch", "trunc", "udiv", "uge", "ugt", "uitofp",
    "ule", "ult", "uno", "unreachable", "urem", "volatile", "xchg", "xor",
    "zext",
});

// Poison, undef and freeze: KLEE gives a defined value (a wrapped result, 0
// for undef and poison, the operand for freeze) and does not check that the
// flag held. The gate counts them.
inline constexpr std::array kPoisonWords = std::to_array<std::string_view>({
    "disjoint", "exact", "freeze", "inbounds", "inrange", "nneg", "nsw", "nuw",
    "poison", "samesign", "undef",
});

// Attributes that only say what the compiler may assume. KLEE does not read
// them, so it explores at least what the compiler may assume away.
inline constexpr std::array kAssumptions = std::to_array<std::string_view>({
    "allockind", "allocptr", "allocsize", "builtin", "captures", "dead_on_unwind",
    "dereferenceable", "immarg", "initializes", "inlinehint", "mustprogress",
    "noalias", "nobuiltin", "nocallback", "nocreateundeforpoison",
    "nodeduplicate", "nofree", "noinline", "nonnull", "norecurse", "noreturn",
    "nosync", "noundef", "nounwind", "optsize", "range", "readnone",
    "readonly", "returned", "signext", "speculatable", "ssp", "uwtable",
    "willreturn", "writable", "writeonly", "zeroext",
});

// Intrinsics KLEE 3.3 handles (IntrinsicCleaner.cpp's lists), by name prefix.
inline constexpr std::array kKnownIntrinsics = std::to_array<std::string_view>({
    "llvm.abs.", "llvm.assume", "llvm.bswap.", "llvm.ctlz.", "llvm.ctpop.",
    "llvm.cttz.", "llvm.dbg.", "llvm.expect.", "llvm.fshl.", "llvm.fshr.",
    "llvm.lifetime.end.", "llvm.lifetime.start.", "llvm.memcpy.",
    "llvm.memmove.", "llvm.memset.", "llvm.sadd.with.overflow.",
    "llvm.smax.", "llvm.smin.", "llvm.smul.with.overflow.",
    "llvm.ssub.with.overflow.", "llvm.uadd.with.overflow.", "llvm.umax.",
    "llvm.umin.", "llvm.umul.with.overflow.", "llvm.usub.with.overflow.",
    "llvm.usub.sat.", "llvm.uadd.sat.", "llvm.stackrestore", "llvm.stacksave",
    "llvm.trap", "llvm.va_start", "llvm.va_end", "llvm.va_copy",
});

}  // namespace ir_lists

#endif  // TOOLS_KLEE_PORT_IR_LISTS_H_
