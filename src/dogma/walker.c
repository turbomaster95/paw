#include <nus.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <nu.h>
#include <comp.h>
#include <lang.h>
#include <vm.h>
#include <pawffi.h>

#define NEED_FORMAT
#include <common.h>

#define WORD_SIZE ((int)sizeof(vword))
#define GLOBAL_DATA_BASE ((size_t)sizeof(vword))

#define MAX_LOOP_DEPTH 64

typedef struct {
    size_t start_pc; // trg for continue
    size_t break_jumps[128];
    size_t break_count;
    int is_switch;
} loop_context_t;

static loop_context_t g_loop_stack[MAX_LOOP_DEPTH];
static int g_loop_depth = 0;

extern nu_ast_node_t *g_root_node;
extern nu_mm_t *g_mm;

static BytecodeBuffer *code_buf = NULL;
static bool in_function = false;
static int current_frame_bytes = 0;
static size_t global_data_offset = GLOBAL_DATA_BASE;

#define MAX_FUNCTIONS 256
#define MAX_CALL_PATCHES 4096

typedef struct {
	const char *name;
	nu_ast_node_t *node;
	size_t pc;
	int param_count;
	int frame_bytes;
	size_t frame_adjust_pc;
} function_entry_t;

typedef struct {
	const char *name;
	size_t call_pc;
	size_t frame_adjust_pc;
	int caller_index;
} call_patch_t;

static function_entry_t g_functions[MAX_FUNCTIONS];
static size_t g_function_count = 0;
static call_patch_t g_call_patches[MAX_CALL_PATCHES];
static size_t g_call_patch_count = 0;
static int g_current_function = -1;

static void emit(Instruction inst);
static bool bytecode_add_exception(BytecodeBuffer *buf, vword try_start_pc, vword try_end_pc, vword catch_pc);

static int function_param_count(nu_ast_node_t *fn) {
    for (nu_ast_node_t *c = fn ? fn->first_child : NULL; c; c = c->next_sibling) if (c->type == AST_PARAM_LIST) { int n = 0; for (nu_ast_node_t *p = c->first_child; p; p = p->next_sibling) if (p->type == AST_PARAM) n++; return n; }
    return 0;
}

static void add_function_entry(nu_ast_node_t *fn) {
    if (!fn || !fn->val.str || g_function_count >= MAX_FUNCTIONS) return;
    for (size_t i = 0; i < g_function_count; i++) if (strcmp(g_functions[i].name, fn->val.str) == 0) { g_functions[i].node = fn; return; }
    g_functions[g_function_count++] = (function_entry_t){fn->val.str, fn, 0, function_param_count(fn), 0, (size_t)-1};
}

static void add_call_patch(const char *name, size_t call_pc, size_t adjust_pc, int caller_index) {
    if (g_call_patch_count >= MAX_CALL_PATCHES) { fprintf(stderr, _("Error: too many function calls in bytecode\n")); return; }
    g_call_patches[g_call_patch_count++] = (call_patch_t){name, call_pc, adjust_pc, caller_index};
}


typedef struct {
    const char *name;
    size_t inst_pc;
    int reg;
} func_ref_patch_t;

static func_ref_patch_t g_func_ref_patches[MAX_CALL_PATCHES];
static size_t g_func_ref_patch_count = 0;

static void add_func_ref_patch(const char *name, size_t inst_pc, int reg) {
    if (g_func_ref_patch_count >= MAX_CALL_PATCHES) { fprintf(stderr, _("Error: too many function references in bytecode\n")); return; }
    g_func_ref_patches[g_func_ref_patch_count++] = (func_ref_patch_t){name, inst_pc, reg};
}

static int find_function_entry(const char *name) {
    if (!name) return -1;
    for (size_t i = 0; i < g_function_count; i++) if (g_functions[i].name && strcmp(g_functions[i].name, name) == 0) return (int)i;
    return -1;
}

static var_type_t decl_var_type(uint32_t node_type) {
    if (node_type == AST_CHAR_DECL) return VAR_CHAR;
    if (node_type == AST_FLOAT_DECL) return VAR_FLOAT;
    if (node_type == AST_BOOL_DECL) return VAR_BOOL;
    return VAR_INT;
}

static void collect_local_symbols(nu_ast_node_t *node) {
    if (!node || node->type == AST_FUNC_DECL) return;
    if (node->type == AST_INT_DECL || node->type == AST_CHAR_DECL || node->type == AST_CONST_DECL || node->type == AST_FLOAT_DECL || node->type == AST_BOOL_DECL) {
        nu_ast_node_t *var = node->first_child;
        if (var && var->val.str && (var->type == AST_VAR_DECL || var->type == AST_IDENT)) {
            symb *existing = symtab_lookup(SymTable, var->val.str);
            if (!existing || existing->scope != SCOPE_LOCAL) {
                var_type_t type = decl_var_type(node->type);
                symb *sym = symtab_add(SymTable, var->val.str, type);
                if (sym) {
                    sym->scope = SCOPE_LOCAL;
                    sym->is_const = node->type == AST_CONST_DECL;
                    for (nu_ast_node_t *c = node->first_child; c; c = c->next_sibling) if (c->type == AST_ARRAY_SIZE) { sym->is_array = 1; sym->array_size = (size_t)c->val.i64; sym->elem_size = type == VAR_CHAR ? 1 : WORD_SIZE; }
                }
            }
        }
    }
    if (node->type == AST_TRY_STMT) {
        nu_ast_node_t *try_block = node->first_child;
        nu_ast_node_t *catch_ident = try_block ? try_block->next_sibling : NULL;
        if (catch_ident && catch_ident->type == AST_IDENT && catch_ident->val.str) {
            symb *existing = symtab_lookup(SymTable, catch_ident->val.str);
            if (!existing || existing->scope != SCOPE_LOCAL) {
                symb *sym = symtab_add(SymTable, catch_ident->val.str, VAR_INT);
                if (sym) { sym->scope = SCOPE_LOCAL; }
            }
        }
    }
    for (nu_ast_node_t *c = node->first_child; c; c = c->next_sibling) collect_local_symbols(c);
}

static void rebuild_global_symbols(nu_ast_node_t *root) {
    if (!SymTable) return;
    SymTable->head = NULL;
    for (nu_ast_node_t *n = root ? root->first_child : NULL; n; n = n->next_sibling) {
        if (n->type == AST_INT_DECL || n->type == AST_CHAR_DECL || n->type == AST_CONST_DECL || n->type == AST_FLOAT_DECL || n->type == AST_BOOL_DECL) {
            nu_ast_node_t *var = n->first_child;
            if (!var || !var->val.str) continue;
            symb *sym = symtab_add(SymTable, var->val.str, decl_var_type(n->type));
            if (!sym) continue;
            sym->scope = SCOPE_GLOBAL;
            sym->is_const = n->type == AST_CONST_DECL;
            for (nu_ast_node_t *c = n->first_child; c; c = c->next_sibling) if (c->type == AST_ARRAY_SIZE) { sym->is_array = 1; sym->array_size = (size_t)c->val.i64; sym->elem_size = sym->type == VAR_CHAR ? 1 : WORD_SIZE; }
        } else if (n->type == AST_EXTERN_DECL && n->val.str) {
            symb *sym = symtab_add(SymTable, n->val.str, VAR_STRING);
            if (sym) { sym->is_ffi = 1; sym->scope = SCOPE_GLOBAL; }
        }
    }
}

static void emit_function_return(void) {
    emit(EMIT_POPM((1u << R1) | (1u << R2) | (1u << R13) | (1u << R14)));

    emit(EMIT_RET());
}

#define FFI_TYPE_UNKNOWN 7

int eval_expr(nu_ast_node_t *node);
void compile_node(nu_ast_node_t *node);
int compile_expr(nu_ast_node_t *node, int target_reg);

static void removequotes(const char *in, char *out, size_t out_size);
static void unescape(const char *in, char *out, size_t out_sz);

static int alloc_stack_offset(int size_bytes) {
    int aligned_size = (size_bytes + (WORD_SIZE - 1)) & ~(WORD_SIZE - 1);

    if (aligned_size <= 0) {
        return 0;
    }

    if (global_data_offset + global_data_offset > RAM_SIZE) {
        return 0;
    }

    if ((size_t)current_frame_bytes + (size_t)aligned_size + global_data_offset >= RAM_SIZE - 4) {
        fprintf(stderr, _("Error: stack frame is too large\n"));
        return 0;
    }

    current_frame_bytes += aligned_size;
    return -current_frame_bytes;
}

static int alloc_global_storage(size_t size) {
    size_t aligned = (global_data_offset + WORD_SIZE - 1) & ~((size_t)WORD_SIZE - 1);

    if (size == 0) size = WORD_SIZE;
    size = (size + WORD_SIZE - 1) & ~((size_t)WORD_SIZE - 1);

    if (aligned > RAM_SIZE - WORD_SIZE || size > RAM_SIZE - WORD_SIZE - aligned) {
        fprintf(stderr, _("Error: global data area is too large\n"));
        return -1;
    }

    if (aligned + size >= RAM_SIZE - WORD_SIZE) {
        fprintf(stderr, _("Error: global data overlaps stack\n"));
        return -1;
    }

    global_data_offset = aligned + size;
    return (int)aligned;
}

static int global_fp_offset(int address) {
    return address - (RAM_SIZE - 4);
}

static void emit(Instruction inst) {
    if (!code_buf) {
        code_buf = nu_alloc(g_mm, sizeof(BytecodeBuffer));

        if (!code_buf) {
            return;
        }

        code_buf->capacity = 64;
        code_buf->count = 0;
        code_buf->instructions = nu_alloc(
            g_mm,
            code_buf->capacity * sizeof(Instruction)
        );

        if (!code_buf->instructions) {
            nu_free(g_mm, code_buf);
            code_buf = NULL;
            return;
        }
    }

    if (code_buf->count >= code_buf->capacity) {
        code_buf->capacity *= 2;

        code_buf->instructions = nu_realloc(
            g_mm,
            code_buf->instructions,
            code_buf->capacity * sizeof(Instruction)
        );

        if (!code_buf->instructions) {
            code_buf = NULL;
            return;
        }
    }

    code_buf->instructions[code_buf->count++] = inst;
}

