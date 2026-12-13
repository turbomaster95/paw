#pragma author Deva Midhun
#pragma description PawV Virtual Machine Bytecode Format
#pragma magic [ 50 41 57 56 ] @ 0x00
#pragma endian little

import std.io;
import std.mem;

enum Opcode : u8 {
    OP_NOP      = 0x00,
    OP_MOV      = 0x01,
    OP_MOVR     = 0x02,
    OP_MOVPC    = 0x03,
    OP_ADD      = 0x04,
    OP_ADDI     = 0x05,
    OP_SUB      = 0x06,
    OP_SUBI     = 0x07,
    OP_MUL      = 0x08,
    OP_MULI     = 0x09,
    OP_DIV      = 0x0A,
    OP_DIVI     = 0x0B,
    OP_MOD      = 0x0C,
    OP_AND      = 0x0D,
    OP_OR       = 0x0E,
    OP_XOR      = 0x0F,
    OP_NOT      = 0x10,
    OP_SHR      = 0x11,
    OP_SHL      = 0x12,
    OP_SHRR     = 0x13,
    OP_SHLR     = 0x14,
    OP_CMP      = 0x15,
    OP_CMPI     = 0x16,
    OP_JMP      = 0x17,
    OP_JMPO     = 0x18,
    OP_JZ       = 0x19,
    OP_JNZ      = 0x1A,
    OP_JLT      = 0x1B,
    OP_JGT      = 0x1C,
    OP_JZO      = 0x1D,
    OP_JNZO     = 0x1E,
    OP_JLTO     = 0x1F,
    OP_JGTO     = 0x20,
    OP_PUSH     = 0x21,
    OP_PUSHI    = 0x22,
    OP_POP      = 0x23,
    OP_CALL     = 0x24,
    OP_CALLR    = 0x25,
    OP_RET      = 0x26,
    OP_LOAD     = 0x27,
    OP_LOAD_PC  = 0x28,
    OP_STORE    = 0x29,
    OP_LOADB    = 0x2A,
    OP_LOADB_PC = 0x2B,
    OP_STOREB   = 0x2C,
    OP_SYS      = 0x2D,
    OP_GETFP    = 0x2E,
    OP_SETFP    = 0x2F,
    OP_LDF      = 0x30,
    OP_STF      = 0x31,
    OP_LDFB     = 0x32,
    OP_STFB     = 0x33,
    OP_CALL_REG = 0x34,
    OP_JMP_REG  = 0x35,
    OP_PUSHM    = 0x36,
    OP_POPM     = 0x37,
    OP_SAR      = 0x38,
    OP_SDIV     = 0x39,
    OP_SMOD     = 0x3A,
    OP_FADD     = 0x3B,
    OP_FSUB     = 0x3C,
    OP_FMUL     = 0x3D,
    OP_FDIV     = 0x3E,
    OP_FCMP     = 0x3F,
    OP_I2F      = 0x40,
    OP_F2I      = 0x41,
    OP_LEA      = 0x42,
    OP_MEMCPY   = 0x43,
    OP_MEMSET   = 0x44,
    OP_THROW    = 0x45,
    OP_HALT     = 0xFF
};

bitfield RegMask {
    R0  : 1;
    R1  : 1;
    R2  : 1;
    R3  : 1;
    R4  : 1;
    R5  : 1;
    R6  : 1;
    R7  : 1;
    R8  : 1;
    R9  : 1;
    R10 : 1;
    R11 : 1;
    R12 : 1;
    R13 : 1;
    R14 : 1;
    R15 : 1;
    padding : 16;
};

fn format_instruction(ref auto inst) {
    if (inst.opcode == Opcode::OP_PUSHM || inst.opcode == Opcode::OP_POPM) {
        return std::format("{} | mask: 0x{:04X}", inst.opcode, u16(inst.imm));
    } else if (inst.opcode == Opcode::OP_CALL || inst.opcode == Opcode::OP_JMP ||
               inst.opcode == Opcode::OP_JZ   || inst.opcode == Opcode::OP_JNZ ||
               inst.opcode == Opcode::OP_JLT  || inst.opcode == Opcode::OP_JGT) {
        return std::format("{} -> inst #{} (0x{:08X})", inst.opcode, inst.imm, u32(inst.imm));
    } else if (inst.opcode == Opcode::OP_HALT || inst.opcode == Opcode::OP_RET || inst.opcode == Opcode::OP_NOP) {
        return std::format("{}", inst.opcode);
    }

    return std::format(
        "{} (R{}, R{}, R{}) | imm: {} (0x{:08X})",
        inst.opcode,
        inst.reg1,
        inst.reg2,
        inst.reg3,
        inst.imm,
        u32(inst.imm)
    );
};

struct PawvHeader {
    char magic[4] [[color("FF5555"), comment("File Magic: PAWV")]];
    u32 instruction_count [[color("50FA7B"), comment("Total 8-byte instructions")]];
    u32 flags_or_entry [[color("8BE9FD"), comment("Header field")]];
} [[static]];

struct PawvInstruction {
    Opcode opcode [[color("BD93F9")]];
    u8 reg1 [[color("FFB86C")]];
    u8 reg2 [[color("FFB86C")]];
    u8 reg3 [[color("FFB86C")]];

    if (opcode == Opcode::OP_PUSHM || opcode == Opcode::OP_POPM) {
        RegMask reg_mask [[color("FF79C6")]];
    } else if (opcode == Opcode::OP_FADD || opcode == Opcode::OP_FSUB ||
               opcode == Opcode::OP_FMUL || opcode == Opcode::OP_FDIV ||
               opcode == Opcode::OP_FCMP || opcode == Opcode::OP_I2F  ||
               opcode == Opcode::OP_F2I) {
        float f_imm [[color("8BE9FD")]];
    } else {
        s32 imm [[color("F1FA8C")]];
    }
} [[format("format_instruction")]];

struct PawvFooter {
    char magic[4] [[color("FF5555"), comment("End of bytecode marker: PCXE")]];
    u8 trailing_metadata[while(!std::mem::eof())] [[color("6272A4")]];
};

struct PawvFile {
    PawvHeader header;

    // Read instructions until we hit the "PCXE" exceptions table (0x45584350 in little-endian) or EOF
    PawvInstruction instructions[while(!std::mem::eof() && std::mem::read_unsigned($, 4) != 0x45584350)];

    if (!std::mem::eof()) {
        PawvFooter footer;
    }
};

PawvFile file @ 0x00;
