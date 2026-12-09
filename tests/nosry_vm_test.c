/* NOSRY integration tests for PAW (VM/codegen layer only).
 *
 * PAW source has no try/catch syntax yet, so these tests drive
 * the NOSRY VM through PAW's EMIT_* wrappers in <vm.h> and through the
 * SEC_EXCEPTIONS file section (VM_export_stream/VM_import_stream), which
 * is the same path pawv uses to load .pawv files.
 *
 * Build & run (from repo root):
 *   cc -std=c11 -Wall -Wextra -Iinclude -Ilib tests/nosry_vm_test.c -o $TMPDIR/nosry_vm_test -lm && $TMPDIR/nosry_vm_test
 */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <vm.h>

static int failures = 0;
static int checks = 0;

#define CHECK(cond, name) do { \
    checks++; \
    if (cond) { printf("PASS: %s\n", name); } \
    else { printf("FAIL: %s (%s:%d)\n", name, __FILE__, __LINE__); failures++; } \
} while (0)

static void test_throw_handled(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    /* 0: MOV R1,42   1: THROW R1   2: HALT(skipped)   3: HALT(catch) */
    Inst prog[] = { EMIT_LOAD(R1, 42), EMIT_THROW(R1), EMIT_HALT(R0), EMIT_HALT(R0) };
    CHECK(VM_add_exception(&vm, 0, 2, 3) == 0, "throw: register handler");
    VM_run(&vm, prog, 4, &mem);
    CHECK(vm.regs[0] == 42, "throw handled: value delivered in R0");
    CHECK(VM_last_fault(&vm) == VM_FAULT_NONE, "throw handled: no fault");
}

static void test_throw_unhandled_outside_range(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    Inst prog[] = { EMIT_LOAD(R1, 7), EMIT_THROW(R1), EMIT_HALT(R0), EMIT_LOAD(R2, 1), EMIT_HALT(R0), EMIT_HALT(R0) };
    /* Handler range [3,4) does not contain the THROW at PC 1. */
    CHECK(VM_add_exception(&vm, 3, 4, 5) == 0, "throw unhandled: register handler");
    VM_run(&vm, prog, 6, &mem);
    CHECK(VM_last_fault(&vm) == VM_FAULT_UNHANDLED_EXCEPTION, "throw outside try range: unhandled-exception fault");
    CHECK(vm.regs[2] == 0, "throw outside try range: catch not entered");
}

static void test_throw_innermost_wins(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    /* Registered first = outer (catch 3), second = inner (catch 5).
       NOSRY searches the table in reverse, so inner must win. */
    Inst prog[] = {
        EMIT_LOAD(R1, 9),      /* 0 */
        EMIT_THROW(R1),        /* 1 */
        EMIT_HALT(R0),         /* 2 */
        EMIT_LOAD(R2, 111),    /* 3 outer catch */
        EMIT_HALT(R0),         /* 4 */
        EMIT_LOAD(R2, 222),    /* 5 inner catch */
        EMIT_HALT(R0),         /* 6 */
    };
    CHECK(VM_add_exception(&vm, 0, 3, 3) == 0, "nested: register outer");
    CHECK(VM_add_exception(&vm, 0, 3, 5) == 0, "nested: register inner");
    VM_run(&vm, prog, 7, &mem);
    CHECK(vm.regs[0] == 9 && vm.regs[2] == 222, "nested throw: innermost (last registered) handler wins");
}

static void test_export_import_roundtrip(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    Inst prog[] = { EMIT_LOAD(R1, 42), EMIT_THROW(R1), EMIT_HALT(R0), EMIT_HALT(R0) };
    VM_add_exception(&vm, 0, 2, 3);
    VM_register_str(&vm, "hi");

    FILE *f = tmpfile();
    CHECK(f != NULL, "roundtrip: tmpfile");
    if (!f) return;
    CHECK(VM_export_stream(&vm, f, prog, 4, NULL, 0) == 0, "roundtrip: export with SEC_EXCEPTIONS");
    rewind(f);

    VM vm2; Memory mem2;
    VM_reset(&vm2, &mem2);
    size_t len = 0;
    CHECK(VM_import_stream(&vm2, f, &mem2, &len, 0) == 0, "roundtrip: import");
    CHECK(len == 4 && vm2.exception_count == 1, "roundtrip: exception count preserved");
    CHECK(vm2.exception_count == 1 && vm2.exceptions[0].try_start_pc == 0 && vm2.exceptions[0].try_end_pc == 2 && vm2.exceptions[0].catch_pc == 3, "roundtrip: exception range preserved");
    fclose(f);

    VM_run(&vm2, mem2.rom, len, &mem2);
    CHECK(vm2.regs[0] == 42, "roundtrip: imported program catches THROW");
    VM_clear_strings(&vm2);
}