static int get_node_value(nu_ast_node_t *node) {
    if (!node) return 0;

    switch (node->type) {
        case AST_CONST: {
            if (!node->val.str) return 0;

            char clean[512];

            removequotes(node->val.str, clean, sizeof(clean));

            if (node->val.str[0] == '\'') {
                return (unsigned char)clean[0];
            }

            return atoi(clean);
        }

        case AST_IDENT: {
            symb *sym = symtab_lookup(SymTable, node->val.str);

            if (sym && sym->scope == SCOPE_GLOBAL && !sym->is_array) {
                return sym->val;
            }

            return 0;
        }

        case AST_NEGATIVE:
            return -get_node_value(node->first_child);

        case AST_BNOT:
            return ~get_node_value(node->first_child);

        case AST_LNOT:
            return !get_node_value(node->first_child);

        case AST_ADD: {
            nu_ast_node_t *l = node->first_child;
            nu_ast_node_t *r = l ? l->next_sibling : NULL;

            return get_node_value(l) + get_node_value(r);
        }

        case AST_SUB: {
            nu_ast_node_t *l = node->first_child;
            nu_ast_node_t *r = l ? l->next_sibling : NULL;

            return get_node_value(l) - get_node_value(r);
        }

        case AST_MUL: {
            nu_ast_node_t *l = node->first_child;
            nu_ast_node_t *r = l ? l->next_sibling : NULL;

            return get_node_value(l) * get_node_value(r);
        }

        case AST_DIV: {
            nu_ast_node_t *l = node->first_child;
            nu_ast_node_t *r = l ? l->next_sibling : NULL;
            int den = get_node_value(r);

            return den != 0 ? get_node_value(l) / den : 0;
        }

        case AST_MOD: {
            nu_ast_node_t *l = node->first_child;
            nu_ast_node_t *r = l ? l->next_sibling : NULL;
            int den = get_node_value(r);

            return den != 0 ? get_node_value(l) % den : 0;
        }

        case AST_BAND: {
            nu_ast_node_t *l = node->first_child;
            nu_ast_node_t *r = l ? l->next_sibling : NULL;

            return get_node_value(l) & get_node_value(r);
        }

        case AST_BOR: {
            nu_ast_node_t *l = node->first_child;
            nu_ast_node_t *r = l ? l->next_sibling : NULL;

            return get_node_value(l) | get_node_value(r);
        }

        case AST_BXOR: {
            nu_ast_node_t *l = node->first_child;
            nu_ast_node_t *r = l ? l->next_sibling : NULL;

            return get_node_value(l) ^ get_node_value(r);
        }

        case AST_SHL: {
            nu_ast_node_t *l = node->first_child;
            nu_ast_node_t *r = l ? l->next_sibling : NULL;

            return get_node_value(l) << get_node_value(r);
        }

        case AST_SHR: {
            nu_ast_node_t *l = node->first_child;
            nu_ast_node_t *r = l ? l->next_sibling : NULL;

            return get_node_value(l) >> get_node_value(r);
        }

        default:
            return 0;
    }
}

static int const_is_float(const char *s) {
    if (!s || s[0] < '0' || s[0] > '9') return 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) return 0;
    return strchr(s, '.') || strchr(s, 'e') || strchr(s, 'E');
}

static var_type_t expr_var_type(nu_ast_node_t *node) {
    if (!node) return VAR_UNKNOWN;

    switch (node->type) {
        case AST_CONST:
            if (!node->val.str) return VAR_UNKNOWN;
            if (node->val.str[0] == '\'') return VAR_CHAR;
            if (node->val.str[0] == '"') return VAR_STRING;
            if (const_is_float(node->val.str)) return VAR_FLOAT;
            return VAR_INT;

        case AST_IDENT: {
            symb *sym = symtab_lookup(SymTable, node->val.str);
            return sym ? sym->type : VAR_UNKNOWN;
        }

	case AST_DEREF:
	    return expr_var_type(node->first_child);  /* pointer to T -> T */

	case AST_ADDR:
	    return VAR_INT;  /* addresses are just ints in Paw */

        case AST_ARRAY_INDEX:
            return expr_var_type(node->first_child);

        case AST_CAST:
            if (node->val.str) {
                if (strcmp(node->val.str, "char") == 0) return VAR_CHAR;
                if (strcmp(node->val.str, "int") == 0) return VAR_INT;
                if (strcmp(node->val.str, "float") == 0) return VAR_FLOAT;
                if (strcmp(node->val.str, "bool") == 0) return VAR_BOOL;
            }

            return expr_var_type(node->first_child);

        case AST_FUNC_CALL: {

            if (node->val.str && g_root_node) {
                for (nu_ast_node_t *fn = g_root_node->first_child; fn; fn = fn->next_sibling) {
                    if (fn->type != AST_FUNC_DECL || !fn->val.str || strcmp(fn->val.str, node->val.str) != 0) continue;
                    for (nu_ast_node_t *c = fn->first_child; c; c = c->next_sibling) {
                        if (c->type != AST_FUNC_RETURN_TYPE) continue;
                        for (nu_ast_node_t *t = c->first_child; t; t = t->next_sibling) {
                            if (t->type == AST_TYPE_SPEC && t->val.str) {
                                if (strcmp(t->val.str, "float") == 0) return VAR_FLOAT;
                                if (strcmp(t->val.str, "char") == 0) return VAR_CHAR;
                                if (strcmp(t->val.str, "int") == 0) return VAR_INT;
                            }
                        }
                    }
                }
            }
            return VAR_INT;
        }

        default:

            for (nu_ast_node_t *c = node->first_child; c; c = c->next_sibling) {
                if (expr_var_type(c) == VAR_FLOAT) return VAR_FLOAT;
            }
            if (node->first_child) {
                return expr_var_type(node->first_child);
            }

            return VAR_UNKNOWN;
    }
}

static void emit_convert(int reg, var_type_t from, var_type_t to) {
    if (from == to) return;
#ifndef NOSRY_NO_FLOAT
    if (to == VAR_FLOAT && from != VAR_FLOAT && from != VAR_UNKNOWN && from != VAR_STRING) {
        emit(EMIT_I2F(reg, reg));
    } else if (from == VAR_FLOAT && to != VAR_FLOAT && to != VAR_UNKNOWN) {
        emit(EMIT_F2I(reg, reg));
    }
#endif
}


static var_type_t current_func_ret_type(void) {
    if (g_current_function < 0 || (size_t)g_current_function >= g_function_count) return VAR_UNKNOWN;
    nu_ast_node_t *fn = g_functions[g_current_function].node;
    for (nu_ast_node_t *c = fn ? fn->first_child : NULL; c; c = c->next_sibling) {
        if (c->type == AST_FUNC_RETURN_TYPE) {
            for (nu_ast_node_t *t = c->first_child; t; t = t->next_sibling) {
                if (t->type == AST_TYPE_SPEC && t->val.str) {
                    if (strcmp(t->val.str, "float") == 0) return VAR_FLOAT;
                    if (strcmp(t->val.str, "char") == 0) return VAR_CHAR;
                    if (strcmp(t->val.str, "int") == 0) return VAR_INT;
                    if (strcmp(t->val.str, "bool") == 0) return VAR_BOOL;
                }
            }
        }
    }
    return VAR_UNKNOWN;
}

const char *ffi_library_for_alias(const char *alias) {
    if (!alias || !g_root_node) return NULL;

    for (nu_ast_node_t *child = g_root_node->first_child;
         child != NULL;
         child = child->next_sibling) {
        if (child->type != AST_EXTERN_DECL) continue;
        if (!child->val.str) continue;
        if (strcmp(child->val.str, alias) != 0) continue;

        nu_ast_node_t *lib = child->first_child;

        if (lib && lib->type == AST_LIB_DECL && lib->val.str) {
            return lib->val.str;
        }
    }

    return NULL;
}

static int register_runtime_string(const char *str) {
    if (!str) return -1;
    return vm_register_string(str);
}

static int compile_ffi_argument(nu_ast_node_t *node, int target_reg) {
    if (!node) {
        emit(EMIT_LOAD(target_reg, 0));
        return target_reg;
    }

    if (node->type == AST_CONST &&
        node->val.str &&
        node->val.str[0] == '"') {
        char clean[1024];
        char real[1024];

        removequotes(node->val.str, clean, sizeof(clean));
        unescape(clean, real, sizeof(real));

        int string_id = register_runtime_string(real);

        if (string_id < 0) {
            fprintf(stderr, _("FFI: failed to register string argument\n"));
            emit(EMIT_LOAD(target_reg, 0));
            return target_reg;
        }

        emit(EMIT_LOAD(target_reg, string_id));
        return target_reg;
    }

    return compile_expr(node, target_reg);
}

static int ffi_expr_type(nu_ast_node_t *node) {
    if (!node) return FFI_TYPE_UNKNOWN;

    switch (node->type) {
        case AST_CONST:
            if (!node->val.str) return FFI_TYPE_UNKNOWN;
            if (node->val.str[0] == '"') return PAW_FFI_CSTRING;
            if (node->val.str[0] == '\'') return PAW_FFI_CHAR;
            return PAW_FFI_INT;

	case AST_IDENT: {
	    if (!node->val.str) return FFI_TYPE_UNKNOWN;

	    symb *sym = symtab_lookup(SymTable, node->val.str);
	    if (!sym) return FFI_TYPE_UNKNOWN;
	    if (sym->type == VAR_CHAR) return PAW_FFI_CHAR;

	    return PAW_FFI_INT;
	}

        case AST_ARRAY_INDEX:
            return expr_var_type(node) == VAR_CHAR ? PAW_FFI_CHAR : PAW_FFI_INT;

        case AST_NEGATIVE:
        case AST_ADD:
        case AST_SUB:
        case AST_MUL:
        case AST_DIV:
        case AST_MOD:
        case AST_BAND:
        case AST_BOR:
        case AST_BXOR:
        case AST_SHL:
        case AST_SHR:
        case AST_BNOT:
        case AST_LNOT:
            return PAW_FFI_INT;

        default:
            return FFI_TYPE_UNKNOWN;
    }
}

