#ifndef LANG_H
#define LANG_H

#include <stdint.h>

#define AST_TYPE_LIST(X) \
    X(AST_ROOT) \
    X(AST_RETURN_STMT) \
    X(AST_CONST) \
    X(AST_IDENT) \
    X(AST_EXPR_BINARY) \
    X(AST_ASSIGN_STMT) \
    X(AST_INT_DECL) \
    X(AST_VAR_DECL) \
    X(AST_CONST_DECL) \
    X(AST_CHAR_DECL) \
    X(AST_FUNC_DECL) \
    X(AST_FUNC_CALL) \
    X(AST_NEGATIVE) \
    X(AST_PARAM_LIST) \
    X(AST_PARAM) \
    X(AST_BLOCK) \
    X(AST_PRINTF_STMT) \
    X(AST_PRINT_STMT) \
    X(AST_TYPE_SPEC) \
    X(AST_PARAM_NAME) \
    X(AST_FUNC_RETURN_TYPE) \
    X(AST_ADD) \
    X(AST_SUB) \
    X(AST_MUL) \
    X(AST_DIV) \
    X(AST_MOD) \
    X(AST_BAND) \
    X(AST_BOR) \
    X(AST_BXOR) \
    X(AST_SHL) \
    X(AST_SHR) \
    X(AST_BNOT) \
    X(AST_LNOT) \
    X(AST_EXTERN_DECL) \
    X(AST_LIB_DECL) \
    X(AST_FFI_CALL) \
    X(AST_CAST) \
    X(AST_ARRAY_INDEX) \
    X(AST_ARRAY_SIZE) \
    X(AST_WHILE_STMT) \
    X(AST_LT) \
    X(AST_GT) \
    X(AST_LEQ) \
    X(AST_GEQ) \
    X(AST_EQ) \
    X(AST_NEQ) \
    X(AST_CONTINUE_STMT) \
    X(AST_BREAK_STMT) \
    X(AST_IF_STMT) \
    X(AST_SWITCH_STMT) \
    X(AST_CASE_STMT) \
    X(AST_FLOAT_DECL) \
    X(AST_ADDR) \
    X(AST_DEREF) \
    X(AST_BOOL_DECL) \
    X(AST_FOR_STMT) \
    X(AST_DO_WHILE_STMT) \
    X(AST_LAND) \
    X(AST_LOR) \
    X(AST_TRY_STMT) \
    X(AST_THROW_STMT)

typedef enum {
#define DEFINE_ENUM(name) name,
    AST_TYPE_LIST(DEFINE_ENUM)
#undef DEFINE_ENUM
    AST_TYPE_COUNT
} ast_type_t;

#ifdef NEED_TYPENAME

static const char *AST_TYPE_NAMES[] = {
#define DEFINE_STRING(name) #name,
    AST_TYPE_LIST(DEFINE_STRING)
#undef DEFINE_STRING
};

static const char *ast_type_name(uint32_t type) {
    if (type < AST_TYPE_COUNT) {
        return _(AST_TYPE_NAMES[type]);
    }
    return _("AST_UNKNOWN");
}

#endif // NEED_TYPENAME

#endif
