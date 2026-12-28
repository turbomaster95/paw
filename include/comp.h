#ifndef COMP_H
#define COMP_H

#include <stdint.h>
#include <stddef.h>

#define MAX_BUFFER_SIZE 8192

enum TokenTypes {
    TOKEN_EOF = 256,
    IDENTIFIER,
    CONSTANT,
    STRING_LITERAL,
    FUNC,
    IF,
    ELSE,
    RETURN,
    INT,
    CHAR,
    CONST,
    PRINTF,
    PRINT,
    RARROW,
    LARROW,
    SHR,
    SHL,
    EXTERN,
    LIB,
    CAST,
    WHILE,
    EQ,
    NEQ,
    LEQ,
    GEQ,
    BREAK,
    CONTINUE,
    FUNCPTR,
    SWITCH,
    CASE,
    DEFAULT,
    FLOAT,
    FOR,
    DO,
    BOOL,
    TRUE,
    FALSE,
    ANDAND,
    OROR,
    TRY,
    CATCH,
    THROW
};

typedef enum {
    VAR_START = 0,
    VAR_INT,
    VAR_STRING,
    VAR_CHAR,
    VAR_UNKNOWN,
    VAR_FUNCPTR,
    VAR_FLOAT,
    VAR_BOOL
} var_type_t;

typedef enum {
    SCOPE_GLOBAL,
    SCOPE_LOCAL
} VarScope;

typedef enum {
    FFI_TYPE_VOID = 0,
    FFI_TYPE_INT,
    FFI_TYPE_CHAR,
    FFI_TYPE_CSTRING,
    FFI_TYPE_POINTER
} ffi_type_t;

#define FFI_MAX_ARGS 16

typedef struct {
    ffi_type_t return_type;
    ffi_type_t args[FFI_MAX_ARGS];
    uint32_t arg_count;
    int variadic;
} ffi_signature_t;

struct Symb {
    char *name;
    var_type_t type;
    VarScope scope;
    int location;
    int val;

    int is_array;
    size_t array_size;
    size_t elem_size;
    int storage_allocated;
    int is_const;

    int is_ffi;
    char *ffi_library;
    char *ffi_symbol;
    ffi_signature_t ffi_signature;

    struct Symb *next;
};

typedef struct Symb symb;

typedef struct symbol_table {
    symb *head;
} symbt;

extern symbt *SymTable;

symb *symtab_add(symbt *table, const char *name, var_type_t type);
symb *symtab_lookup(symbt *table, const char *name);

#endif