static uint64_t ffi_pack_types(nu_ast_node_t *first_arg, uint32_t *argc_out) {
    uint64_t packed = 0;
    uint32_t argc = 0;

    for (nu_ast_node_t *arg = first_arg;
         arg != NULL && argc < 15;
         arg = arg->next_sibling) {
        uint64_t type = (uint64_t)(ffi_expr_type(arg) & 0x7);

        packed |= type << (argc * 3);
        argc++;
    }

    if (argc_out) {
        *argc_out = argc;
    }

    return packed;
}

static int find_array_symbol(nu_ast_node_t *node, symb **sym_out) {
    if (!node || node->type != AST_ARRAY_INDEX) {
        return -1;
    }

    nu_ast_node_t *array_node = node->first_child;

    if (!array_node || array_node->type != AST_IDENT || !array_node->val.str) {
        fprintf(stderr, _("Error: array expression must name an array\n"));
        return -1;
    }

    symb *sym = symtab_lookup(SymTable, array_node->val.str);

    if (!sym) {
        fprintf(
            stderr,
            _("Error: Undefined array '%s'\n"),
            array_node->val.str
        );
        return -1;
    }

    if (!sym->is_array) {
        fprintf(
            stderr,
            _("Error: '%s' is not an array\n"),
            array_node->val.str
        );
        return -1;
    }

    if (sym_out) {
        *sym_out = sym;
    }

    return 0;
}

static void emit_array_address(nu_ast_node_t *node, symb *sym, int target_reg, int index_reg) {
    nu_ast_node_t *index = node->first_child
        ? node->first_child->next_sibling
        : NULL;

    if (!index) {
        emit(EMIT_LOAD(target_reg, 0));
        return;
    }

    compile_expr(index, index_reg);

    if (sym->elem_size == WORD_SIZE) emit(EMIT_SHL(index_reg, index_reg, WORD_SIZE == 8 ? 3 : 2));

    int base_offset;

    if (sym->scope == SCOPE_GLOBAL) {

        emit(EMIT_LOAD(target_reg, RAM_SIZE - 4));
        base_offset = global_fp_offset(sym->location);
    } else {
        emit(EMIT_GETFP(target_reg));
        base_offset = sym->location;
    }

    if (base_offset != 0) {
        emit(EMIT_LEA(target_reg, target_reg, base_offset));
    }

    emit(EMIT_ADD(target_reg, target_reg, index_reg));
}

static void emit_array_store(symb *sym, int value_reg, int address_reg) {
    if (sym->elem_size == 1) {
        emit(EMIT_STOREB_MEM(value_reg, address_reg, 0));
    } else {
        emit(EMIT_STORE_MEM(value_reg, address_reg, 0));
    }
}


static void emit_array_base(symb *sym, int reg) {
    if (sym->scope == SCOPE_GLOBAL) {
        emit(EMIT_LOAD(reg, RAM_SIZE - 4));
        emit(EMIT_LEA(reg, reg, global_fp_offset(sym->location)));
    } else {
        emit(EMIT_GETFP(reg));
        if (sym->location != 0) {
            emit(EMIT_LEA(reg, reg, sym->location));
        }
    }
}

static void emit_array_memset(symb *sym, int addr_reg) {
    size_t total = sym->array_size * (sym->elem_size ? sym->elem_size : 4);
    if (total == 0) return;
    emit_array_base(sym, addr_reg);
    emit(EMIT_LOAD(R1, 0));
    emit(EMIT_MEMSET(addr_reg, R1, (int)total));
}

static nu_ast_node_t *array_size_node(nu_ast_node_t *decl) {
    for (nu_ast_node_t *child = decl->first_child;
         child != NULL;
         child = child->next_sibling) {
        if (child->type == AST_ARRAY_SIZE) {
            return child;
        }
    }

    return NULL;
}

static nu_ast_node_t *array_init_first_node(nu_ast_node_t *decl) {
    nu_ast_node_t *size_node = array_size_node(decl);

    if (!size_node) {
        return NULL;
    }

    return size_node->next_sibling;
}

static int compile_array_decl(nu_ast_node_t *node, symb *sym) {
    nu_ast_node_t *size_node = array_size_node(node);

    if (!size_node) {
        return -1;
    }

    size_t array_size = (size_t)size_node->val.i64;

    if (sym->array_size != array_size) {
        sym->array_size = array_size;
    }

    if (sym->elem_size == 0) {
        sym->elem_size = (sym->type == VAR_CHAR) ? 1 : 4;
    }

    if (array_size == 0 ||
        array_size > SIZE_MAX / sym->elem_size) {
        fprintf(stderr, _("Error: array is too large\n"));
        return -1;
    }

    size_t total_size = array_size * sym->elem_size;

    if (in_function) {
        if (!sym->storage_allocated) {
            if (total_size > INT32_MAX) {
                fprintf(stderr, _("Error: local array is too large\n"));
                return -1;
            }

            sym->location = alloc_stack_offset((int)total_size);

            if (sym->location == 0) {
                return -1;
            }

            sym->storage_allocated = 1;
        }

        sym->scope = SCOPE_LOCAL;

        emit_array_memset(sym, R2);

        nu_ast_node_t *init = array_init_first_node(node);
        size_t index = 0;

        while (init && index < array_size) {
            compile_expr(init, R1);
            emit(EMIT_PUSH(R1));

            emit(EMIT_GETFP(R2));

            int offset = sym->location + (int)(index * sym->elem_size);

            if (offset != 0) {
                emit(EMIT_LEA(R2, R2, offset));
            }

            emit(EMIT_POP(R1));
            emit_array_store(sym, R1, R2);

            init = init->next_sibling;
            index++;
        }

        return 0;
    }

    sym->scope = SCOPE_GLOBAL;

    if (!sym->storage_allocated) {
        int location = alloc_global_storage(total_size);

        if (location < 0) {
            return -1;
        }

        sym->location = location;
        sym->storage_allocated = 1;
    }

    emit_array_memset(sym, R2);

    nu_ast_node_t *init = array_init_first_node(node);
    size_t index = 0;

    while (init && index < array_size) {
        compile_expr(init, R1);
        emit(EMIT_PUSH(R1));

        emit(EMIT_LOAD(R2, RAM_SIZE - 4));

        int offset = global_fp_offset(sym->location) +
                     (int)(index * sym->elem_size);

        if (offset != 0) {
            emit(EMIT_LEA(R2, R2, offset));
        }

        emit(EMIT_POP(R1));
        emit_array_store(sym, R1, R2);

        init = init->next_sibling;
        index++;
    }

    return 0;
}

static int compile_assignment_node(nu_ast_node_t *node, int target_reg) {
    nu_ast_node_t *var_node = node ? node->first_child : NULL;
    nu_ast_node_t *val_node = var_node
        ? var_node->next_sibling
        : NULL;

    if (!var_node || !val_node) {
        return target_reg;
    }

    if (var_node->type == AST_DEREF) {
        /* *p = val */
        int ptr_reg = R3;

        compile_expr(var_node->first_child, ptr_reg);  /* load pointer */
        compile_expr(val_node, R1);                     /* load value */
        emit(EMIT_STORE_MEM(R1, ptr_reg, 0));           /* store through it */

        if (target_reg != R1) emit(EMIT_MOV(target_reg, R1));
        return target_reg;
    }

    if (var_node->type == AST_ARRAY_INDEX) {
        symb *sym = NULL;

        if (find_array_symbol(var_node, &sym) != 0) {
            return target_reg;
        }

        if (sym->is_const) {
            fprintf(stderr, _("Error: cannot assign to constant array '%s'\n"), sym->name);
            return target_reg;
        }

        compile_expr(val_node, R1);
        emit(EMIT_PUSH(R1));

        emit_array_address(var_node, sym, R2, R13);

        emit(EMIT_POP(R1));
        emit_array_store(sym, R1, R2);

        if (target_reg != R1) {
            emit(EMIT_MOV(target_reg, R1));
        }

        return target_reg;
    }

    if (var_node->type != AST_IDENT || !var_node->val.str) {
        return target_reg;
    }

    const char *var_name = var_node->val.str;
    symb *sym = symtab_lookup(SymTable, var_name);

    if (!sym) {
        fprintf(
            stderr,
            _("Error: Undefined variable '%s'\n"),
            var_name
        );
        return target_reg;
    }

    fprintf(stderr, _("DEBUG: Param '%s' is_array=%d\n"), var_name, sym->is_array);

    if (sym->is_array) {

        symb *src_sym = NULL;
        if (val_node->type == AST_IDENT && val_node->val.str) {
            src_sym = symtab_lookup(SymTable, val_node->val.str);
        }
        if (!src_sym || !src_sym->is_array) {
            fprintf(
                stderr,
                _("Error: array '%s' requires an index\n"),
                var_name
            );
            return target_reg;
        }
        if (sym->is_const) {
            fprintf(stderr, _("Error: cannot assign to constant array '%s'\n"), sym->name);
            return target_reg;
        }
        emit_array_base(sym, R2);
        emit_array_base(src_sym, R3);
        size_t dst_bytes = sym->array_size * (sym->elem_size ? sym->elem_size : 4);
        size_t src_bytes = src_sym->array_size * (src_sym->elem_size ? src_sym->elem_size : 4);
        size_t len = dst_bytes < src_bytes ? dst_bytes : src_bytes;
        if (len > 0) {
            emit(EMIT_MEMCPY(R2, R3, (int)len));
        }
        emit(EMIT_LOAD_MEM(target_reg, R2, 0));
        return target_reg;
    }

    if (sym->is_const) {
        fprintf(stderr, _("Error: cannot assign to constant '%s'\n"), var_name);
        return target_reg;
    }

    compile_expr(val_node, target_reg);
    emit_convert(target_reg, expr_var_type(val_node), sym->type);

    if (sym->scope == SCOPE_GLOBAL) {
        if (!sym->storage_allocated) {
            sym->location = alloc_global_storage(WORD_SIZE);

            if (sym->location < 0) {
                return target_reg;
            }

            sym->storage_allocated = 1;
        }

        int base_reg = (target_reg == R14) ? R13 : R14;
        emit(EMIT_LOAD(base_reg, RAM_SIZE - 4));
        emit(
            EMIT_STORE_MEM(
                target_reg,
                base_reg,
                global_fp_offset(sym->location)
            )
        );
    } else {
        emit(EMIT_STF(target_reg, sym->location));
    }

    return target_reg;
}