static void test_legacy_file_without_section(void) {
    /* Pre-SEC_EXCEPTIONS .pawv layout: header, string table, code, EOF. */
    Inst prog[] = { EMIT_LOAD(R0, 5), EMIT_HALT(R0) };
    FILE *f = tmpfile();
    CHECK(f != NULL, "legacy: tmpfile");
    if (!f) return;
    VMHeader hdr = { .magic = VM_MAGIC, .version = VM_VERSION, .inst_count = 2, .data_size = 0 };
    u32 zero = 0;
    fwrite(&hdr, sizeof(hdr), 1, f);
    fwrite(&zero, sizeof(zero), 1, f);
    fwrite(prog, sizeof(Inst), 2, f);
    rewind(f);

    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    size_t len = 0;
    CHECK(VM_import_stream(&vm, f, &mem, &len, 0) == 0, "legacy file without SEC_EXCEPTIONS imports");
    CHECK(len == 2 && vm.exception_count == 0, "legacy: no exceptions");
    fclose(f);
}

static void test_corrupt_exception_section_rejected(void) {
    Inst prog[] = { EMIT_HALT(R0) };
    FILE *f = tmpfile();
    CHECK(f != NULL, "corrupt: tmpfile");
    if (!f) return;
    VMHeader hdr = { .magic = VM_MAGIC, .version = VM_VERSION, .inst_count = 1, .data_size = 0 };
    u32 zero = 0, magic = SEC_EXCEPTIONS, one = 1;
    VMException bad = { .try_start_pc = 0, .try_end_pc = 1, .catch_pc = 1 }; /* catch_pc >= inst_count */
    fwrite(&hdr, sizeof(hdr), 1, f);
    fwrite(&zero, sizeof(zero), 1, f);
    fwrite(prog, sizeof(Inst), 1, f);
    fwrite(&magic, sizeof(magic), 1, f);
    fwrite(&one, sizeof(one), 1, f);
    fwrite(&bad, sizeof(bad), 1, f);
    rewind(f);

    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    size_t len = 0;
    CHECK(VM_import_stream(&vm, f, &mem, &len, 0) != 0, "corrupt SEC_EXCEPTIONS (catch_pc out of range) rejected");
    fclose(f);
}

static void test_add_exception_validation(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    CHECK(VM_add_exception(&vm, 2, 2, 0) != 0, "add_exception: empty range rejected");
    CHECK(VM_add_exception(&vm, 3, 2, 0) != 0, "add_exception: reversed range rejected");
    CHECK(vm.exception_count == 0, "add_exception: rejected entries not stored");
}

#ifndef NOSRY_NO_FLOAT
static void test_float_ops(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    Inst prog[] = {
        EMIT_LOAD(R1, 3),
        EMIT_LOAD(R2, 4),
        EMIT_I2F(R1, R1),
        EMIT_I2F(R2, R2),
        EMIT_FADD(R2, R1),       /* 7.0 */
        EMIT_F2I(R0, R2),        /* 7 */
        EMIT_LOAD(R3, 7),
        EMIT_I2F(R3, R3),
        EMIT_FCMP(R2, R3),       /* equal -> FLAG_ZERO */
        EMIT_HALT(R0),
    };
    VM_run(&vm, prog, 10, &mem);
    CHECK(vm.regs[0] == 7, "float: I2F/FADD/F2I round-trip");
    CHECK((vm.flags & FLAG_ZERO) != 0, "float: FCMP sets FLAG_ZERO on equality");
    CHECK(VM_last_fault(&vm) == VM_FAULT_NONE, "float: no fault");
}

