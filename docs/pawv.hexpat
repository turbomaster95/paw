#pragma author Deva Midhun
#pragma description Pattern for PawV / Nosry VM bytecode binaries and structures
#pragma endian little

// Uncomment the next line if compiled with NOSRY_64BIT (64-bit vword/vsword)
#define NOSRY_64BIT

#ifdef NOSRY_64BIT
    using vword = u64;
    using vsword = s64;
#endif

#ifndef NOSRY_64BIT
    using vword = u32;
    using vsword = s32;
#endif

#define SEC_EXCEPTIONS 0x45584350

enum VMOpcodes : u8 {
    OP_NOP        = 0x00,
    OP_MOV        = 0x01,
    OP_MOVR       = 0x02,
    OP_MOVPC      = 0x03,
    OP_ADD        = 0x04,
    OP_ADDI       = 0x05,
    OP_SUB        = 0x06,
    OP_SUBI       = 0x07,
    OP_MUL        = 0x08,
    OP_MULI       = 0x09,
    OP_DIV        = 0x0A,
    OP_DIVI       = 0x0B,
    OP_MOD        = 0x0C,
    OP_AND        = 0x0D,
    OP_OR         = 0x0E,
    OP_XOR        = 0x0F,
    OP_NOT        = 0x10,
    OP_SHR        = 0x11,
    OP_SHL        = 0x12,
    OP_SHRR       = 0x13,
    OP_SHLR       = 0x14,
    OP_CMP        = 0x15,
    OP_CMPI       = 0x16,
    OP_JMP        = 0x17,
    OP_JMPO       = 0x18,
    OP_JZ         = 0x19,
    OP_JNZ        = 0x1A,
    OP_JLT        = 0x1B,
    OP_JGT        = 0x1C,
    OP_JZO        = 0x1D,
    OP_JNZO       = 0x1E,
    OP_JLTO       = 0x1F,
    OP_JGTO       = 0x20,
    OP_PUSH       = 0x21,
    OP_PUSHI      = 0x22,
    OP_POP        = 0x23,
    OP_CALL       = 0x24,
    OP_CALLR      = 0x25,
    OP_RET        = 0x26,
    OP_LOAD       = 0x27,
    OP_LOAD_PC    = 0x28,
    OP_STORE      = 0x29,
    OP_LOADB      = 0x2A,
    OP_LOADB_PC   = 0x2B,
    OP_STOREB     = 0x2C,
    OP_SYS        = 0x2D,
    OP_GETFP      = 0x2E,
    OP_SETFP      = 0x2F,
    OP_LDF        = 0x30,
    OP_STF        = 0x31,
    OP_LDFB       = 0x32,
    OP_STFB       = 0x33,
    OP_CALL_REG   = 0x34,
    OP_JMP_REG    = 0x35,
    OP_PUSHM      = 0x36,
    OP_POPM       = 0x37,
    OP_SAR        = 0x38,
    OP_SDIV       = 0x39,
    OP_SMOD       = 0x3A,
    OP_FADD       = 0x3B,
    OP_FSUB       = 0x3C,
    OP_FMUL       = 0x3D,
    OP_FDIV       = 0x3E,
    OP_FCMP       = 0x3F,
    OP_I2F        = 0x40,
    OP_F2I        = 0x41,
    OP_LEA        = 0x42,
    OP_MEMCPY     = 0x43,
    OP_MEMSET     = 0x44,
    OP_THROW      = 0x45,
    OP_HALT       = 0xFF
};

enum VMFaultCode : u32 {
    VM_FAULT_NONE                  = 0,
    VM_FAULT_DIV_BY_ZERO           = 1,
    VM_FAULT_MOD_BY_ZERO           = 2,
    VM_FAULT_CALL_STACK_OVERFLOW   = 3,
    VM_FAULT_CALL_STACK_UNDERFLOW  = 4,
    VM_FAULT_INVALID_OPCODE        = 5,
    VM_FAULT_UNHANDLED_SYSCALL     = 6,
    VM_FAULT_OUT_OF_BOUNDS         = 7,
    VM_FAULT_BAD_REGISTER          = 8,
    VM_FAULT_STACK_OVERFLOW        = 9,
    VM_FAULT_STACK_UNDERFLOW       = 10,
    VM_FAULT_INVALID_SHIFT         = 11,
    VM_FAULT_FLOAT_CONVERSION      = 12,
    VM_FAULT_UNHANDLED_EXCEPTION   = 13
};

struct Inst {
    VMOpcodes opcode;
    u8        dest;
    u8        src;
    u8        reserved;
    vsword    imm;
} [[format("format_inst")]];

fn format_inst(ref Inst inst) {
    return std::format("{} dest=r{} src=r{} imm={}", inst.opcode, inst.dest, inst.src, inst.imm);
};

struct VMHeader {
    u32    magic;
    u32    version;
    vword  inst_count;
    vword  data_size;
};

struct VMException {
    vword try_start_pc;
    vword try_end_pc;
    vword catch_pc;
} [[format("format_exception")]];

fn format_exception(ref VMException ex) {
    return std::format("try [{:#x}..{:#x}) -> catch {:#x}", ex.try_start_pc, ex.try_end_pc, ex.catch_pc);
};

// Typical standalone bytecode file layout:
// [VMHeader] [Inst * inst_count] [u8 * data_size] [optional trailing data]
VMHeader header @ 0x00;

u64 code_offset = sizeof(VMHeader);
Inst code[header.inst_count] @ code_offset;

u64 data_offset = code_offset + sizeof(code);
u8 data[header.data_size] @ data_offset;