int compile_expr(nu_ast_node_t *node, int target_reg) {
    if (!node) return target_reg;

    switch (node->type) {
        case AST_CONST: {
#ifndef NOSRY_NO_FLOAT
            if (node->val.str && const_is_float(node->val.str)) {
                float fv = strtof(node->val.str, NULL);
                int bits;
                memcpy(&bits, &fv, sizeof(bits));
                emit(EMIT_LOAD(target_reg, bits));
                return target_reg;
            }
#endif
            int val = get_node_value(node);

            emit(EMIT_LOAD(target_reg, val));
            return target_reg;
        }

        case AST_IDENT: {
            symb *sym = symtab_lookup(SymTable, node->val.str);

            if (!sym && find_function_entry(node->val.str) >= 0) {

                size_t ref_pc = code_buf->count;
                emit(EMIT_LOAD(target_reg, 0));
                add_func_ref_patch(node->val.str, ref_pc, target_reg);
                return target_reg;
            }

            if (!sym) {
                fprintf(
                    stderr,
                    _("Error: Undefined variable '%s'\n"),
                    node->val.str ? node->val.str : "?"
                );

                emit(EMIT_LOAD(target_reg, 0));
                return target_reg;
            }

            if (sym->is_array) {
                fprintf(
                    stderr,
                    _("Error: array '%s' requires an index\n"),
                    node->val.str
                );

                emit(EMIT_LOAD(target_reg, 0));
                return target_reg;
            }

            if (sym->scope == SCOPE_GLOBAL) {
                if (!sym->storage_allocated) {
                    sym->location = alloc_global_storage(WORD_SIZE);

                    if (sym->location < 0) {
                        emit(EMIT_LOAD(target_reg, 0));
                        return target_reg;
                    }

                    sym->storage_allocated = 1;
                }

                emit(EMIT_LOAD(R14, RAM_SIZE - 4));
                emit(
                    EMIT_LOAD_MEM(
                        target_reg,
                        R14,
                        global_fp_offset(sym->location)
                    )
                );
            } else {
                emit(EMIT_LDF(target_reg, sym->location));
            }

            return target_reg;
        }

        case AST_ARRAY_INDEX: {
            symb *sym = NULL;

            if (find_array_symbol(node, &sym) != 0) {
                emit(EMIT_LOAD(target_reg, 0));
                return target_reg;
            }

            int index_reg = (target_reg == R1) ? R2 : R1;

            emit_array_address(node, sym, target_reg, index_reg);

            if (sym->elem_size == 1) {
                emit(EMIT_LOADB_MEM(target_reg, target_reg, 0));
            } else {
                emit(EMIT_LOAD_MEM(target_reg, target_reg, 0));
            }

            return target_reg;
        }

        case AST_ASSIGN_STMT:
            return compile_assignment_node(node, target_reg);

        case AST_NEGATIVE: {
            nu_ast_node_t *operand = node->first_child;

            if (operand) {
                int scratch = (target_reg == R1) ? R2 : R1;

#ifndef NOSRY_NO_FLOAT
                if (expr_var_type(operand) == VAR_FLOAT) {

                    compile_expr(operand, target_reg);
                    emit(EMIT_LOAD(scratch, INT32_MIN));
                    emit(EMIT_BXOR(target_reg, target_reg, scratch));
                    return target_reg;
                }
#endif
                compile_expr(operand, scratch);
                emit(EMIT_LOAD(target_reg, 0));
                emit(EMIT_SUB(target_reg, target_reg, scratch));
            }

            return target_reg;
        }

        case AST_BNOT: {
            nu_ast_node_t *operand = node->first_child;

            if (operand) {
                compile_expr(operand, target_reg);
                emit(EMIT_BNOT(target_reg, target_reg));
            }

            return target_reg;
        }

        case AST_LNOT: {
            nu_ast_node_t *operand = node->first_child;

            if (operand) {
                int scratch = (target_reg == R1) ? R2 : R1;

                compile_expr(operand, target_reg);

                emit(EMIT_LOAD(scratch, 0));
                emit(EMIT_SUB(scratch, scratch, target_reg));
                emit(EMIT_BOR(target_reg, target_reg, scratch));
                emit(EMIT_SHR(target_reg, 0, 31));

                emit(EMIT_LOAD(scratch, 1));
                emit(EMIT_SUB(scratch, scratch, target_reg));
                emit(EMIT_LOAD(target_reg, 0));
                emit(EMIT_ADD(target_reg, target_reg, scratch));
            }

            return target_reg;
        }

        case AST_LAND:
        case AST_LOR: {
            nu_ast_node_t *left = node->first_child;
            nu_ast_node_t *right = left ? left->next_sibling : NULL;
            if (!left || !right) return target_reg;

            compile_expr(left, target_reg);
            emit(EMIT_CMPI(target_reg, 0));
            size_t jmp_idx = code_buf->count;
            if (node->type == AST_LAND) emit(EMIT_JZ(0));
            else emit(EMIT_JNZ(0));

            compile_expr(right, target_reg);
            emit(EMIT_CMPI(target_reg, 0));
            size_t set_false = code_buf->count;
            emit(EMIT_JZ(0));
            emit(EMIT_LOAD(target_reg, 1));
            size_t skip = code_buf->count;
            emit(EMIT_JMP(0));
            size_t false_pc = code_buf->count;
            emit(EMIT_LOAD(target_reg, 0));
            size_t end_pc = code_buf->count;

            code_buf->instructions[jmp_idx] = (node->type == AST_LAND) ? EMIT_JZ(end_pc) : EMIT_JNZ(end_pc);
            code_buf->instructions[set_false] = EMIT_JZ(false_pc);
            code_buf->instructions[skip] = EMIT_JMP(end_pc);
            return target_reg;
        }

        case AST_CAST: {
            nu_ast_node_t *operand = node->first_child;

            if (operand) {
                compile_expr(operand, target_reg);

                var_type_t to = expr_var_type(node);
                var_type_t from = expr_var_type(operand);

                if (node->val.str && strcmp(node->val.str, "char") == 0) {
                    emit(EMIT_BAND(target_reg, target_reg, R14));
                } else {
                    emit_convert(target_reg, from, to);
                }
            }

            return target_reg;
        }

        case AST_ADDR: {
            nu_ast_node_t *operand = node->first_child;

            if (!operand || operand->type != AST_IDENT || !operand->val.str) {
                emit(EMIT_LOAD(target_reg, 0));
                return target_reg;
            }

            symb *sym = symtab_lookup(SymTable, operand->val.str);

            if (!sym) {
                fprintf(stderr, _("Error: Undefined variable '%s'\n"), operand->val.str);
                emit(EMIT_LOAD(target_reg, 0));
                return target_reg;
            }

            if (sym->scope == SCOPE_GLOBAL) {
                if (!sym->storage_allocated) {
                    sym->location = alloc_global_storage(WORD_SIZE);
                    sym->storage_allocated = sym->location >= 0;
                }
                emit(EMIT_LOAD(target_reg, RAM_SIZE - 4));
                int off = global_fp_offset(sym->location);
                if (off != 0) emit(EMIT_LEA(target_reg, target_reg, off));
            } else {
                emit(EMIT_GETFP(target_reg));
                if (sym->location != 0) emit(EMIT_LEA(target_reg, target_reg, sym->location));
            }

            return target_reg;
        }

        case AST_DEREF: {
            nu_ast_node_t *operand = node->first_child;

            if (!operand) {
                emit(EMIT_LOAD(target_reg, 0));
                return target_reg;
            }

            int ptr_reg = (target_reg == R1) ? R2 : R1;

            compile_expr(operand, ptr_reg);
            emit(EMIT_LOAD_MEM(target_reg, ptr_reg, 0));

            return target_reg;
        }

        case AST_ADD:
        case AST_SUB:
        case AST_MUL:
        case AST_DIV:
        case AST_MOD:
        case AST_BAND:
        case AST_BOR:
        case AST_BXOR:
        case AST_SHL:
        case AST_SHR: {
            nu_ast_node_t *left = node->first_child;
            nu_ast_node_t *right = left
                ? left->next_sibling
                : NULL;

            if (!left || !right) {
                return target_reg;
            }

            var_type_t left_type = expr_var_type(left);
            var_type_t right_type = expr_var_type(right);
#ifndef NOSRY_NO_FLOAT
            int float_op = left_type == VAR_FLOAT || right_type == VAR_FLOAT;
#else
            int float_op = 0;
#endif

            compile_expr(left, target_reg);
            if (float_op) emit_convert(target_reg, left_type, VAR_FLOAT);

            int right_reg = (target_reg == R1) ? R2 : R1;

            emit(EMIT_PUSH(target_reg));
            compile_expr(right, right_reg);
            emit(EMIT_POP(target_reg));
            if (float_op) emit_convert(right_reg, right_type, VAR_FLOAT);

            switch (node->type) {
                case AST_ADD:
#ifndef NOSRY_NO_FLOAT
                    if (float_op) { emit(EMIT_FADD(target_reg, right_reg)); }
                    else
#endif
                    emit(EMIT_ADD(target_reg, target_reg, right_reg));
                    break;

                case AST_SUB:
#ifndef NOSRY_NO_FLOAT
                    if (float_op) { emit(EMIT_FSUB(target_reg, right_reg)); }
                    else
#endif
                    emit(EMIT_SUB(target_reg, target_reg, right_reg));
                    break;

                case AST_MUL:
#ifndef NOSRY_NO_FLOAT
                    if (float_op) { emit(EMIT_FMUL(target_reg, right_reg)); }
                    else
#endif
                    emit(EMIT_MUL(target_reg, target_reg, right_reg));
                    break;

                case AST_DIV:

#ifndef NOSRY_NO_FLOAT
                    if (float_op) { emit(EMIT_FDIV(target_reg, right_reg)); }
                    else
#endif
                    emit(EMIT_SDIV(target_reg, right_reg));
                    break;

                case AST_MOD:
#ifndef NOSRY_NO_FLOAT
                    if (float_op) {
                        emit(EMIT_F2I(target_reg, target_reg));
                        emit(EMIT_F2I(right_reg, right_reg));
                        emit(EMIT_SMOD(target_reg, right_reg));
                        emit(EMIT_I2F(target_reg, target_reg));
                    } else
#endif
                    emit(EMIT_SMOD(target_reg, right_reg));
                    break;

                case AST_BAND:
                    emit(EMIT_BAND(target_reg, target_reg, right_reg));
                    break;

                case AST_BOR:
                    emit(EMIT_BOR(target_reg, target_reg, right_reg));
                    break;

                case AST_BXOR:
                    emit(EMIT_BXOR(target_reg, target_reg, right_reg));
                    break;

                case AST_SHL:
                    emit(EMIT_SHLR(target_reg, right_reg));
                    break;

                case AST_SHR: {

                    int imm = (right->type == AST_CONST) ? get_node_value(right) : -1;
                    if (imm >= 0 && imm < 32) {
                        emit(EMIT_SAR(target_reg, imm));
                    } else {
                        int sign_reg = R3, mask_reg = R4;
                        emit(EMIT_MOV(sign_reg, target_reg));
                        emit(EMIT_SHR(sign_reg, sign_reg, 31));
                        emit(EMIT_LOAD(mask_reg, 0));
                        emit(EMIT_SUB(mask_reg, mask_reg, sign_reg));
                        emit(EMIT_SHLR(mask_reg, right_reg));
                        emit(EMIT_SHRR(target_reg, right_reg));
                        emit(EMIT_BOR(target_reg, target_reg, mask_reg));
                    }
                    break;
                }

                default:
                    break;
            }

            return target_reg;
        }

	case AST_LT:
        case AST_GT:
        case AST_EQ:
        case AST_NEQ:
        case AST_LEQ:
        case AST_GEQ: {
            nu_ast_node_t *left = node->first_child;
            nu_ast_node_t *right = left ? left->next_sibling : NULL;

            if (!left || !right) return target_reg;

            int right_reg = (target_reg == R1) ? R2 : R1;

            var_type_t left_type = expr_var_type(left);
            var_type_t right_type = expr_var_type(right);
#ifndef NOSRY_NO_FLOAT
            int float_cmp = left_type == VAR_FLOAT || right_type == VAR_FLOAT;
#else
            int float_cmp = 0;
#endif

            compile_expr(left, target_reg);
            if (float_cmp) emit_convert(target_reg, left_type, VAR_FLOAT);

            emit(EMIT_PUSH(target_reg));
            compile_expr(right, right_reg);
            emit(EMIT_POP(target_reg));
            if (float_cmp) emit_convert(right_reg, right_type, VAR_FLOAT);

#ifndef NOSRY_NO_FLOAT
            if (float_cmp) emit(EMIT_FCMP(target_reg, right_reg));
            else
#endif
            emit(EMIT_CMP(target_reg, right_reg));

            size_t cond_branch_idx = code_buf->count;

            switch (node->type) {
                case AST_LT:  emit(EMIT_JLT(0)); break;
                case AST_GT:  emit(EMIT_JGT(0)); break;
                case AST_EQ:  emit(EMIT_JZ(0));  break;
                case AST_NEQ: emit(EMIT_JNZ(0)); break;
                case AST_LEQ:
                    emit(EMIT_JLT(0));
                    emit(EMIT_JZ(0));
                    break;
                case AST_GEQ:
                    emit(EMIT_JGT(0));
                    emit(EMIT_JZ(0));
                    break;
                default: break;
            }

            emit(EMIT_LOAD(target_reg, 0));
            size_t skip_idx = code_buf->count;
            emit(EMIT_JMP(0));

            size_t true_pc = code_buf->count;
            emit(EMIT_LOAD(target_reg, 1));
            size_t end_pc = code_buf->count;

            if (node->type == AST_LEQ || node->type == AST_GEQ) {
                code_buf->instructions[cond_branch_idx]     = (node->type == AST_LEQ) ? EMIT_JLT(true_pc) : EMIT_JGT(true_pc);
                code_buf->instructions[cond_branch_idx + 1] = EMIT_JZ(true_pc);
            } else {
                switch (node->type) {
                    case AST_LT:  code_buf->instructions[cond_branch_idx] = EMIT_JLT(true_pc); break;
                    case AST_GT:  code_buf->instructions[cond_branch_idx] = EMIT_JGT(true_pc); break;
                    case AST_EQ:  code_buf->instructions[cond_branch_idx] = EMIT_JZ(true_pc);  break;
                    case AST_NEQ: code_buf->instructions[cond_branch_idx] = EMIT_JNZ(true_pc); break;
                    default: break;
                }
            }

            code_buf->instructions[skip_idx] = EMIT_JMP(end_pc);

            return target_reg;
        }

        case AST_FUNC_CALL: {
            nu_ast_node_t *target_fn = NULL;
            for (nu_ast_node_t *child = g_root_node->first_child; child; child = child->next_sibling) if (child->type == AST_FUNC_DECL && child->val.str && node->val.str && strcmp(child->val.str, node->val.str) == 0) { target_fn = child; break; }
            if (!target_fn) {

                symb *ptrsym = symtab_lookup(SymTable, node->val.str);
                if (!ptrsym || ptrsym->is_array) {
                    fprintf(stderr, _("Runtime Error: Undefined function '%s'\n"), node->val.str ? node->val.str : "?");
                    emit(EMIT_LOAD(target_reg, 0));
                    return target_reg;
                }
                for (nu_ast_node_t *arg = node->first_child; arg; arg = arg->next_sibling) { compile_expr(arg, R1); emit(EMIT_PUSH(R1)); }
                if (ptrsym->scope == SCOPE_GLOBAL) {
                    if (!ptrsym->storage_allocated) {
                        ptrsym->location = alloc_global_storage(WORD_SIZE);
                        ptrsym->storage_allocated = ptrsym->location >= 0;
                    }
                    emit(EMIT_LOAD(R14, RAM_SIZE - 4));
                    emit(EMIT_LOAD_MEM(R2, R14, global_fp_offset(ptrsym->location)));
                } else {
                    emit(EMIT_LDF(R2, ptrsym->location));
                }
                emit(EMIT_CALL_REG(R2));
                if (target_reg != R0) emit(EMIT_MOV(target_reg, R0));
                return target_reg;
            }
            int expected = function_param_count(target_fn);
            int argc = 0;
            for (nu_ast_node_t *arg = node->first_child; arg; arg = arg->next_sibling) argc++;
            if (argc != expected) {
                fprintf(stderr, _("Error: function '%s' expects %d argument(s), got %d\n"), node->val.str, expected, argc);
                emit(EMIT_LOAD(target_reg, 0));
                return target_reg;
            }
            for (nu_ast_node_t *arg = node->first_child; arg; arg = arg->next_sibling) { compile_expr(arg, R1); emit(EMIT_PUSH(R1)); }

            size_t call_pc = code_buf->count;
            emit(EMIT_CALL(0));
            add_call_patch(node->val.str, call_pc, call_pc, g_current_function);
            if (target_reg != R0) emit(EMIT_MOV(target_reg, R0));
            return target_reg;
        }

        case AST_FFI_CALL: {
            nu_ast_node_t *alias_node = node->first_child;

            if (!alias_node ||
                alias_node->type != AST_IDENT ||
                !alias_node->val.str) {
                fprintf(stderr, _("FFI error: malformed module call\n"));
                emit(EMIT_LOAD(target_reg, 0));
                return target_reg;
            }

            const char *alias = alias_node->val.str;
            const char *library = ffi_library_for_alias(alias);

            if (!library || !node->val.str) {
                fprintf(
                    stderr,
                    _("FFI error: invalid library or symbol for '%s'\n"),
                    alias
                );

                emit(EMIT_LOAD(target_reg, 0));
                return target_reg;
            }

            int library_id = register_runtime_string(library);
            int symbol_id = register_runtime_string(node->val.str);

            if (library_id < 0 || symbol_id < 0) {
                emit(EMIT_LOAD(target_reg, 0));
                return target_reg;
            }

            emit(EMIT_LOAD(R0, library_id));
            emit(EMIT_LOAD(R1, symbol_id));
            emit(EMIT_SYS(PAW_SYS_FFI_LOOKUP));
            emit(EMIT_PUSH(R0));

            nu_ast_node_t *arg = alias_node->next_sibling;
            uint32_t argc = 0;
            uint64_t packed_types = ffi_pack_types(arg, &argc);

            emit(EMIT_PUSHI(argc));
            emit(EMIT_PUSHI((uint32_t)packed_types));
            emit(EMIT_PUSHI((uint32_t)(packed_types >> 32)));
            emit(EMIT_SYS(PAW_SYS_FFI_CHECK));

            arg = alias_node->next_sibling;

            while (arg) {
                compile_ffi_argument(arg, R1);
                emit(EMIT_PUSH(R1));
                arg = arg->next_sibling;
            }

            for (int i = (int)argc; i >= 1; --i) {
                emit(EMIT_POP(R0 + i));
            }

            emit(EMIT_POP(R0));
            emit(EMIT_SYS(PAW_SYS_FFI_CALL));

            if (target_reg != R0) {
                emit(EMIT_MOV(target_reg, R0));
            }

            return target_reg;
        }

        default:
            return target_reg;
    }
}