static void test_fdiv_by_zero_faults(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    Inst prog[] = {
        EMIT_LOAD(R1, 1), EMIT_I2F(R1, R1),
        EMIT_LOAD(R2, 0), EMIT_I2F(R2, R2),
        EMIT_FDIV(R1, R2),
        EMIT_HALT(R0),
    };
    VM_run(&vm, prog, 6, &mem);
    CHECK(VM_last_fault(&vm) == VM_FAULT_DIV_BY_ZERO, "float: FDIV by zero faults (does not produce inf)");
}
#endif

static void test_new_integer_and_memory_ops(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    Inst prog[] = {
        EMIT_LOAD(R1, -7),
        EMIT_LOAD(R2, 2),
        EMIT_MOV(R3, R1),
        EMIT_SDIV(R3, R2),       /* -3 */
        EMIT_MOV(R4, R1),
        EMIT_SMOD(R4, R2),       /* -1 */
        EMIT_LOAD(R5, -16),
        EMIT_SAR(R5, 2),         /* -4 (arithmetic) */
        EMIT_LEA(R6, R2, 40),    /* 42 */
        EMIT_MEMSET(R6, R2, 4),  /* RAM[42..45] = 2 */
        EMIT_LOAD(R7, 100),
        EMIT_MEMCPY(R7, R6, 4),  /* RAM[100..103] = 2s */
        EMIT_LOAD(R8, 77),
        EMIT_PUSHM((vword)((1u << R8))), /* PUSHM R8 (mask is an immediate) */
        EMIT_LOAD(R8, 0),
        EMIT_POPM((vword)((1u << R8))),
        EMIT_HALT(R0),
    };
    VM_run(&vm, prog, 17, &mem);
    CHECK((vsword)vm.regs[3] == -3, "SDIV: -7/2 == -3");
    CHECK((vsword)vm.regs[4] == -1, "SMOD: -7%2 == -1");
    CHECK((vsword)vm.regs[5] == -4, "SAR: -16>>2 == -4");
    CHECK(vm.regs[6] == 42, "LEA: base+offset");
    CHECK(mem.ram[42] == 2 && mem.ram[100] == 2 && mem.ram[103] == 2, "MEMSET/MEMCPY operate on RAM");
    CHECK(vm.regs[8] == 77, "PUSHM/POPM round-trip preserves register");
}

static void test_frame_pointer_ops(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    /* Internal FP = 1000. Word at FP-4, byte at FP+8. GETFP, then
       SETFP to a callee frame at 600 and back via the saved value. */
    Inst prog[] = {
        EMIT_LOAD(R1, 1000),
        EMIT_SETFP(R1),
        EMIT_LOAD(R2, 12345),
        EMIT_STF(R2, -4),
        EMIT_LOAD(R3, 65),
        EMIT_STFB(R3, 8),
        EMIT_LDF(R4, -4),
        EMIT_LDFB(R5, 8),
        EMIT_GETFP(R6),
        EMIT_LOAD(R7, 600),
        EMIT_SETFP(R7),
        EMIT_LOAD(R8, 777),
        EMIT_STF(R8, 4),
        EMIT_GETFP(R9),
        EMIT_SETFP(R6),
        EMIT_LDF(R10, -4),
        EMIT_HALT(R0),
    };
    VM_run(&vm, prog, 17, &mem);
    CHECK(vm.regs[4] == 12345, "fp: STF/LDF word round-trip at negative offset");
    CHECK(vm.regs[5] == 65 && mem.ram[1008] == 65, "fp: STFB/LDFB byte access");
    CHECK(vm.regs[6] == 1000 && vm.regs[9] == 600, "fp: GETFP reads current frame pointer");
    CHECK(mem.ram[604] == (777 & 0xFF), "fp: STF in switched frame writes at new FP");
    CHECK(vm.regs[10] == 12345, "fp: SETFP back restores caller frame accesses");
    CHECK(VM_last_fault(&vm) == VM_FAULT_NONE, "fp: no fault");
}