static void removequotes(const char *in, char *out, size_t out_size) {
    if (!out || out_size == 0) return;

    if (!in) {
        out[0] = '\0';
        return;
    }

    size_t len = strlen(in);

    if (len >= 2) {
        char first = in[0];
        char last = in[len - 1];

        if ((first == '\'' && last == '\'') ||
            (first == '"' && last == '"')) {
            size_t inner = len - 2;

            if (inner >= out_size) {
                inner = out_size - 1;
            }

            memcpy(out, in + 1, inner);
            out[inner] = '\0';
            return;
        }
    }

    strncpy(out, in, out_size - 1);
    out[out_size - 1] = '\0';
}

static void unescape(const char *in, char *out, size_t out_sz) {
    size_t j = 0;

    for (size_t i = 0;
         in[i] != '\0' && j + 1 < out_sz;
         i++) {
        if (in[i] == '\\') {
            char n = in[i + 1];

            if (n == '\0') {
                break;
            }

            switch (n) {
                case 'n': out[j++] = '\n'; i++; break;
                case 't': out[j++] = '\t'; i++; break;
                case 'r': out[j++] = '\r'; i++; break;
                case '0': out[j++] = '\0'; i++; break;
                case 'a': out[j++] = '\a'; i++; break;
                case 'b': out[j++] = '\b'; i++; break;
                case 'f': out[j++] = '\f'; i++; break;
                case 'v': out[j++] = '\v'; i++; break;
                case '\\': out[j++] = '\\'; i++; break;
                case '"': out[j++] = '"'; i++; break;
                case '\'': out[j++] = '\''; i++; break;
                default: out[j++] = n; i++; break;
            }
        } else {
            out[j++] = in[i];
        }
    }

    out[j] = '\0';
}

void compile_node(nu_ast_node_t *node) {
    if (!node) return;

    switch (node->type) {
        case AST_ROOT:
            for (nu_ast_node_t *child = node->first_child;
                 child != NULL;
                 child = child->next_sibling) {
                compile_node(child);
            }
            break;

        case AST_FUNC_DECL: {
            if (!node->val.str) break;
            add_function_entry(node);
            int fn_index = -1;
            for (size_t i = 0; i < g_function_count; i++) if (g_functions[i].node == node) { fn_index = (int)i; break; }
            if (fn_index < 0) break;
            g_functions[fn_index].pc = code_buf->count;
            bool prev_in_func = in_function;
            int prev_frame_bytes = current_frame_bytes;
            int prev_function = g_current_function;
            symb *scope_head = SymTable ? SymTable->head : NULL;
            in_function = true;
            current_frame_bytes = 0;
            g_current_function = fn_index;
            nu_ast_node_t *param_list = NULL;
            nu_ast_node_t *block = NULL;
            for (nu_ast_node_t *child = node->first_child; child; child = child->next_sibling) {
                if (child->type == AST_PARAM_LIST) param_list = child;
                if (child->type == AST_BLOCK) block = child;
            }
            symb *param_symbols[256];
            int param_count = 0;
            for (nu_ast_node_t *param = param_list ? param_list->first_child : NULL; param && param_count < 256; param = param->next_sibling) {
                const char *name = NULL;
                var_type_t type = VAR_INT;
                for (nu_ast_node_t *pc = param->first_child; pc; pc = pc->next_sibling) {
                    if (pc->type == AST_PARAM_NAME) name = pc->val.str;
                    if (pc->type == AST_TYPE_SPEC && pc->val.str && strcmp(pc->val.str, "char") == 0) type = VAR_CHAR;
                    if (pc->type == AST_TYPE_SPEC && pc->val.str && strcmp(pc->val.str, "float") == 0) type = VAR_FLOAT;
                    if (pc->type == AST_TYPE_SPEC && pc->val.str && strcmp(pc->val.str, "bool") == 0) type = VAR_BOOL;
                }
                if (!name) continue;
                symb *sym = symtab_add(SymTable, name, type);
                if (!sym) continue;
                sym->scope = SCOPE_LOCAL;
                sym->location = alloc_stack_offset(WORD_SIZE);
                sym->storage_allocated = sym->location != 0;
                param_symbols[param_count++] = sym;
            }
            collect_local_symbols(block);

            emit(EMIT_GETFP(R14));
            g_functions[fn_index].frame_adjust_pc = code_buf->count;
            emit(EMIT_ADDI(R14, R14, 0));
            emit(EMIT_SETFP(R14));

            for (int i = param_count - 1; i >= 0; i--) { emit(EMIT_POP(R1)); emit(EMIT_STF(R1, param_symbols[i]->location)); }

            emit(EMIT_PUSHM((1u << R1) | (1u << R2) | (1u << R13) | (1u << R14)));
            if (block) compile_node(block);
            emit_function_return();
            g_functions[fn_index].param_count = param_count;
            g_functions[fn_index].frame_bytes = current_frame_bytes;
            if (g_functions[fn_index].frame_adjust_pc != (size_t)-1) {
                code_buf->instructions[g_functions[fn_index].frame_adjust_pc] = EMIT_ADDI(R14, R14, -(current_frame_bytes + 4));
            }
            if (SymTable) SymTable->head = scope_head;
            current_frame_bytes = prev_frame_bytes;
            in_function = prev_in_func;
            g_current_function = prev_function;
            break;
        }

        case AST_FUNC_CALL:
        case AST_FFI_CALL:
            compile_expr(node, R0);
            break;

        case AST_IF_STMT: {
            nu_ast_node_t *cond = node->first_child;
            nu_ast_node_t *then_branch = cond ? cond->next_sibling : NULL;
            nu_ast_node_t *else_branch = then_branch ? then_branch->next_sibling : NULL;

            if (!cond) break;

            int cond_reg = R14;
            compile_expr(cond, cond_reg);

            emit(EMIT_CMPI(cond_reg, 0));

            size_t jz_idx = code_buf->count;
            emit(EMIT_JZ(0));

            if (then_branch) {
                compile_node(then_branch);
            }

            if (else_branch) {
                size_t jmp_exit_idx = code_buf->count;
                emit(EMIT_JMP(0));

                size_t else_pc = code_buf->count;
                code_buf->instructions[jz_idx] = EMIT_JZ(else_pc);

                compile_node(else_branch);

                size_t exit_pc = code_buf->count;
                code_buf->instructions[jmp_exit_idx] = EMIT_JMP(exit_pc);
            } else {
                size_t exit_pc = code_buf->count;
                code_buf->instructions[jz_idx] = EMIT_JZ(exit_pc);
            }

            break;
        }

	case AST_CONTINUE_STMT: {
            if (g_loop_depth <= 0) {
                fprintf(stderr, _("Error: 'continue' outside of a loop!\n"));
                break;
            }

            loop_context_t *ctx = NULL;
            for (int i = g_loop_depth - 1; i >= 0; i--) {
                if (!g_loop_stack[i].is_switch) { ctx = &g_loop_stack[i]; break; }
            }
            if (!ctx) {
                fprintf(stderr, _("Error: 'continue' outside of a loop!\n"));
                break;
            }

            emit(EMIT_JMP(ctx->start_pc));
            break;
        }

        case AST_BREAK_STMT: {
            if (g_loop_depth <= 0) {
                fprintf(stderr, _("Error: 'break' outside of a loop!\n"));
                break;
            }

            loop_context_t *ctx = &g_loop_stack[g_loop_depth - 1];

            if (ctx->break_count < (sizeof(ctx->break_jumps) / sizeof(ctx->break_jumps[0]))) {
                ctx->break_jumps[ctx->break_count++] = code_buf->count;
                emit(EMIT_JMP(0));
            } else {
                // TODO: handle max break stmt cap per loop if exceed
            }
            break;
        }

	case AST_SWITCH_STMT: {

            nu_ast_node_t *expr = node->first_child;
            if (!expr) break;

            enum { MAX_SWITCH_CASES = 256, MAX_JUMP_TABLE = 1024 };
            nu_ast_node_t *case_nodes[MAX_SWITCH_CASES];
            int case_values[MAX_SWITCH_CASES];
            int case_is_default[MAX_SWITCH_CASES];
            int case_count = 0;
            int default_index = -1;
            int dense = 1;
            int max_value = -1;

            for (nu_ast_node_t *c = expr->next_sibling; c && case_count < MAX_SWITCH_CASES; c = c->next_sibling) {
                if (c->type != AST_CASE_STMT) continue;
                case_nodes[case_count] = c;
                case_is_default[case_count] = (c->first_child && c->first_child->type == AST_CONST && c->first_child->val.str && strcmp(c->first_child->val.str, "default") == 0);
                case_values[case_count] = 0;
                if (case_is_default[case_count]) {
                    default_index = case_count;
                } else if (c->first_child) {
                    case_values[case_count] = get_node_value(c->first_child);
                    if (case_values[case_count] < 0 || case_values[case_count] >= MAX_JUMP_TABLE) dense = 0;
                    if (case_values[case_count] > max_value) max_value = case_values[case_count];
                } else {
                    dense = 0;
                }
                case_count++;
            }
            if (case_count == 0) dense = 0;

            int table_addr = -1;
            int table_size = max_value + 1;
            if (dense) {
                table_addr = alloc_global_storage((size_t)table_size * WORD_SIZE);
                if (table_addr < 0) dense = 0;
            }

            if (g_loop_depth >= MAX_LOOP_DEPTH) {
                fprintf(stderr, _("Error: Exceeded maximum nesting depth!\n"));
                break;
            }
            loop_context_t *ctx = &g_loop_stack[g_loop_depth++];
            ctx->start_pc = 0;
            ctx->break_count = 0;
            ctx->is_switch = 1;

            size_t bounds_jumps[3];
            int bounds_count = 0;
            size_t slot_mov_pcs[MAX_JUMP_TABLE];
            int slot_filled[MAX_JUMP_TABLE];
            size_t case_jz[MAX_SWITCH_CASES];
            size_t default_jmp = (size_t)-1;
            for (int i = 0; i < MAX_JUMP_TABLE; i++) { slot_mov_pcs[i] = (size_t)-1; slot_filled[i] = 0; }
            for (int i = 0; i < MAX_SWITCH_CASES; i++) case_jz[i] = (size_t)-1;

            compile_expr(expr, R2);

            if (dense) {
                emit(EMIT_CMPI(R2, 0));
                bounds_jumps[bounds_count++] = code_buf->count;
                emit(EMIT_JLT(0));
                emit(EMIT_CMPI(R2, table_size));
                bounds_jumps[bounds_count++] = code_buf->count;
                emit(EMIT_JGT(0));
                bounds_jumps[bounds_count++] = code_buf->count;
                emit(EMIT_JZ(0));

                emit(EMIT_LOAD(R14, table_addr));
                for (int i = 0; i < table_size; i++) {
                    slot_mov_pcs[i] = code_buf->count;
                    emit(EMIT_LOAD(R1, 0));
                    emit(EMIT_STORE_MEM(R1, R14, i * 4));
                }

                emit(EMIT_SHL(R2, R2, 2));
                emit(EMIT_ADD(R14, R14, R2));
                emit(EMIT_LOAD_MEM(R3, R14, 0));
                emit(EMIT_JMP_REG(R3));
            } else {
                for (int i = 0; i < case_count; i++) {
                    if (case_is_default[i]) continue;
                    emit(EMIT_CMPI(R2, case_values[i]));
                    case_jz[i] = code_buf->count;
                    emit(EMIT_JZ(0));
                }
                default_jmp = code_buf->count;
                emit(EMIT_JMP(0));
            }

            size_t default_pc = (size_t)-1;
            for (int i = 0; i < case_count; i++) {
                size_t case_pc = code_buf->count;
                if (case_is_default[i]) {
                    default_pc = case_pc;
                } else if (dense) {
                    int v = case_values[i];
                    if (slot_filled[v]) {
                        fprintf(stderr, _("Error: duplicate case value in switch!\n"));
                    } else {
                        code_buf->instructions[slot_mov_pcs[v]] = EMIT_LOAD(R1, (int)case_pc);
                        slot_filled[v] = 1;
                    }
                } else {
                    code_buf->instructions[case_jz[i]] = EMIT_JZ(case_pc);
                }

                nu_ast_node_t *stmt = case_nodes[i]->first_child;
                if (stmt) stmt = stmt->next_sibling;
                for (; stmt; stmt = stmt->next_sibling) compile_node(stmt);
            }

            size_t end_pc = code_buf->count;
            size_t fallback_pc = default_pc != (size_t)-1 ? default_pc : end_pc;

            if (dense) {
                for (int i = 0; i < bounds_count; i++) {
                    Instruction *inst = &code_buf->instructions[bounds_jumps[i]];
                    *inst = (inst->opcode == OP_JLT) ? EMIT_JLT((int)fallback_pc) : (inst->opcode == OP_JZ) ? EMIT_JZ((int)fallback_pc) : EMIT_JGT((int)fallback_pc);
                }

                for (int i = 0; i < table_size; i++) {
                    if (!slot_filled[i]) code_buf->instructions[slot_mov_pcs[i]] = EMIT_LOAD(R1, (int)fallback_pc);
                }
            }
            if (default_jmp != (size_t)-1) code_buf->instructions[default_jmp] = EMIT_JMP((int)fallback_pc);

            for (size_t i = 0; i < ctx->break_count; i++) {
                code_buf->instructions[ctx->break_jumps[i]] = EMIT_JMP(end_pc);
            }
            g_loop_depth--;

            break;
        }

        case AST_WHILE_STMT: {
            nu_ast_node_t *cond = node->first_child;
            nu_ast_node_t *body = cond ? cond->next_sibling : NULL;

            if (!cond) break;

            size_t start_pc = code_buf->count;

            int cond_reg = R14;
            compile_expr(cond, cond_reg);

            emit(EMIT_CMPI(cond_reg, 0));

            size_t jz_idx = code_buf->count;
            emit(EMIT_JZ(0));

            if (g_loop_depth >= MAX_LOOP_DEPTH) {
                fprintf(stderr, _("Loop Error: Exceeded Maximum loop depth!\n"));
                break;
            }

            loop_context_t *ctx = &g_loop_stack[g_loop_depth++];
            ctx->start_pc = start_pc;
            ctx->break_count = 0;
            ctx->is_switch = 0;

            if (body) {
                compile_node(body);
            }

            emit(EMIT_JMP(start_pc));

            size_t exit_pc = code_buf->count;
            code_buf->instructions[jz_idx] = EMIT_JZ(exit_pc);

            for (size_t i = 0; i < ctx->break_count; i++) {
                size_t break_idx = ctx->break_jumps[i];
                code_buf->instructions[break_idx] = EMIT_JMP(exit_pc);
            }

            g_loop_depth--;

            break;
        }

        case AST_DO_WHILE_STMT: {
            nu_ast_node_t *body = node->first_child;
            nu_ast_node_t *cond = body ? body->next_sibling : NULL;
            if (!body || !cond) break;

            if (g_loop_depth >= MAX_LOOP_DEPTH) {
                fprintf(stderr, _("Loop Error: Exceeded Maximum loop depth!\n"));
                break;
            }

            size_t start_pc = code_buf->count;
            loop_context_t *ctx = &g_loop_stack[g_loop_depth++];
            ctx->start_pc = start_pc;
            ctx->break_count = 0;
            ctx->is_switch = 0;

            compile_node(body);

            size_t cond_pc = code_buf->count;
            ctx->start_pc = cond_pc;

            int cond_reg = R14;
            compile_expr(cond, cond_reg);
            emit(EMIT_CMPI(cond_reg, 0));
            emit(EMIT_JNZ(start_pc));

            size_t exit_pc = code_buf->count;
            for (size_t i = 0; i < ctx->break_count; i++) {
                code_buf->instructions[ctx->break_jumps[i]] = EMIT_JMP(exit_pc);
            }
            g_loop_depth--;
            break;
        }

        case AST_FOR_STMT: {
            nu_ast_node_t *init = node->first_child;
            nu_ast_node_t *cond = init ? init->next_sibling : NULL;
            nu_ast_node_t *step = cond ? cond->next_sibling : NULL;
            nu_ast_node_t *body = step ? step->next_sibling : NULL;
            if (!init || !cond || !step || !body) break;

            compile_node(init);

            if (g_loop_depth >= MAX_LOOP_DEPTH) {
                fprintf(stderr, _("Loop Error: Exceeded Maximum loop depth!\n"));
                break;
            }

            size_t cond_pc = code_buf->count;
            int cond_reg = R14;
            compile_expr(cond, cond_reg);
            emit(EMIT_CMPI(cond_reg, 0));
            size_t jz_idx = code_buf->count;
            emit(EMIT_JZ(0));

            loop_context_t *ctx = &g_loop_stack[g_loop_depth++];
            ctx->start_pc = cond_pc;
            ctx->break_count = 0;
            ctx->is_switch = 0;

            compile_node(body);

            size_t step_pc = code_buf->count;
            ctx->start_pc = step_pc;
            compile_node(step);
            emit(EMIT_JMP(cond_pc));

            size_t exit_pc = code_buf->count;
            code_buf->instructions[jz_idx] = EMIT_JZ(exit_pc);
            for (size_t i = 0; i < ctx->break_count; i++) {
                code_buf->instructions[ctx->break_jumps[i]] = EMIT_JMP(exit_pc);
            }
            g_loop_depth--;
            break;
        }

        case AST_EXTERN_DECL:
        case AST_LIB_DECL:
            break;

        case AST_PRINTF_STMT: {
            nu_ast_node_t *fmt_node = node->first_child;

            if (!fmt_node) {
                break;
            }

            size_t in_len = strlen(fmt_node->val.str);
            char *val = nu_alloc(g_mm, in_len + 1);

            if (!val) {
                break;
            }

            removequotes(fmt_node->val.str, val, in_len + 1);

            char *realfmt = nu_alloc(g_mm, in_len + 1);

            if (!realfmt) {
                nu_free(g_mm, val);
                break;
            }

            unescape(val, realfmt, in_len + 1);

            int fmt_id = vm_register_format(realfmt);

            int count = 0;
            nu_ast_node_t *arg = fmt_node->next_sibling;
            int target_regs[16];

            while (arg && count < 16) {
                target_regs[count] = R10 + count; // R10, R11, R12...

                compile_expr(arg, R1);
                emit(EMIT_MOV(target_regs[count], R1));
                count++;
                arg = arg->next_sibling;
            }

            emit(EMIT_LOAD(R0, fmt_id));

            for (int i = 0; i < count; i++) {
                emit(EMIT_MOV(R1 + i, target_regs[i]));
            }

            emit(EMIT_SYS(PAW_SYS_PRINTF));

            nu_free(g_mm, val);
            nu_free(g_mm, realfmt);
            break;
        }

        case AST_PRINT_STMT: {
            nu_ast_node_t *expr = node->first_child;

            if (!expr) {
                break;
            }

            if (expr->type == AST_FFI_CALL) {
                compile_expr(expr, R0);
                emit(EMIT_SYS(PAW_SYS_FFI_PRINT));
                break;
            }

            if (expr->type == AST_CONST &&
                expr->val.str &&
                expr->val.str[0] == '"') {
                size_t orig_len = strlen(expr->val.str);

                char *val = nu_alloc(g_mm, orig_len + 1);
                char *realfmt = nu_alloc(g_mm, orig_len + 1);

                if (val && realfmt) {
                    removequotes(expr->val.str, val, orig_len + 1);
                    unescape(val, realfmt, orig_len + 1);

                    int str_id = vm_register_string(realfmt);

                    emit(EMIT_LOAD(R0, str_id));
                    emit(EMIT_SYS(PAW_SYS_PRINT_STRING));
                }

                if (val) {
                    nu_free(g_mm, val);
                }

                if (realfmt) {
                    nu_free(g_mm, realfmt);
                }

                break;
            }

            const char *fmt_str = "%d\n";

            if (expr_var_type(expr) == VAR_CHAR) {
                fmt_str = "%c\n";
            } else if (expr_var_type(expr) == VAR_FLOAT) {
                fmt_str = "%f\n";
            }

            int fmt_id = vm_register_format(fmt_str);

            compile_expr(expr, R1);
            emit(EMIT_LOAD(R0, fmt_id));
            emit(EMIT_SYS(PAW_SYS_PRINTF));
            break;
        }

        case AST_CONST_DECL:
        case AST_CHAR_DECL:
        case AST_FLOAT_DECL:
        case AST_BOOL_DECL:
        case AST_INT_DECL: {
            nu_ast_node_t *var_node = node->first_child;
            nu_ast_node_t *val_node = var_node
                ? var_node->next_sibling
                : NULL;

            const char *var_name =
                var_node && var_node->val.str
                    ? var_node->val.str
                    : "?";

            symb *sym = symtab_lookup(SymTable, var_name);

            if (!sym) {
                var_type_t type = decl_var_type(node->type);
                if (node->type == AST_CHAR_DECL) type = VAR_CHAR;

                sym = symtab_add(SymTable, var_name, type);

                if (!sym) {
                    break;
                }
            }

            nu_ast_node_t *size_node = array_size_node(node);

            if (size_node || sym->is_array) {
                compile_array_decl(node, sym);
                break;
            }

            if (in_function) {
                sym->scope = SCOPE_LOCAL;

                if (!sym->storage_allocated) {
                    sym->location = alloc_stack_offset(WORD_SIZE);

                    if (sym->location == 0) {
                        break;
                    }

                    sym->storage_allocated = 1;
                }

                if (val_node) {
                    compile_expr(val_node, R1);
                    emit_convert(R1, expr_var_type(val_node), sym->type);
                    emit(EMIT_STF(R1, sym->location));
                } else {
                    emit(EMIT_LOAD(R1, 0));
                    emit(EMIT_STF(R1, sym->location));
                }
            } else {
                sym->scope = SCOPE_GLOBAL;

                if (!sym->storage_allocated) {
                    sym->location = alloc_global_storage(WORD_SIZE);

                    if (sym->location < 0) {
                        break;
                    }

                    sym->storage_allocated = 1;
                }

                if (val_node) {
                    sym->val = get_node_value(val_node);

                    compile_expr(val_node, R1);
                    emit_convert(R1, expr_var_type(val_node), sym->type);

                    emit(EMIT_LOAD(R2, RAM_SIZE - 4));
                    emit(
                        EMIT_STORE_MEM(
                            R1,
                            R2,
                            global_fp_offset(sym->location)
                        )
                    );
                } else {
                    sym->val = 0;

                    emit(EMIT_LOAD(R1, 0));
                    emit(EMIT_LOAD(R2, RAM_SIZE - 4));

                    emit(
                        EMIT_STORE_MEM(
                            R1,
                            R2,
                            global_fp_offset(sym->location)
                        )
                    );
                }
            }

            break;
        }

        case AST_BLOCK:
            for (nu_ast_node_t *stmt = node->first_child;
                 stmt != NULL;
                 stmt = stmt->next_sibling) {
                compile_node(stmt);
            }
            break;

        case AST_RETURN_STMT: {
            nu_ast_node_t *val_node = node->first_child;
            if (val_node) {
                compile_expr(val_node, R0);
                emit_convert(R0, expr_var_type(val_node), current_func_ret_type());
            }
            if (in_function) emit_function_return();
            break;
        }

        case AST_ASSIGN_STMT:
            compile_expr(node, R1);
            break;

        case AST_THROW_STMT: {
            nu_ast_node_t *val = node->first_child;
            if (val) compile_expr(val, R1);
            else emit(EMIT_LOAD(R1, 0));
            emit(EMIT_THROW(R1));
            break;
        }

        case AST_TRY_STMT: {
            nu_ast_node_t *try_block = node->first_child;
            nu_ast_node_t *catch_ident = try_block ? try_block->next_sibling : NULL;
            nu_ast_node_t *catch_block = catch_ident ? catch_ident->next_sibling : NULL;
            if (!try_block || !catch_ident || !catch_block || catch_ident->type != AST_IDENT) break;

            size_t try_start = code_buf->count;
            compile_node(try_block);
            size_t try_end = code_buf->count;
            size_t jmp_end_idx = code_buf->count;
            emit(EMIT_JMP(0));

            size_t catch_pc = code_buf->count;
            /* bind thrown value (VM puts it in R0) to catch var */
            {
                const char *name = catch_ident->val.str ? catch_ident->val.str : "e";
                symb *sym = symtab_lookup(SymTable, name);
                if (!sym || sym->scope != SCOPE_LOCAL) {
                    sym = symtab_add(SymTable, name, VAR_INT);
                    if (sym) {
                        sym->scope = SCOPE_LOCAL;
                        if (!sym->storage_allocated) {
                            sym->location = alloc_stack_offset(4);
                            sym->storage_allocated = sym->location != 0;
                        }
                    }
                }
                if (sym) {
                    if (sym->scope == SCOPE_GLOBAL) {
                        if (!sym->storage_allocated) { sym->location = alloc_global_storage(4); sym->storage_allocated = sym->location >= 0; }
                        emit(EMIT_LOAD(R14, RAM_SIZE - 4));
                        emit(EMIT_STORE_MEM(R0, R14, global_fp_offset(sym->location)));
                    } else {
                        if (!sym->storage_allocated) { sym->location = alloc_stack_offset(4); sym->storage_allocated = sym->location != 0; }
                        emit(EMIT_STF(R0, sym->location));
                    }
                }
            }
            compile_node(catch_block);
            size_t end_pc = code_buf->count;
            code_buf->instructions[jmp_end_idx] = EMIT_JMP(end_pc);

            if (!bytecode_add_exception(code_buf, try_start, try_end, catch_pc)) {
                fprintf(stderr, _("Error: failed to register exception handler (table full or invalid range)\n"));
            }
            break;
        }

        default:
            for (nu_ast_node_t *child = node->first_child;
                 child != NULL;
                 child = child->next_sibling) {
                compile_node(child);
            }
            break;
    }
}