static void test_call_ret_restores_fp(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    /* Mirrors pawc codegen: CALL pushes caller FP (2000); the callee
       switches FP to its own frame (1000) with SETFP in its prologue;
       RET must restore FP=2000 from NOSRY's fp_stack. */
    Inst prog[] = {
        EMIT_LOAD(R1, 2000),     /* 0 */
        EMIT_SETFP(R1),          /* 1 */
        EMIT_LOAD(R2, 111),      /* 2 */
        EMIT_STF(R2, 40),        /* 3: caller slot at 2040 */
        EMIT_CALL(6),            /* 4: pushes FP=2000 */
        EMIT_HALT(R0),           /* 5 */
        EMIT_LOAD(R1, 1000),     /* 6 callee prologue */
        EMIT_SETFP(R1),          /* 7 */
        EMIT_LOAD(R3, 222),      /* 8 */
        EMIT_STF(R3, 4),         /* 9: callee local at 1004 */
        EMIT_RET(),              /* 10 */
    };
    VM_run(&vm, prog, 11, &mem);
    vword word_at_1004 = 0, word_at_2040 = 0;
    memcpy(&word_at_1004, &mem.ram[1004], sizeof(vword));
    memcpy(&word_at_2040, &mem.ram[2040], sizeof(vword));
    CHECK(word_at_1004 == 222, "fp: callee local stored relative to callee FP");
    CHECK(word_at_2040 == 111, "fp: caller slot untouched by callee frame");
    CHECK(vm.FP == 2000, "fp: RET restored caller FP saved by CALL on fp_stack");
}

static void test_call_reg_indirect(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    /* 0: MOV R2, 5 (address of callee)  1: CALL_REG R2  2: HALT
       3: (unused)  4: (unused)  5: callee: MOV R0, 77; RET */
    Inst prog[] = {
        EMIT_LOAD(R2, 5),
        EMIT_CALL_REG(R2),
        EMIT_HALT(R0),
        EMIT_NOP(),
        EMIT_NOP(),
        EMIT_LOAD(R0, 77),
        EMIT_RET(),
    };
    VM_run(&vm, prog, 7, &mem);
    CHECK(vm.regs[0] == 77, "call_reg: indirect call reaches callee and returns");
    CHECK(VM_last_fault(&vm) == VM_FAULT_NONE, "call_reg: no fault");
}

static void test_call_reg_bad_register(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    Inst prog[] = { EMIT_CALL_REG(200), EMIT_HALT(R0) };
    VM_run(&vm, prog, 2, &mem);
    CHECK(VM_last_fault(&vm) == VM_FAULT_BAD_REGISTER, "call_reg: invalid register faults");
}

static void test_jmp_reg_jump_table(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    /* Build a 2-entry jump table in RAM at 500 (as pawc's switch lowering
       does), dispatch on index 1 with JMP_REG.
       0: MOV R14,500  1: MOV R1, <case0>  2: STORE [R14+0],R1
       3: MOV R1, <case1>  4: STORE [R14+4],R1  5: MOV R2,1 (index)
       6: SHL R2,2  7: ADD R14,R2  8: LOAD R3,[R14+0]  9: JMP_REG R3
       case0 (10): MOV R0,10; HALT   case1 (12): MOV R0,20; HALT */
    Inst prog[] = {
        EMIT_LOAD(R14, 500),              /* 0 */
        EMIT_LOAD(R1, 10),                /* 1 */
        EMIT_STORE_MEM(R1, R14, 0),       /* 2 */
        EMIT_LOAD(R1, 12),                /* 3 */
        EMIT_STORE_MEM(R1, R14, 4),       /* 4 */
        EMIT_LOAD(R2, 1),                 /* 5 */
        EMIT_SHL(R2, R2, 2),              /* 6 */
        EMIT_ADD(R14, R14, R2),           /* 7 */
        EMIT_LOAD_MEM(R3, R14, 0),        /* 8 */
        EMIT_JMP_REG(R3),                 /* 9 */
        EMIT_LOAD(R0, 10),                /* 10 case0 */
        EMIT_HALT(R0),                    /* 11 */
        EMIT_LOAD(R0, 20),                /* 12 case1 */
        EMIT_HALT(R0),                    /* 13 */
    };
    VM_run(&vm, prog, 14, &mem);
    CHECK(vm.regs[0] == 20, "jmp_reg: jump-table dispatch reaches selected case");
    CHECK(VM_last_fault(&vm) == VM_FAULT_NONE, "jmp_reg: no fault");
}

static void test_jmp_reg_bad_register(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    Inst prog[] = { EMIT_JMP_REG(200), EMIT_HALT(R0) };
    VM_run(&vm, prog, 2, &mem);
    CHECK(VM_last_fault(&vm) == VM_FAULT_BAD_REGISTER, "jmp_reg: invalid register faults");
}