static bool bytecode_add_exception(BytecodeBuffer *buf, vword try_start_pc, vword try_end_pc, vword catch_pc) {
    if (!buf || try_start_pc >= try_end_pc || try_end_pc > buf->count || catch_pc >= buf->count) return false;
    if (buf->exception_count >= MAX_EXCEPTION_TABLE_SIZE) return false;
    if (buf->exception_count >= buf->exception_capacity) {
        size_t new_capacity = buf->exception_capacity ? buf->exception_capacity * 2 : 8;
        VMException *grown = nu_realloc(g_mm, buf->exceptions, new_capacity * sizeof(VMException));
        if (!grown) return false;
        buf->exceptions = grown;
        buf->exception_capacity = new_capacity;
    }
    buf->exceptions[buf->exception_count++] = (VMException){ .try_start_pc = try_start_pc, .try_end_pc = try_end_pc, .catch_pc = catch_pc };
    return true;
}

bool write_bytecode_file(const char *filename, const BytecodeBuffer *buf) {
    if (!buf || !filename) {
        return false;
    }


    if (buf->exception_count > MAX_EXCEPTION_TABLE_SIZE) return false;
    for (size_t i = 0; i < buf->exception_count; i++) {
        if (!buf->exceptions || buf->exceptions[i].try_start_pc >= buf->exceptions[i].try_end_pc || buf->exceptions[i].try_end_pc > buf->count || buf->exceptions[i].catch_pc >= buf->count) return false;
    }

    FILE *f = fopen(filename, "wb");

    if (!f) {
        return false;
    }

    uint32_t str_count = vm_get_string_count();

    VMHeader hdr = {
        .magic = VM_MAGIC,
        .version = VM_VERSION,
        .inst_count = (uint32_t)buf->count,
        .data_size = 0
    };

    if (fwrite(&hdr, sizeof(VMHeader), 1, f) != 1) {
        fclose(f);
        return false;
    }

    fwrite(&str_count, sizeof(uint32_t), 1, f);
    for (uint32_t i = 0; i < str_count; i++) {
        const char *str = vm_get_string(i);
        uint32_t len = str ? (uint32_t)strlen(str) : 0;

        fwrite(&len, sizeof(uint32_t), 1, f);

        if (len > 0) {
            fwrite(str, sizeof(char), len, f);
        }
    }

    fwrite(buf->instructions, sizeof(Instruction), buf->count, f);


    {
        uint32_t section_magic = SEC_EXCEPTIONS;
        uint32_t exc_count = (uint32_t)buf->exception_count;
        if (fwrite(&section_magic, sizeof(uint32_t), 1, f) != 1 || fwrite(&exc_count, sizeof(uint32_t), 1, f) != 1) {
            fclose(f);
            return false;
        }
        if (exc_count && fwrite(buf->exceptions, sizeof(VMException), exc_count, f) != exc_count) {
            fclose(f);
            return false;
        }
    }

    fclose(f);
    return true;
}

void dogma_ast2file(nu_ast_node_t *node, const char *out_filename) {
    if (!node) return;
    g_root_node = node;
    code_buf = NULL;
    in_function = false;
    current_frame_bytes = 0;
    global_data_offset = GLOBAL_DATA_BASE;
    g_function_count = 0;
    g_call_patch_count = 0;
    g_func_ref_patch_count = 0;
    g_current_function = -1;
    rebuild_global_symbols(node);
    for (nu_ast_node_t *child = node->first_child; child; child = child->next_sibling) if (child->type == AST_FUNC_DECL) add_function_entry(child);
    emit(EMIT_LOAD(R14, RAM_SIZE - 4));
    emit(EMIT_SETFP(R14));
    for (nu_ast_node_t *child = node->first_child; child; child = child->next_sibling) if (child->type == AST_CONST_DECL || child->type == AST_INT_DECL || child->type == AST_CHAR_DECL || child->type == AST_FLOAT_DECL) compile_node(child);
    int main_index = -1;
    for (size_t i = 0; i < g_function_count; i++) if (strcmp(g_functions[i].name, "main") == 0) { main_index = (int)i; break; }
    if (main_index >= 0) {
        size_t main_call_pc = code_buf->count;
        emit(EMIT_CALL(0));
        add_call_patch("main", main_call_pc, main_call_pc, -1);
        emit(EMIT_HALT(R0));
    } else {
        for (nu_ast_node_t *child = node->first_child; child; child = child->next_sibling) if (child->type != AST_FUNC_DECL && child->type != AST_CONST_DECL && child->type != AST_INT_DECL && child->type != AST_CHAR_DECL && child->type != AST_FLOAT_DECL && child->type != AST_EXTERN_DECL) compile_node(child);
        emit(EMIT_HALT(R0));
    }
    for (nu_ast_node_t *child = node->first_child; child; child = child->next_sibling) if (child->type == AST_FUNC_DECL) compile_node(child);
    for (size_t i = 0; i < g_call_patch_count; i++) {
        call_patch_t *p = &g_call_patches[i];
        int target = -1;
        for (size_t j = 0; j < g_function_count; j++) if (strcmp(g_functions[j].name, p->name) == 0) { target = (int)j; break; }
        if (target < 0) { fprintf(stderr, _("Error: unresolved function '%s'\n"), p->name); continue; }
        code_buf->instructions[p->call_pc] = EMIT_CALL(g_functions[target].pc);
    }
    for (size_t i = 0; i < g_func_ref_patch_count; i++) {
        func_ref_patch_t *p = &g_func_ref_patches[i];
        int target = find_function_entry(p->name);
        if (target < 0) { fprintf(stderr, _("Error: unresolved function '%s'\n"), p->name); continue; }
        code_buf->instructions[p->inst_pc] = EMIT_LOAD(p->reg, (int)g_functions[target].pc);
    }
    if (code_buf && code_buf->count > 0) {
        write_bytecode_file(out_filename, code_buf);
        nu_free(g_mm, code_buf->exceptions);
        nu_free(g_mm, code_buf->instructions);
        nu_free(g_mm, code_buf);
        code_buf = NULL;
    }
    vm_clear_string_table();
}