static void test_pushm_popm_multiple(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    /* Save R1,R2,R13,R14 (mask bits 1,2,13,14 as pawc's prologue does),
       clobber them, restore, and verify the round-trip. */
    unsigned mask = (1u << R1) | (1u << R2) | (1u << R13) | (1u << R14);
    Inst prog[] = {
        EMIT_LOAD(R1, 11),
        EMIT_LOAD(R2, 22),
        EMIT_LOAD(R13, 33),
        EMIT_LOAD(R14, 44),
        EMIT_PUSHM(mask),
        EMIT_LOAD(R1, 0),
        EMIT_LOAD(R2, 0),
        EMIT_LOAD(R13, 0),
        EMIT_LOAD(R14, 0),
        EMIT_POPM(mask),
        EMIT_HALT(R0),
    };
    VM_run(&vm, prog, 11, &mem);
    CHECK(vm.regs[R1] == 11 && vm.regs[R2] == 22 && vm.regs[R13] == 33 && vm.regs[R14] == 44,
          "pushm/popm: all saved registers restored after clobber");
    CHECK(VM_last_fault(&vm) == VM_FAULT_NONE, "pushm/popm: no fault");
}

static void test_sdiv_overflow_faults(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    Inst prog[] = {
        EMIT_LOAD(R1, INT32_MIN),
        EMIT_LOAD(R2, -1),
        EMIT_SDIV(R1, R2),
        EMIT_HALT(R0),
    };
    VM_run(&vm, prog, 4, &mem);
    /* NOSRY wraps the overflowing case instead of faulting. */
    CHECK(vm.regs[1] == (vword)(int32_t)INT32_MIN && VM_last_fault(&vm) == VM_FAULT_NONE,
          "sdiv: INT32_MIN / -1 wraps to INT32_MIN, no fault");
}

static void test_pawc_prologue_preserves_regs(void) {
    VM vm; Memory mem;
    VM_reset(&vm, &mem);
    /* Mirror pawc's frame-switching prologue/epilogue: caller values held
       in R1/R14 across a CALL survive because the callee PUSHM-saves and
       POPM-restores them. NOSRY ADD is two-operand (dest += src).
       0: MOV R1,42  1: MOV R14,7  2: CALL 8
       3: ADD R0,R1  4: ADD R0,R14  5: HALT  6-7: pad
       8: callee: PUSHM(R1,R14) 9-10: clobber 11: MOV R0,0
       12: POPM 13: RET */
    unsigned mask = (1u << R1) | (1u << R14);
    Inst prog[] = {
        EMIT_LOAD(R1, 42),          /* 0 */
        EMIT_LOAD(R14, 7),          /* 1 */
        EMIT_CALL(8),               /* 2 */
        EMIT_ADD(R0, R0, R1),       /* 3 */
        EMIT_ADD(R0, R0, R14),      /* 4 */
        EMIT_HALT(R0),              /* 5 */
        EMIT_NOP(),                 /* 6 */
        EMIT_NOP(),                 /* 7 */
        EMIT_PUSHM(mask),           /* 8 */
        EMIT_LOAD(R1, 0),           /* 9 */
        EMIT_LOAD(R14, 0),          /* 10 */
        EMIT_LOAD(R0, 0),           /* 11 */
        EMIT_POPM(mask),            /* 12 */
        EMIT_RET(),                 /* 13 */
    };
    VM_run(&vm, prog, 14, &mem);
    CHECK(vm.regs[0] == 49, "prologue: caller R1/R14 preserved across call (42+7)");
    CHECK(VM_last_fault(&vm) == VM_FAULT_NONE, "prologue: no fault");
}

int main(void) {
    test_throw_handled();
    test_throw_unhandled_outside_range();
    test_throw_innermost_wins();
    test_export_import_roundtrip();
    test_legacy_file_without_section();
    test_corrupt_exception_section_rejected();
    test_add_exception_validation();
#ifndef NOSRY_NO_FLOAT
    test_float_ops();
    test_fdiv_by_zero_faults();
#endif
    test_new_integer_and_memory_ops();
    test_frame_pointer_ops();
    test_call_ret_restores_fp();
    test_call_reg_indirect();
    test_call_reg_bad_register();
    test_jmp_reg_jump_table();
    test_jmp_reg_bad_register();
    test_pushm_popm_multiple();
    test_sdiv_overflow_faults();
    test_pawc_prologue_preserves_regs();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
