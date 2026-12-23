/* ok.c - OkLang proof of concept: a file of typed functions -> C11.
 *
 * Pipeline: read -> lex + parse -> type check -> emit. Nothing is emitted
 * until the whole program has passed the checker. The first error is reported as
 * FILE:LINE:COL and ends the process, and memory is never freed: the compiler
 * is a short-lived process working on a few small files.
 *
 * User text never reaches the C output raw: names get an ok_ prefix, Int
 * literals are re-printed from their value and Text literals are re-escaped.
 *
 * The words added after v0.2 (var, for, in, step, record, use, host, while, Bytes,
 * Samples, File, Host and the built-in function names) are recognized by position
 * and are not reserved, so every older program keeps its meaning.
 *
 * A function can call the ones before it in the file, and nothing else besides
 * the built-in functions. So a call is resolved while it is parsed, there is no
 * recursion, and the C functions need no declarations ahead of their use. The
 * same goes for records: a type or a literal names one that is declared above it.
 *
 * A file can use the functions and records of other files, its modules (see
 * "modules" below). They are parsed first, once each, into the same tables, so
 * the C of a program with modules is that of one file with everything in it.
 *
 * A host function is only declared here; the C program defines it. Nothing is
 * assumed about its result or about the buffers that it was given. Only a
 * function with a Host parameter can call one, or contain a 'while' loop.
 *
 * The emitted C checks every operation that can fail, except where that is
 * proven unnecessary in one of two ways (see "static ranges" and "loop
 * preflight" below). There is no option that turns checks off.
 *
 * Built with -DOKLANG_OPTIMIZE, the compiler emits faster C with the same results,
 * runtime errors and writes: overflow checks use the builtin functions of gcc and
 * clang, and the range of an Int result is known where the function is called.
 * Without it, the C of a v0.5 program is byte for byte what v0.5 emitted.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L /* open and fstat, for modules */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* O_NOFOLLOW alongside _POSIX_C_SOURCE on Darwin */
#endif
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef OKLANG_OPTIMIZE
#define OKLANG_OPTIMIZE 0
#endif

#define MAX_SRC (1 << 20) /* source bytes */
#define MAX_NAME 63       /* bytes in a name */
#define MAX_TEXT 1024     /* bytes in a Text literal */
#define MAX_PARAMS 32
#define MAX_FNS 256       /* functions in a file */
#define MAX_RECORDS 256   /* records in a file */
#define MAX_MODULES 64    /* files in a program */
#define MAX_ALL_FNS 1024  /* functions in a program */
#define MAX_ALL_RECORDS 1024
#define MAX_FIELDS 64     /* fields in a record */
#define MAX_DEPTH 100     /* nesting of blocks and expressions */
#define MAX_SYMS 1024     /* names visible at once */
#define MAX_ARGS 4        /* arguments of a built-in function */
#define INT_RANGE_MSG "Int literal is out of range (the largest Int is 9223372036854775807)"

/* ---------- diagnostics ---------- */

static const char *g_path;

static _Noreturn void fail(int line, int col, const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "%s:%d:%d: error: ", g_path, line, col);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

static _Noreturn void fail_file(const char *msg) {
    fprintf(stderr, "%s: error: %s\n", g_path, msg);
    exit(1);
}

static void *alloc(size_t n) {
    void *p = calloc(1, n);
    if (!p) fail_file("out of memory");
    return p;
}

/* ---------- lexer ---------- */

typedef enum {
    T_EOF, T_NAME, T_INT, T_TEXT,
    T_FN, T_LET, T_IF, T_THEN, T_ELSE, T_RETURN, T_TRUE, T_FALSE, T_AND, T_OR, T_NOT,
    T_KINT, T_KTEXT, T_KBOOL, /* T_FN..T_KBOOL are the reserved words */
    T_LPAREN, T_RPAREN, T_LBRACE, T_RBRACE, T_COMMA, T_COLON, T_SEMI, T_ARROW,
    T_ASSIGN, T_EQ, T_NE, T_LT, T_LE, T_GT, T_GE, /* T_EQ..T_GE compare */
    T_PLUS, T_MINUS, T_STAR, T_SLASH, T_PERCENT,
    T_LBRACKET, T_RBRACKET, T_DOTDOT, /* v0.3 */
    T_DOT /* v0.6 */
} Tok;

static const char *const tok_text[] = {
    "end of file", "name", "Int literal", "Text literal",
    "fn", "let", "if", "then", "else", "return", "true", "false", "and", "or", "not",
    "Int", "Text", "Bool",
    "(", ")", "{", "}", ",", ":", ";", "->",
    "=", "==", "!=", "<", "<=", ">", ">=",
    "+", "-", "*", "/", "%",
    "[", "]", "..", "."
};

typedef struct {
    Tok kind;
    int line, col;
    const char *s; /* source slice; for T_TEXT the decoded bytes */
    size_t len;
    uint64_t num;  /* T_INT magnitude, at most 2^63 */
} Token;

static const unsigned char *src;
static size_t src_len, pos;
static int line = 1, col = 1;
static Token tok;
static bool v1; /* v0.1 rules: nothing from later versions, 'then' is a name */

static bool is_digit(unsigned char c) { return c >= '0' && c <= '9'; }
static bool is_word(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || is_digit(c);
}
static bool is_reserved(Tok k) { return k >= T_FN && k <= T_KBOOL; }
static bool is_compare(Tok k) { return k >= T_EQ && k <= T_GE; }
static bool is_arith(Tok k) { return k >= T_PLUS && k <= T_PERCENT; }
static bool is_name(const Token *t, const char *s) {
    return t->kind == T_NAME && t->len == strlen(s) && memcmp(t->s, s, t->len) == 0;
}

static const char *describe(void) {
    static char buf[160];
    switch (tok.kind) {
    case T_EOF: return "end of file";
    case T_TEXT: return "a Text literal";
    case T_ASSIGN:
        return v1 ? "'=' (there is no assignment; '==' compares)"
                  : "'=' (an assignment is a statement of its own; '==' compares)";
    case T_NAME: case T_INT:
        snprintf(buf, sizeof buf, "'%.*s'", (int)(tok.len > 80 ? 80 : tok.len), tok.s);
        return buf;
    default:
        snprintf(buf, sizeof buf, "'%s'", tok_text[tok.kind]);
        return buf;
    }
}

static void lex_text(size_t start) {
    char *buf = alloc(MAX_TEXT + 1);
    size_t n = 0;
    pos++;
    for (;;) {
        int at = tok.col + (int)(pos - start);
        if (pos >= src_len || src[pos] == '\n' || src[pos] == '\r')
            fail(tok.line, tok.col, "unterminated Text literal (it must close with '\"' on the same line)");
        unsigned char c = src[pos++];
        if (c == '"') break;
        if (c < 0x20 || c == 0x7f)
            fail(tok.line, at, "control character (byte 0x%02X) in Text literal; use an escape such as \\t", c);
        if (c == '\\') {
            unsigned char e = pos < src_len ? src[pos] : 0;
            if (e == '"' || e == '\\') c = e;
            else if (e == 'n') c = '\n';
            else if (e == 't') c = '\t';
            else fail(tok.line, at, "unknown escape in Text literal (allowed: \\\" \\\\ \\n \\t)");
            pos++;
        }
        if (n == MAX_TEXT) fail(tok.line, tok.col, "Text literal is longer than %d bytes", MAX_TEXT);
        buf[n++] = (char)c;
    }
    tok.kind = T_TEXT;
    tok.s = buf;
    tok.len = n;
}

static Tok lex_punct(unsigned char c) {
    unsigned char d = pos + 1 < src_len ? src[pos + 1] : 0;
    pos++;
    switch (c) {
    case '(': return T_LPAREN;
    case ')': return T_RPAREN;
    case '{': return T_LBRACE;
    case '}': return T_RBRACE;
    case ',': return T_COMMA;
    case ':': return T_COLON;
    case ';': return T_SEMI;
    case '+': return T_PLUS;
    case '*': return T_STAR;
    case '%': return T_PERCENT;
    case '[': if (!v1) return T_LBRACKET; break;
    case ']': if (!v1) return T_RBRACKET; break;
    case '.': if (v1) break; if (d == '.') { pos++; return T_DOTDOT; } return T_DOT;
    case '-': if (d == '>') { pos++; return T_ARROW; } return T_MINUS;
    case '=': if (d == '=') { pos++; return T_EQ; } return T_ASSIGN;
    case '<': if (d == '=') { pos++; return T_LE; } return T_LT;
    case '>': if (d == '=') { pos++; return T_GE; } return T_GT;
    case '!': if (d == '=') { pos++; return T_NE; } fail(line, col, "unexpected '!'; use 'not'");
    case '/': if (d == '*') fail(line, col, "block comments are not supported; use //"); return T_SLASH;
    case '&': fail(line, col, "unexpected '&'; use 'and'");
    case '|': fail(line, col, "unexpected '|'; use 'or'");
    case '\'': fail(line, col, "unexpected \"'\"; Text literals use double quotes");
    default: break;
    }
    if (c >= 0x80) fail(line, col, "non-ASCII character outside a Text literal or comment");
    if (c < 0x20 || c == 0x7f) fail(line, col, "invalid control character (byte 0x%02X)", c);
    fail(line, col, "unexpected character '%c'", c);
}

static void next(void) {
    for (;;) { /* whitespace and // comments */
        if (pos >= src_len) break;
        unsigned char c = src[pos];
        if (c == '\n') { pos++; line++; col = 1; }
        else if (c == ' ' || c == '\t' || c == '\r') { pos++; col++; }
        else if (c == '/' && pos + 1 < src_len && src[pos + 1] == '/') {
            for (; pos < src_len && src[pos] != '\n'; pos++, col++)
                if (src[pos] == 0) fail(line, col, "invalid control character (byte 0x00)");
        } else break;
    }
    size_t start = pos;
    tok = (Token){ T_EOF, line, col, (const char *)src + pos, 0, 0 };
    if (pos >= src_len) return;
    unsigned char c = src[pos];
    if (is_word(c) && !is_digit(c)) {
        while (pos < src_len && is_word(src[pos])) pos++;
        tok.len = pos - start;
        tok.kind = T_NAME;
        for (int k = T_FN; k <= T_KBOOL; k++)
            if (!(v1 && k == T_THEN) && strlen(tok_text[k]) == tok.len && memcmp(tok_text[k], tok.s, tok.len) == 0) tok.kind = (Tok)k;
        if (tok.kind == T_NAME && tok.len > MAX_NAME)
            fail(line, col, "name is longer than %d characters", MAX_NAME);
    } else if (is_digit(c)) {
        uint64_t v = 0;
        bool big = false;
        for (; pos < src_len && is_digit(src[pos]); pos++) {
            unsigned d = (unsigned)(src[pos] - '0');
            if (v > (UINT64_MAX - d) / 10) big = true;
            else v = v * 10 + d;
        }
        int at = col + (int)(pos - start);
        if (pos < src_len && src[pos] == '.' && pos + 1 < src_len && is_digit(src[pos + 1]))
            fail(line, at, "Int literals have no decimal point; there are no fractional numbers");
        if (pos < src_len && is_word(src[pos]))
            fail(line, at, "unexpected '%c' in Int literal (decimal digits only)", src[pos]);
        if (big || v > (uint64_t)INT64_MAX + 1) fail(line, col, INT_RANGE_MSG);
        tok.kind = T_INT;
        tok.num = v;
        tok.len = pos - start;
    } else if (c == '"') {
        lex_text(start);
    } else {
        tok.kind = lex_punct(c);
        tok.len = pos - start;
    }
    col += (int)(pos - start); /* every token is on one line */
}

/* ---------- syntax tree ---------- */

/* Bytes, Samples and File are borrowed: only a parameter can have such a type,
 * and only indexing and calls accept it. So is Host, which only calls accept. The
 * type of records[i] is TY_RECORD + i. */
typedef enum {
    TY_INT, TY_TEXT, TY_BOOL, TY_BYTES, TY_SAMPLES, TY_FILE, TY_HOST, TY_RECORD, TY_END = TY_RECORD + MAX_ALL_RECORDS
} Type;

static bool is_scalar(Type t) { return t <= TY_BOOL; }
static bool is_buffer(Type t) { return t == TY_BYTES || t == TY_SAMPLES; }
static bool is_record(Type t) { return t >= TY_RECORD; }
static bool is_borrowed(Type t) { return !is_scalar(t) && !is_record(t); }

/* A record is a flat value that never changes. */
typedef struct {
    Token name;
    Token fields[MAX_FIELDS];
    Type types[MAX_FIELDS]; /* TY_INT or TY_BOOL */
    int nfields;
    const char *type_name; /* NAME */
    const char *c_type;    /* ok_rec_NAME and a space */
    const char *usage;     /* NAME { FIELD: TYPE, ... } */
    uint64_t shape;        /* hash of the usage */
    int module;            /* where it is declared */
} Record;

static Record records[MAX_ALL_RECORDS];
static int nrecords;

static const char *type_name(Type t) {
    static const char *const names[] = { "Int", "Text", "Bool", "Bytes", "Samples", "File", "Host" };
    return is_record(t) ? records[t - TY_RECORD].type_name : names[t];
}

typedef enum { B_LEN, B_READ_AT, B_WRITE_AT, B_SYNC, B_ADD_FITS, B_MIN, B_CLAMP, NBUILTINS } Builtin;
static const struct {
    const char *name, *usage;
    Type result;
    int nargs;
    Type args[MAX_ARGS]; /* len takes any buffer */
} builtins[NBUILTINS] = {
    { "len", "len(buffer)", TY_INT, 1, { TY_BYTES } },
    { "read_at", "read_at(file, bytes, offset, count)", TY_INT, 4, { TY_FILE, TY_BYTES, TY_INT, TY_INT } },
    { "write_at", "write_at(file, bytes, offset, count)", TY_INT, 4, { TY_FILE, TY_BYTES, TY_INT, TY_INT } },
    { "sync", "sync(file)", TY_INT, 1, { TY_FILE } },
    { "add_fits", "add_fits(x, y)", TY_BOOL, 2, { TY_INT, TY_INT } },
    { "min", "min(a, b)", TY_INT, 2, { TY_INT, TY_INT } },
    { "clamp", "clamp(x, lo, hi)", TY_INT, 3, { TY_INT, TY_INT, TY_INT } },
};

/* The elements of a buffer, by buffer type. */
static const struct { const char *c, *suffix; int lo, hi; } elem[] = {
    [TY_BYTES] = { "uint8_t", "u8", 0, 255 }, [TY_SAMPLES] = { "int16_t", "i16", -32768, 32767 }
};

/* E_CALL calls a built-in function, E_FN_CALL a function of the file. E_FIELD
 * is NAME.FIELD and E_RECORD a record literal. */
typedef enum {
    E_INT, E_TEXT, E_BOOL, E_VAR, E_NEG, E_NOT, E_BIN, E_IF, E_INDEX, E_CALL, E_FN_CALL, E_FIELD, E_RECORD
} EKind;

typedef struct Expr {
    EKind kind;
    Tok op;             /* E_BIN */
    Type type;          /* set by the checker */
    int line, col;      /* where the expression starts */
    int oline, ocol;    /* where its operator is (E_NEG, E_NOT, E_BIN) */
    int depth;          /* height of the tree below this node */
    int64_t ival;       /* E_INT value, E_BOOL 0/1 */
    const char *s;      /* E_TEXT bytes, E_VAR name, E_INDEX buffer name, E_FIELD name of the record value */
    size_t len;
    struct Expr *a, *b, *c; /* E_IF: condition, then, else; E_INDEX: index in a */
    Type buf;           /* E_INDEX: type of the buffer, set by the checker */
    Builtin fn;         /* E_CALL */
    const struct Fn *callee; /* E_FN_CALL */
    const Record *record; /* E_RECORD */
    Token field;        /* E_FIELD */
    struct Expr **args; /* E_CALL, E_FN_CALL; E_RECORD: one per field */
    int nargs;
    int64_t lo, hi;     /* Int: every value this expression can give is in lo..hi */
    bool safe;          /* Int: the ranges of the operands prove that the operation itself cannot trap */
    int proven;         /* the last loop preflight whose success proves the same (or that the index is valid) */
    bool is_var;        /* E_VAR: the name of a 'var' */
    struct Stmt *let;   /* E_VAR: its 'let', if any */
} Expr;

typedef enum { S_LET, S_IF, S_RETURN, S_VAR, S_ASSIGN, S_STORE, S_FOR, S_WHILE } SKind;

typedef struct Stmt {
    SKind kind;
    int line, col;
    const char *name;   /* defined name, or the target of S_ASSIGN and S_STORE */
    size_t len;
    int nline, ncol;    /* where the name is */
    bool has_type;      /* S_LET, S_VAR: annotated */
    Type type;          /* the annotation; S_STORE: type of the buffer */
    Expr *e;            /* value, condition or result; S_STORE index; S_FOR start */
    Expr *e2;           /* S_STORE value; S_FOR end */
    Expr *e3;           /* S_FOR step, or NULL */
    int64_t lo, hi;     /* S_FOR: range of the loop index */
    bool never;         /* S_FOR: the ranges prove that the body never runs */
    int proven;         /* S_STORE: like Expr.proven, for the index */
    bool indexes;       /* S_LET: an index or the bound of a loop depends on it */
    struct Stmt *prev;  /* S_LET: the one before it in the source */
    struct Stmt *then_body, *else_body; /* S_IF, S_FOR, S_WHILE; else-if is a one-statement body */
    bool has_else;
    struct Stmt *next;
} Stmt;

typedef enum { K_PARAM, K_LET, K_VAR, K_INDEX } SymKind;

typedef struct {
    const char *name;
    size_t len;
    Type type;
    int line, col;
    SymKind kind;
    int64_t lo, hi;     /* Int: range of its values */
    Stmt *let;          /* K_LET */
} Sym;

typedef struct Fn {
    Token name;
    Sym params[MAX_PARAMS];
    int nparams;
    const char *usage;  /* NAME(PARAM: TYPE, ...) */
    Type ret;
    int64_t lo, hi;     /* Int: every result is in lo..hi; set by the checker */
    Stmt *body;
    int end_line, end_col; /* the closing brace */
    size_t code, code_len; /* where the emitter has put the C of the body */
    bool host;          /* defined by the C program: there is no body */
    int module;         /* where it is */
} Fn;

static Fn fns[MAX_ALL_FNS]; /* in source order, modules first */
static int nfns;        /* how many are complete; only these can be called */
static Fn *fn = fns;    /* the current one; after the checker, the last one of the given file */

/* A file of the program. The given one is modules[0]. */
typedef struct {
    const char *name;   /* NAME, for the file NAME.ok */
    const char *path;
    int uses[MAX_MODULES], nuses; /* the modules that it names, and no others, are visible in it */
    int nfns, nrecords;
    bool loaded;        /* false while it, or a module that it uses, is parsed */
} Module;

static Module modules[MAX_MODULES];
static int nmodules;
static int module;      /* the current one */

static bool is_visible(int m) {
    for (int i = 0; i < modules[module].nuses; i++)
        if (modules[module].uses[i] == m) return true;
    return m == module;
}

/* ---------- parser ---------- */

static int depth;

static void enter(void) {
    if (++depth > MAX_DEPTH) fail(tok.line, tok.col, "nesting is deeper than %d levels", MAX_DEPTH);
}

static void expect(Tok k, const char *what) {
    if (tok.kind != k) fail(tok.line, tok.col, "expected %s but found %s", what, describe());
    next();
}

static Token expect_name(const char *what) {
    if (is_reserved(tok.kind))
        fail(tok.line, tok.col, "expected %s, but '%s' is a reserved word", what, tok_text[tok.kind]);
    if (tok.kind != T_NAME) fail(tok.line, tok.col, "expected %s but found %s", what, describe());
    Token t = tok;
    next();
    return t;
}

static bool same_name(const Token *a, const Token *b) { return a->len == b->len && memcmp(a->s, b->s, a->len) == 0; }

/* A record of any module: their names are unique in a program. */
static const Record *find_any_record(const Token *name) {
    for (const Record *r = records; r < records + nrecords; r++)
        if (same_name(&r->name, name)) return r;
    return NULL;
}

static const Record *find_record(const Token *name) {
    const Record *r = find_any_record(name);
    return r && is_visible(r->module) ? r : NULL;
}

/* Explains why a name that exists cannot be used here. */
static void fail_if_hidden(const char *what, const Token *name, int m) {
    if (!is_visible(m))
        fail(name->line, name->col, "%s '%.*s' is in module '%s'; to name it here, add: use %s;", what, (int)name->len, name->s,
             modules[m].name, modules[m].name);
}

static int find_field(const Record *r, const Token *name) {
    int i = 0;
    while (i < r->nfields && !same_name(&r->fields[i], name)) i++;
    return i;
}

/* The name of a new parameter, variable or loop index. It cannot be that of a
 * record, so that NAME { always starts a literal if NAME is a record. */
static Token expect_new_name(const char *what) {
    Token t = expect_name(what);
    if (find_record(&t))
        fail(t.line, t.col, "'%.*s' is a record; parameters, variables and loop indexes need other names", (int)t.len, t.s);
    return t;
}

static bool host_type; /* whether the program has a parameter of the built-in type Host */

static Type parse_type(bool param) {
    Type t = TY_INT;
    if (tok.kind == T_KTEXT) t = TY_TEXT;
    else if (tok.kind == T_KBOOL) t = TY_BOOL;
    else if (tok.kind != T_KINT) {
        const Record *r = tok.kind == T_NAME ? find_any_record(&tok) : NULL; /* also one named Host, as in v0.6 */
        for (t = TY_BYTES; t <= TY_HOST && !is_name(&tok, type_name(t)); t++) {}
        if (r) fail_if_hidden("record", &tok, r->module);
        if (r) t = (Type)(TY_RECORD + (r - records));
        else if (v1 || t > TY_HOST)
            fail(tok.line, tok.col, "expected a type (%s) but found %s%s",
                 v1 ? "Int, Text or Bool" : param ? "Int, Text, Bool, Bytes, Samples, File or a record declared above"
                                                  : "Int, Text, Bool or a record declared above", describe(),
                 !v1 && param ? "; a context of the C program is a Host" : "");
        else if (!param)
            fail(tok.line, tok.col, "only a parameter can have type %s; use Int, Text, Bool or a record here", type_name(t));
        if (t == TY_HOST) host_type = true;
    }
    next();
    return t;
}

static Expr *new_expr(EKind kind, int l, int c) {
    Expr *e = alloc(sizeof *e);
    e->kind = kind;
    e->line = l;
    e->col = c;
    e->lo = INT64_MIN;
    e->hi = INT64_MAX;
    return e;
}

static Expr *unary(EKind kind, int l, int c, Expr *a) {
    Expr *e = new_expr(kind, l, c);
    e->oline = l;
    e->ocol = c;
    e->a = a;
    e->depth = a->depth + 1;
    return e;
}

static Expr *binary(Tok op, int l, int c, Expr *a, Expr *b) {
    Expr *e = new_expr(E_BIN, a->line, a->col);
    e->op = op;
    e->oline = l;
    e->ocol = c;
    e->a = a;
    e->b = b;
    e->depth = 1 + (a->depth > b->depth ? a->depth : b->depth);
    if (e->depth > MAX_DEPTH)
        fail(l, c, "expression nests more than %d operations; split it with 'let'", MAX_DEPTH);
    return e;
}

static Expr *conditional(int l, int c, Expr *cond, Expr *a, Expr *b) {
    Expr *e = new_expr(E_IF, l, c);
    e->a = cond;
    e->b = a;
    e->c = b;
    e->depth = 1 + (a->depth > b->depth ? a->depth : b->depth);
    if (cond->depth >= e->depth) e->depth = cond->depth + 1;
    return e; /* its nesting is bounded by enter() in parse_expr */
}

static Expr *parse_expr(void);

/* "[" expr "]"; the current token is the "[" */
static Expr *parse_subscript(void) {
    enter();
    next();
    Expr *e = parse_expr();
    expect(T_RBRACKET, "']'");
    depth--;
    return e;
}

static int find_builtin(const Token *name) {
    int f = 0;
    while (f < NBUILTINS && !is_name(name, builtins[f].name)) f++;
    return f;
}

/* A function of any module: their names are unique in a program. */
static const Fn *find_fn(const Token *name) {
    for (const Fn *f = fns; f < fns + nfns; f++)
        if (f->name.len == name->len && memcmp(f->name.s, name->s, name->len) == 0) return f;
    return NULL;
}

/* The current token is the "(" after the function name. */
static Expr *parse_call(Token name) {
    const int f = find_builtin(&name);
    const Fn *callee = f == NBUILTINS ? find_fn(&name) : NULL;
    const int len = (int)name.len;
    if (v1) fail(tok.line, tok.col, "function calls are not supported");
    if (f == NBUILTINS && !callee) {
        if (fn->name.len == name.len && memcmp(fn->name.s, name.s, name.len) == 0)
            fail(tok.line, tok.col, "function '%.*s' cannot call itself; there is no recursion", len, name.s);
        fail(tok.line, tok.col, "unknown function '%.*s'; only len, read_at, write_at, sync, add_fits, min, clamp "
                                "and functions defined earlier in this file can be called%s", len, name.s,
             modules[module].nuses ? ", or in a module that it uses" : "");
    }
    if (callee) fail_if_hidden("function", &name, callee->module);
    const int nargs = callee ? callee->nparams : builtins[f].nargs;
    const char *usage = callee ? callee->usage : builtins[f].usage;
    Expr *e = new_expr(callee ? E_FN_CALL : E_CALL, name.line, name.col);
    e->fn = (Builtin)f;
    e->callee = callee;
    e->args = alloc((size_t)(nargs + 1) * sizeof *e->args);
    enter();
    next();
    while (tok.kind != T_RPAREN) {
        if (e->nargs > 0) expect(T_COMMA, "',' or ')'");
        if (e->nargs == nargs) fail(tok.line, tok.col, "too many arguments; the call is %s", usage);
        Expr *arg = e->args[e->nargs++] = parse_expr();
        if (arg->depth >= e->depth) e->depth = arg->depth + 1;
    }
    if (e->nargs < nargs) fail(tok.line, tok.col, "too few arguments; the call is %s", usage);
    next();
    depth--;
    return e;
}

/* The rest of a record literal. The current token is the "{" after the name. */
static Expr *parse_literal(Token name, const Record *r) {
    Expr *e = new_expr(E_RECORD, name.line, name.col);
    e->record = r;
    e->args = alloc((size_t)r->nfields * sizeof *e->args);
    enter();
    next();
    for (; e->nargs < r->nfields; e->nargs++) {
        const Token *want = &r->fields[e->nargs];
        if (tok.kind == T_RBRACE)
            fail(tok.line, tok.col, "field '%.*s' is missing; a literal gives every field: %s", (int)want->len, want->s, r->usage);
        if (e->nargs > 0) expect(T_COMMA, "',' and the next field");
        const Token got = expect_name("a field name");
        if (find_field(r, &got) == r->nfields)
            fail(got.line, got.col, "there is no field '%.*s' in %s", (int)got.len, got.s, r->usage);
        if (!same_name(&got, want))
            fail(got.line, got.col, "expected field '%.*s' but found '%.*s'; a literal gives every field once, in this order: %s",
                 (int)want->len, want->s, (int)got.len, got.s, r->usage);
        expect(T_COLON, "':' and a value after the field name");
        Expr *value = e->args[e->nargs] = parse_expr();
        if (value->depth >= e->depth) e->depth = value->depth + 1;
    }
    if (tok.kind == T_COMMA) fail(tok.line, tok.col, "there are no more fields; the record is %s", r->usage);
    expect(T_RBRACE, "'}'");
    depth--;
    return e;
}

/* Whether the current "{" is followed by NAME ":", as in a record literal but
 * never in a block. */
static bool at_literal(void) {
    const Token t = tok;
    const size_t p = pos;
    const int l = line, c = col;
    next();
    bool found = tok.kind == T_NAME;
    if (found) next();
    found = found && tok.kind == T_COLON;
    tok = t;
    pos = p;
    line = l;
    col = c;
    return found;
}

static Expr *parse_operand(void) {
    Expr *e;
    Token name;
    int l = tok.line, c = tok.col;
    switch (tok.kind) {
    case T_INT:
        if (tok.num > (uint64_t)INT64_MAX) fail(l, c, INT_RANGE_MSG);
        e = new_expr(E_INT, l, c);
        e->ival = (int64_t)tok.num;
        break;
    case T_TEXT:
        e = new_expr(E_TEXT, l, c);
        e->s = tok.s;
        e->len = tok.len;
        break;
    case T_TRUE: case T_FALSE:
        e = new_expr(E_BOOL, l, c);
        e->ival = tok.kind == T_TRUE;
        break;
    case T_NAME:
        name = tok;
        next();
        if (tok.kind == T_LPAREN) return parse_call(name);
        if (tok.kind == T_LBRACE && !v1) {
            const Record *r = find_record(&name);
            if (r) return parse_literal(name, r);
            const bool literal = at_literal();
            r = find_any_record(&name);
            if (literal && r) fail_if_hidden("record", &name, r->module);
            if (literal) fail(l, c, "unknown record '%.*s'; it must be declared above", (int)name.len, name.s);
        }
        e = new_expr(tok.kind == T_LBRACKET ? E_INDEX : tok.kind == T_DOT ? E_FIELD : E_VAR, l, c);
        e->s = name.s;
        e->len = name.len;
        if (e->kind == E_FIELD) {
            next();
            e->field = expect_name("a field name after '.'");
        }
        if (e->kind == E_INDEX) {
            e->a = parse_subscript();
            e->depth = e->a->depth + 1;
        }
        return e;
    case T_LPAREN:
        enter();
        next();
        e = parse_expr();
        expect(T_RPAREN, "')'");
        depth--;
        return e;
    case T_NOT:
        fail(l, c, "'not' needs parentheses here; write (not ...)");
    default:
        if (tok.kind == T_IF && !v1)
            fail(l, c, "a conditional expression needs parentheses here; write (if ... then ... else ...)");
        fail(l, c, "expected an expression but found %s", describe());
    }
    next();
    return e;
}

static Expr *parse_primary(void) {
    Expr *e = parse_operand();
    if (tok.kind == T_DOT)
        fail(tok.line, tok.col, e->kind == E_FIELD ? "a field is an Int or a Bool; it has no fields of its own"
                                                   : "a field can only be read from a name; give the value one with 'let' first");
    return e;
}

static Expr *parse_unary(void) {
    if (tok.kind != T_MINUS) return parse_primary();
    int l = tok.line, c = tok.col;
    next();
    if (tok.kind == T_INT) { /* fold, so that -9223372036854775808 can be written */
        Expr *e = new_expr(E_INT, l, c);
        e->ival = tok.num > (uint64_t)INT64_MAX ? INT64_MIN : -(int64_t)tok.num;
        next();
        return e;
    }
    enter();
    Expr *a = parse_unary();
    depth--;
    return unary(E_NEG, l, c, a);
}

static Expr *parse_mul(void) {
    Expr *a = parse_unary();
    while (tok.kind == T_STAR || tok.kind == T_SLASH || tok.kind == T_PERCENT) {
        Token op = tok;
        next();
        a = binary(op.kind, op.line, op.col, a, parse_unary());
    }
    return a;
}

static Expr *parse_add(void) {
    Expr *a = parse_mul();
    while (tok.kind == T_PLUS || tok.kind == T_MINUS) {
        Token op = tok;
        next();
        a = binary(op.kind, op.line, op.col, a, parse_mul());
    }
    return a;
}

static Expr *parse_compare(void) {
    Expr *a = parse_add();
    if (is_compare(tok.kind)) {
        Token op = tok;
        next();
        a = binary(op.kind, op.line, op.col, a, parse_add());
        if (is_compare(tok.kind))
            fail(tok.line, tok.col, "comparisons cannot be chained; combine them with 'and' or use parentheses");
    }
    return a;
}

static Expr *parse_not(void) {
    if (tok.kind != T_NOT) return parse_compare();
    int l = tok.line, c = tok.col;
    next();
    enter();
    Expr *a = parse_not();
    depth--;
    return unary(E_NOT, l, c, a);
}

static Expr *parse_and(void) {
    Expr *a = parse_not();
    while (tok.kind == T_AND) {
        Token op = tok;
        next();
        a = binary(op.kind, op.line, op.col, a, parse_not());
    }
    return a;
}

static Expr *parse_or(void) {
    Expr *a = parse_and();
    while (tok.kind == T_OR) {
        Token op = tok;
        next();
        a = binary(op.kind, op.line, op.col, a, parse_and());
    }
    return a;
}

/* expr := "if" expr "then" expr "else" expr | or-expression */
static Expr *parse_expr(void) {
    if (tok.kind != T_IF || v1) return parse_or();
    int l = tok.line, c = tok.col;
    next();
    enter();
    Expr *cond = parse_expr();
    expect(T_THEN, "'then'");
    Expr *a = parse_expr();
    expect(T_ELSE, "'else' (a conditional expression needs both branches)");
    Expr *b = parse_expr();
    depth--;
    return conditional(l, c, cond, a, b);
}

static Stmt *parse_block(void);

static Stmt *stmt_at(SKind kind, Token start) {
    Stmt *s = alloc(sizeof *s);
    s->kind = kind;
    s->line = start.line;
    s->col = start.col;
    return s;
}

static Stmt *new_stmt(SKind kind) {
    Stmt *s = stmt_at(kind, tok);
    next(); /* the keyword */
    return s;
}

static void set_name(Stmt *s, Token name) {
    s->name = name.s;
    s->len = name.len;
    s->nline = name.line;
    s->ncol = name.col;
}

/* The rest of a let or var statement, from the name on. */
static Stmt *parse_binding(Stmt *s, const char *what) {
    set_name(s, expect_new_name(what));
    if (tok.kind == T_COLON) {
        next();
        s->has_type = true;
        s->type = parse_type(false);
    }
    expect(T_ASSIGN, "'='");
    s->e = parse_expr();
    expect(T_SEMI, "';'");
    return s;
}

static Stmt *parse_if(void) {
    Stmt *s = new_stmt(S_IF);
    s->e = parse_expr();
    if (tok.kind == T_THEN)
        fail(tok.line, tok.col, "an 'if' statement uses braces: if cond { ... }; 'then' is only for conditional "
                                "expressions such as: let v = if cond then a else b;");
    s->then_body = parse_block();
    if (tok.kind == T_ELSE) {
        next();
        s->has_else = true;
        if (tok.kind == T_IF) { /* an else-if chain nests one level per arm */
            enter();
            s->else_body = parse_if();
            depth--;
        } else {
            s->else_body = parse_block();
        }
    }
    return s;
}

/* The rest of a loop after "for": NAME "in" expr ".." expr [ "step" expr ] block */
static Stmt *parse_for(Stmt *s) {
    set_name(s, expect_new_name("a name after 'for'"));
    if (!is_name(&tok, "in"))
        fail(tok.line, tok.col, "expected 'in' but found %s; a loop is: for i in 0..n { ... }", describe());
    next();
    s->e = parse_expr();
    if (tok.kind != T_DOTDOT)
        fail(tok.line, tok.col, "expected '..' but found %s; a loop is: for i in 0..n { ... }", describe());
    next();
    s->e2 = parse_expr();
    if (is_name(&tok, "step")) { /* no expression goes on with a name, so 'step' stays usable as one */
        next();
        s->e3 = parse_expr();
    }
    s->then_body = parse_block();
    return s;
}

/* The rest of a loop after "while": expr block. It can go on for ever, so it is
 * only for functions that get a Host: those can wait, and ask when to stop. */
static Stmt *parse_while(Stmt *s) {
    int i = 0;
    while (i < fn->nparams && fn->params[i].type != TY_HOST) i++;
    if (i == fn->nparams)
        fail(s->line, s->col, "there is no 'while'; a loop is: for i in 0..n { ... } "
                              "(only a function with a Host parameter can use 'while')");
    s->e = parse_expr();
    s->then_body = parse_block();
    return s;
}

/* Statements that start with a name: var, for, while and both kinds of assignment. */
static Stmt *parse_name_stmt(void) {
    Token name = tok;
    Stmt *s;
    next();
    if (tok.kind == T_ASSIGN || tok.kind == T_LBRACKET) {
        s = stmt_at(tok.kind == T_ASSIGN ? S_ASSIGN : S_STORE, name);
        set_name(s, name);
        if (s->kind == S_STORE) s->e = parse_subscript();
        expect(T_ASSIGN, "'='");
        *(s->kind == S_STORE ? &s->e2 : &s->e) = parse_expr();
        expect(T_SEMI, "';'");
        return s;
    }
    if (is_name(&name, "var")) return parse_binding(stmt_at(S_VAR, name), "a name after 'var'");
    if (is_name(&name, "for")) return parse_for(stmt_at(S_FOR, name));
    if (tok.kind == T_DOT)
        fail(name.line, name.col, "a record never changes, so its fields cannot be assigned; make a new one with 'let'");
    if (is_name(&name, "while")) return parse_while(stmt_at(S_WHILE, name));
    if (tok.kind == T_LPAREN)
        fail(name.line, name.col, "a call is not a statement; use its result, for example: let result = %.*s(...);",
             (int)name.len, name.s);
    if (is_arith(tok.kind) && pos < src_len && src[pos] == '=')
        fail(tok.line, tok.col, "there is no '%s='; write: %.*s = %.*s %s ...;", tok_text[tok.kind],
             (int)name.len, name.s, (int)name.len, name.s, tok_text[tok.kind]);
    fail(name.line, name.col, "expected 'let', 'var', 'if', 'for', 'return' or an assignment");
}

static Stmt *parse_stmt(void) {
    Stmt *s;
    switch (tok.kind) {
    case T_LET:
        return parse_binding(new_stmt(S_LET), "a name after 'let'");
    case T_RETURN:
        s = new_stmt(S_RETURN);
        if (tok.kind == T_SEMI) fail(tok.line, tok.col, "'return' needs a value");
        s->e = parse_expr();
        expect(T_SEMI, "';'");
        return s;
    case T_IF:
        return parse_if();
    case T_NAME:
        if (v1)
            fail(tok.line, tok.col, "expected 'let', 'if' or 'return'; there is no assignment and no expression statement");
        return parse_name_stmt();
    case T_SEMI:
        fail(tok.line, tok.col, "unexpected ';' (no ';' after '}' and no empty statements)");
    case T_FN:
        fail(tok.line, tok.col, v1 ? "only one function per file; functions cannot be nested"
                                   : "functions cannot be nested; close the one before with '}' first");
    case T_EOF:
        fail(tok.line, tok.col, "expected '}' but found end of file");
    default:
        fail(tok.line, tok.col, "expected %s or '}' but found %s",
             v1 ? "'let', 'if', 'return'" : "'let', 'var', 'if', 'for', 'return', an assignment", describe());
    }
}

static Stmt *parse_block(void) {
    Stmt *head = NULL, **tail = &head;
    expect(T_LBRACE, "'{'");
    enter();
    while (tok.kind != T_RBRACE) {
        *tail = parse_stmt();
        tail = &(*tail)->next;
    }
    fn->end_line = tok.line; /* the outermost block closes last */
    fn->end_col = tok.col;
    next();
    depth--;
    return head;
}

/* The name of a function in a program with several. A program with only one can
 * use the name of a built-in function, as it always could. */
static void check_fn_name(const Token *name, int m) {
    if (find_builtin(name) == NBUILTINS) return;
    g_path = modules[m].path;
    fail(name->line, name->col, "'%.*s' is a built-in function; in a %s with several functions, none can have its name",
         (int)name->len, name->s, nmodules > 1 ? "program" : "file");
}

/* what is "function" or "record"; how is what the old one is. */
static _Noreturn void fail_duplicate(const char *what, const char *how, const Token *name, const Token *old, int m) {
    if (m == module)
        fail(name->line, name->col, "%s '%.*s' is already %s at line %d, column %d", what, (int)name->len, name->s, how,
             old->line, old->col);
    fail(name->line, name->col, "%s '%.*s' is already %s in module '%s' (%s:%d:%d); the names of %ss are unique in a program",
         what, (int)name->len, name->s, how, modules[m].name, modules[m].path, old->line, old->col, what);
}

static const char *make_usage(const Fn *f) {
    const size_t cap = (size_t)(f->nparams + 1) * (2 * MAX_NAME + 16); /* a name and a type each */
    char *s = alloc(cap);
    int n = snprintf(s, cap, "%.*s(", (int)f->name.len, f->name.s);
    for (int i = 0; i < f->nparams; i++)
        n += snprintf(s + n, cap - (size_t)n, "%s%.*s: %s", i ? ", " : "", (int)f->params[i].len, f->params[i].name,
                      type_name(f->params[i].type));
    snprintf(s + n, cap - (size_t)n, ")");
    return s;
}

/* FNV-1a, continued from h. */
static uint64_t hash(uint64_t h, const char *s) {
    for (; *s; s++) h = (h ^ (unsigned char)*s) * UINT64_C(0x100000001b3);
    return h;
}
#define HASH_START UINT64_C(0xcbf29ce484222325)

static void name_record(Record *r) {
    const size_t cap = (size_t)(r->nfields + 1) * (MAX_NAME + 16);
    char *name = alloc(MAX_NAME + 1), *c = alloc(MAX_NAME + 16), *s = alloc(cap);
    snprintf(name, MAX_NAME + 1, "%.*s", (int)r->name.len, r->name.s);
    snprintf(c, MAX_NAME + 16, "ok_rec_%s ", name);
    int n = snprintf(s, cap, "%s {", name);
    for (int i = 0; i < r->nfields; i++)
        n += snprintf(s + n, cap - (size_t)n, "%s %.*s: %s", i ? "," : "", (int)r->fields[i].len, r->fields[i].s,
                      type_name(r->types[i]));
    snprintf(s + n, cap - (size_t)n, " }");
    r->type_name = name;
    r->c_type = c;
    r->usage = s;
    r->shape = hash(HASH_START, s);
}

static bool at_record(void) { return !v1 && is_name(&tok, "record"); }
static bool at_host(void) { return !v1 && is_name(&tok, "host"); }
static bool at_use(void) { return !v1 && is_name(&tok, "use"); }

/* "record" NAME "{" NAME ":" TYPE { "," NAME ":" TYPE } "}" */
static void parse_record(void) {
    if (modules[module].nrecords++ == MAX_RECORDS) fail(tok.line, tok.col, "more than %d records", MAX_RECORDS);
    if (nrecords == MAX_ALL_RECORDS) fail(tok.line, tok.col, "more than %d records in the program", MAX_ALL_RECORDS);
    Record *r = &records[nrecords];
    next();
    r->module = module;
    r->name = expect_name("a record name");
    const Record *old = find_any_record(&r->name);
    if (old) fail_duplicate("record", "declared", &r->name, &old->name, old->module);
    for (Type t = TY_BYTES; t <= (host_type ? TY_HOST : TY_FILE); t++) /* a v0.6 program can have a record Host */
        if (is_name(&r->name, type_name(t))) fail(r->name.line, r->name.col, "'%s' is a built-in type", type_name(t));
    expect(T_LBRACE, "'{'");
    while (tok.kind != T_RBRACE || r->nfields == 0) {
        if (r->nfields > 0) expect(T_COMMA, "',' or '}'");
        if (r->nfields == MAX_FIELDS) fail(tok.line, tok.col, "more than %d fields", MAX_FIELDS);
        const Token name = expect_name("a field name");
        if (find_field(r, &name) < r->nfields)
            fail(name.line, name.col, "field '%.*s' is already declared", (int)name.len, name.s);
        expect(T_COLON, "':' and a type after the field name");
        if (tok.kind != T_KINT && tok.kind != T_KBOOL)
            fail(tok.line, tok.col, "a field must be Int or Bool, but found %s", describe());
        r->types[r->nfields] = tok.kind == T_KINT ? TY_INT : TY_BOOL;
        r->fields[r->nfields++] = name;
        next();
    }
    next();
    name_record(r);
    nrecords++; /* from here on it can be used */
}

/* NAME "(" [ NAME ":" TYPE { "," NAME ":" TYPE } ] ")" "->" TYPE, after "fn" */
static void parse_signature(void) {
    fn->module = module;
    fn->name = expect_name("a function name");
    if (nfns == 1) check_fn_name(&fns[0].name, fns[0].module);
    if (nfns > 0) check_fn_name(&fn->name, module);
    const Fn *old = find_fn(&fn->name);
    if (old) fail_duplicate("function", "defined", &fn->name, &old->name, old->module);
    expect(T_LPAREN, "'('");
    while (tok.kind != T_RPAREN) {
        if (fn->nparams > 0) expect(T_COMMA, "',' or ')'");
        if (fn->nparams == MAX_PARAMS) fail(tok.line, tok.col, "more than %d parameters", MAX_PARAMS);
        Token name = expect_new_name("a parameter name");
        expect(T_COLON, "':' and a type after the parameter name");
        fn->params[fn->nparams++] = (Sym){ name.s, name.len, parse_type(true), name.line, name.col, K_PARAM,
                                          INT64_MIN, INT64_MAX, NULL };
        if (fn->host && fn->params[0].type != TY_HOST)
            fail(name.line, name.col, "the first parameter of a host function must be a Host");
    }
    if (fn->host && fn->nparams == 0) fail(tok.line, tok.col, "the first parameter of a host function must be a Host");
    next();
    expect(T_ARROW, "'->' and a return type");
    if (fn->host && tok.kind == T_KTEXT) fail(tok.line, tok.col, "a host function returns an Int, a Bool or a record, not Text");
    fn->ret = parse_type(false);
    fn->usage = make_usage(fn);
}

static void parse_function(void) {
    if (modules[module].nfns++ == MAX_FNS) fail(tok.line, tok.col, "more than %d functions", MAX_FNS);
    if (nfns == MAX_ALL_FNS) fail(tok.line, tok.col, "more than %d functions in the program", MAX_ALL_FNS);
    fn = &fns[nfns];
    fn->host = at_host();
    if (fn->host) next();
    expect(T_FN, fn->host ? "'fn' after 'host'" : "'fn'");
    parse_signature();
    if (!fn->host) {
        fn->body = parse_block();
    } else {
        if (tok.kind == T_LBRACE) fail(tok.line, tok.col, "a host function has no body: the C program defines it; end it with ';'");
        expect(T_SEMI, "';'");
    }
    nfns++; /* from here on it can be called */
}

/* ---------- modules ---------- */

/* "use NAME;" names the file NAME.ok in the directory of the given file. A name
 * has only letters, digits and '_', so it cannot lead anywhere else, and the file
 * itself must not be a link. Modules are parsed before what follows the "use",
 * each one once, so everything is declared above its first use. */

static void parse_file(void);

/* Reads the file at g_path, opened as f. */
static void read_source(FILE *f) {
    unsigned char *buf = alloc(MAX_SRC + 1);
    src_len = fread(buf, 1, MAX_SRC + 1, f);
    if (ferror(f)) fail_file("cannot read the file");
    fclose(f);
    if (src_len > MAX_SRC) fail_file("source is larger than 1 MiB");
    src = buf;
}

static FILE *open_module(const Token *name, const char *path) {
    const int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC); /* does not wait for a FIFO */
    const int error = errno;
    struct stat st;
    if (fd < 0)
        fail(name->line, name->col, "cannot open module '%.*s' (%s): %s", (int)name->len, name->s, path,
             error == ELOOP ? "a module cannot be a symbolic link" : strerror(error));
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
        fail(name->line, name->col, "cannot open module '%.*s' (%s): not a regular file", (int)name->len, name->s, path);
    FILE *f = fdopen(fd, "rb");
    if (!f) fail_file(strerror(errno));
    return f;
}

/* The current file uses module m, which is not complete. The modules that are being
 * parsed are, in the order of the array, a chain in which each uses the next one. */
static _Noreturn void fail_cycle(const Token *name, int m) {
    static char chain[MAX_MODULES * (MAX_NAME + 4)];
    size_t n = 0;
    if (m == module) fail(name->line, name->col, "module '%s' cannot use itself", modules[m].name);
    for (int i = m; i < nmodules; i++)
        if (!modules[i].loaded) n += (size_t)snprintf(chain + n, sizeof chain - n, "%s -> ", modules[i].name);
    fail(name->line, name->col, "modules cannot use each other in a circle: %s%s", chain, modules[m].name);
}

/* The directory of the given file, with the '/'. */
static int directory_length(void) {
    const char *slash = strrchr(modules[0].path, '/');
    return slash ? (int)(slash + 1 - modules[0].path) : 0;
}

static int load_module(const Token *name) {
    if (nmodules == MAX_MODULES) fail(name->line, name->col, "more than %d files in the program", MAX_MODULES);
    const int dir = directory_length();
    const size_t cap = (size_t)dir + name->len + 4;
    char *path = alloc(cap), *text = alloc(name->len + 1);
    snprintf(path, cap, "%.*s%.*s.ok", dir, modules[0].path, (int)name->len, name->s);
    memcpy(text, name->s, name->len);
    FILE *f = open_module(name, path);
    const int m = nmodules++;
    modules[m].name = text;
    modules[m].path = path;

    const unsigned char *const old_src = src;
    const size_t old_len = src_len, old_pos = pos;
    const int old_line = line, old_col = col, old_module = module;
    const Token old_tok = tok;
    module = m;
    g_path = path;
    read_source(f);
    parse_file();
    module = old_module;
    g_path = modules[module].path;
    src = old_src;
    src_len = old_len;
    pos = old_pos;
    line = old_line;
    col = old_col;
    tok = old_tok;
    return m;
}

/* "use" NAME ";" */
static void parse_use(void) {
    next();
    const Token name = expect_name("a module name");
    if (tok.kind == T_DOT || tok.kind == T_SLASH)
        fail(tok.line, tok.col, "a module is only a name, without a path or '.ok'; its file is in the same directory");
    expect(T_SEMI, "';'");
    int m = 0;
    while (m < nmodules && !(strlen(modules[m].name) == name.len && memcmp(modules[m].name, name.s, name.len) == 0)) m++;
    if (m < nmodules && !modules[m].loaded) fail_cycle(&name, m);
    if (m < nmodules && is_visible(m)) fail(name.line, name.col, "module '%s' is already used in this file", modules[m].name);
    if (m == nmodules) m = load_module(&name);
    modules[module].uses[modules[module].nuses++] = m;
}

/* Parses the current module, and first those that it uses. */
static void parse_file(void) {
    pos = src_len >= 3 && memcmp(src, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0; /* UTF-8 BOM */
    line = col = 1;
    next();
    while (at_use()) parse_use();
    do {
        if (at_record()) parse_record();
        else parse_function();
        if (v1 && tok.kind == T_FN) fail(tok.line, tok.col, "only one function per file");
    } while (tok.kind == T_FN || at_record() || at_host());
    if (at_use()) fail(tok.line, tok.col, "'use' must come first in the file, before every function and record");
    if (tok.kind != T_EOF)
        fail(tok.line, tok.col, "expected %s but found %s",
             v1 ? "end of file after the function" : "'fn', 'record' or end of file", describe());
    if (module == 0 && modules[0].nfns == 0)
        fail(tok.line, tok.col, "expected 'fn' but found end of file; a file needs at least one function");
    modules[module].loaded = true;
}

/* The given file. Its name matters only if a module uses it. */
static void parse_program(const char *path) {
    g_path = path;
    FILE *f = fopen(path, "rb");
    if (!f) fail_file(strerror(errno));
    read_source(f);
    nmodules = 1;
    modules[0].path = path;
    const char *base = path + directory_length();
    const size_t n = strlen(base);
    const bool ok = n > 3 && strcmp(base + n - 3, ".ok") == 0; /* else no "use" can name it */
    char *name = alloc(n + 3);
    snprintf(name, n + 3, ok ? "%.*s" : "(%.*s)", (int)(ok ? n - 3 : n), base);
    modules[0].name = name;
    parse_file();
}

/* ---------- static ranges ---------- */

/* The checker gives every Int expression a range lo..hi that contains each
 * value it can produce. Literals, buffer elements and loop indexes start the
 * ranges, 'let' and the operators pass them on, and everything else (a
 * parameter, a 'var', a length) can be any Int. An operation that traps
 * produces no value, so a range never has to go beyond Int.
 *
 * The range of a function covers the value of each of its 'return' statements.
 * It holds for all arguments, because parameters can be anything, and a call
 * that fails gives its caller no result. The checker goes through the functions
 * in source order, so the range is complete before the first call. Only
 * OKLANG_OPTIMIZE uses it; without that, a call can give any Int. */

static int64_t min64(int64_t a, int64_t b) { return a < b ? a : b; }
static int64_t max64(int64_t a, int64_t b) { return a > b ? a : b; }
static bool is_constant(const Expr *e) { return e->lo == e->hi; }

/* *r = a op b for + - *. If that does not fit in Int: false, and *r is the end
 * of Int on that side. */
static bool fits(Tok op, int64_t a, int64_t b, int64_t *r) {
    bool over, up;
    if (op == T_PLUS) {
        over = b > 0 ? a > INT64_MAX - b : a < INT64_MIN - b;
        up = b > 0;
    } else if (op == T_MINUS) {
        over = b > 0 ? a < INT64_MIN + b : a > INT64_MAX + b;
        up = b < 0;
    } else {
        over = a > 0 ? (b > 0 ? a > INT64_MAX / b : b < INT64_MIN / a)
                     : (b > 0 ? a < INT64_MIN / b : a != 0 && b < INT64_MAX / a);
        up = (a > 0) == (b > 0);
    }
    *r = over ? (up ? INT64_MAX : INT64_MIN) : op == T_PLUS ? a + b : op == T_MINUS ? a - b : a * b;
    return !over;
}

/* Range and safety of e = a op b. */
static void range_arith(Expr *e, Tok op, const Expr *a, const Expr *b) {
    int64_t v;
    switch (op) {
    case T_PLUS:
        e->safe = fits(op, a->lo, b->lo, &e->lo);
        e->safe &= fits(op, a->hi, b->hi, &e->hi);
        break;
    case T_MINUS:
        e->safe = fits(op, a->lo, b->hi, &e->lo);
        e->safe &= fits(op, a->hi, b->lo, &e->hi);
        break;
    case T_STAR: /* the extremes are products of ends */
        e->safe = fits(op, a->lo, b->lo, &v);
        e->lo = e->hi = v;
        for (int i = 1; i < 4; i++) {
            e->safe &= fits(op, i & 1 ? a->hi : a->lo, i & 2 ? b->hi : b->lo, &v);
            e->lo = min64(e->lo, v);
            e->hi = max64(e->hi, v);
        }
        break;
    case T_SLASH:
        if (b->lo <= 0) break; /* may trap; e keeps the full range */
        e->safe = true;
        e->lo = a->lo / (a->lo < 0 ? b->lo : b->hi);
        e->hi = a->hi / (a->hi < 0 ? b->hi : b->lo);
        break;
    default: /* T_PERCENT: between 0 and a */
        e->safe = b->lo > 0;
        e->lo = min64(a->lo, 0);
        e->hi = max64(a->hi, 0);
        if (e->safe) {
            e->lo = max64(e->lo, 1 - b->hi);
            e->hi = min64(e->hi, b->hi - 1);
        }
    }
}

static void range_call(Expr *e) {
    Expr *const *x = e->args;
    if (e->fn == B_MIN) {
        e->lo = min64(x[0]->lo, x[1]->lo);
        e->hi = min64(x[0]->hi, x[1]->hi);
    } else if (e->fn == B_CLAMP) {
        e->safe = x[1]->hi <= x[2]->lo; /* lo <= hi always holds */
        e->lo = min64(max64(x[0]->lo, x[1]->lo), x[2]->lo);
        e->hi = min64(max64(x[0]->hi, x[1]->hi), x[2]->hi);
    }
}

/* Range of the index of a loop: start, start + step, ... below end. */
static void range_index(Stmt *s) {
    static const Expr one = { .kind = E_INT, .lo = 1, .hi = 1 };
    const Expr *a = s->e, *b = s->e2, *step = s->e3 ? s->e3 : &one;
    s->never = b->hi <= a->lo || step->hi <= 0;
    s->lo = INT64_MIN;
    s->hi = INT64_MAX;
    if (s->never) return;
    s->lo = a->lo;
    s->hi = b->hi - 1;
    if (is_constant(a) && is_constant(b) && is_constant(step)) { /* the exact last index */
        uint64_t from = (uint64_t)a->lo, by = (uint64_t)step->lo;
        s->hi = (int64_t)(from + ((uint64_t)s->hi - from) / by * by);
    }
}

/* Marks the 'let' statements that an index or a loop bound mentions. */
static void mark_lets(const Expr *e) {
    if (!e || e->kind == E_INDEX) return; /* an index inside an index is marked by its own check */
    if (e->kind == E_FN_CALL) return; /* the range of its result does not depend on the arguments */
    if (e->let) e->let->indexes = true;
    mark_lets(e->a);
    mark_lets(e->b);
    mark_lets(e->c);
    for (int i = 0; i < e->nargs; i++) mark_lets(e->args[i]);
}

/* ---------- type checker ---------- */

static Sym syms[MAX_SYMS];
static int nsyms;
static Stmt *last_let;

static Sym *lookup(const char *s, size_t len) {
    for (int i = nsyms - 1; i >= 0; i--)
        if (syms[i].len == len && memcmp(syms[i].name, s, len) == 0) return &syms[i];
    return NULL;
}

static Sym *define(const char *s, size_t len, Type type, SymKind kind, int l, int c) {
    Sym *old = lookup(s, len);
    if (old)
        fail(l, c, "'%.*s' is already defined at line %d, column %d; names cannot be redefined or shadowed",
             (int)len, s, old->line, old->col);
    if (nsyms == MAX_SYMS) fail(l, c, "more than %d names in scope", MAX_SYMS);
    syms[nsyms] = (Sym){ s, len, type, l, c, kind, INT64_MIN, INT64_MAX, NULL };
    return &syms[nsyms++];
}

static Type check_expr(Expr *e);

/* The type of an expression that may also be the name of a borrowed parameter. */
static Type check_arg(Expr *e) {
    if (e->kind != E_VAR) return check_expr(e);
    Sym *sym = lookup(e->s, e->len);
    if (!sym) fail(e->line, e->col, "unknown name '%.*s'", (int)e->len, e->s);
    e->lo = sym->lo;
    e->hi = sym->hi;
    e->let = sym->let;
    e->is_var = sym->kind == K_VAR;
    return e->type = sym->type;
}

static void check_call(Expr *e) {
    const Fn *f = e->callee;
    const bool any_buffer = !f && e->fn == B_LEN;
    for (int i = 0; i < e->nargs; i++) {
        Expr *arg = e->args[i];
        Type got = check_arg(arg), want = f ? f->params[i].type : builtins[e->fn].args[i];
        if (any_buffer ? !is_buffer(got) : got != want)
            fail(arg->line, arg->col, "argument %d of %s must be %s but is %s", i + 1, f ? f->usage : builtins[e->fn].usage,
                 any_buffer ? "a Bytes or Samples parameter" : type_name(want), type_name(got));
    }
    if (!f) range_call(e);
    else if (OKLANG_OPTIMIZE && f->ret == TY_INT) e->lo = f->lo, e->hi = f->hi;
    e->type = f ? f->ret : builtins[e->fn].result;
}

/* NAME.FIELD */
static Type check_field(Expr *e) {
    const Sym *sym = lookup(e->s, e->len);
    if (!sym) fail(e->line, e->col, "unknown name '%.*s'", (int)e->len, e->s);
    if (!is_record(sym->type))
        fail(e->line, e->col, "'%.*s' is %s; only a record has fields", (int)e->len, e->s, type_name(sym->type));
    const Record *r = &records[sym->type - TY_RECORD];
    const int i = find_field(r, &e->field);
    if (i == r->nfields)
        fail(e->field.line, e->field.col, "there is no field '%.*s' in %s", (int)e->field.len, e->field.s, r->usage);
    return e->type = r->types[i];
}

static Type check_literal(Expr *e) {
    const Record *r = e->record;
    for (int i = 0; i < e->nargs; i++) {
        const Expr *value = e->args[i];
        const Type t = check_expr(e->args[i]);
        if (t != r->types[i])
            fail(value->line, value->col, "field '%.*s' of %s is %s, but this value is %s", (int)r->fields[i].len,
                 r->fields[i].s, r->type_name, type_name(r->types[i]), type_name(t));
    }
    return e->type = (Type)(TY_RECORD + (r - records));
}

/* NAME[index] for a read or a write; returns the type of the buffer. */
static Type check_element(const char *s, size_t len, int l, int c, Expr *index) {
    Sym *sym = lookup(s, len);
    if (!sym) fail(l, c, "unknown name '%.*s'", (int)len, s);
    if (!is_buffer(sym->type))
        fail(l, c, "'%.*s' is %s; only Bytes and Samples have elements", (int)len, s, type_name(sym->type));
    Type t = check_expr(index);
    if (t != TY_INT) fail(index->line, index->col, "an index must be Int but is %s", type_name(t));
    mark_lets(index);
    return sym->type;
}

static Type check_expr(Expr *e) {
    static const Expr zero = { .kind = E_INT };
    Type a, b, want;
    switch (e->kind) {
    case E_INT:
        e->lo = e->hi = e->ival;
        return e->type = TY_INT;
    case E_TEXT: return e->type = TY_TEXT;
    case E_BOOL: return e->type = TY_BOOL;
    case E_VAR:
        a = check_arg(e);
        if (is_borrowed(a))
            fail(e->line, e->col, a == TY_HOST ? "'%.*s' is a Host; it can only be passed to a function"
                                : a == TY_FILE ? "'%.*s' is a File; it can only be passed to a function"
                                               : "'%.*s' is a buffer; use an element of it, its len, or pass it to a function",
                 (int)e->len, e->s);
        return a;
    case E_INDEX:
        e->buf = check_element(e->s, e->len, e->line, e->col, e->a);
        e->lo = elem[e->buf].lo;
        e->hi = elem[e->buf].hi;
        return e->type = TY_INT;
    case E_CALL: case E_FN_CALL:
        check_call(e);
        return e->type;
    case E_FIELD: return check_field(e);
    case E_RECORD: return check_literal(e);
    case E_NEG:
        a = check_expr(e->a);
        if (a != TY_INT) fail(e->oline, e->ocol, "unary '-' needs an Int operand but got %s", type_name(a));
        range_arith(e, T_MINUS, &zero, e->a);
        return e->type = TY_INT;
    case E_NOT:
        a = check_expr(e->a);
        if (a != TY_BOOL) fail(e->oline, e->ocol, "'not' needs a Bool operand but got %s", type_name(a));
        return e->type = TY_BOOL;
    case E_IF:
        a = check_expr(e->a);
        if (a != TY_BOOL) fail(e->a->line, e->a->col, "'if' condition must be Bool but is %s", type_name(a));
        a = check_expr(e->b);
        b = check_expr(e->c);
        if (a != b)
            fail(e->c->line, e->c->col, "both branches of a conditional expression must have the same type, "
                                        "but 'then' gives %s and 'else' gives %s", type_name(a), type_name(b));
        e->lo = min64(e->b->lo, e->c->lo);
        e->hi = max64(e->b->hi, e->c->hi);
        return e->type = a;
    case E_BIN:
        break;
    }
    a = check_expr(e->a);
    b = check_expr(e->b);
    if (e->op == T_EQ || e->op == T_NE) {
        if (a != b)
            fail(e->oline, e->ocol, "'%s' needs both sides to have the same type, but the left is %s and the right is %s",
                 tok_text[e->op], type_name(a), type_name(b));
        if (is_record(a)) fail(e->oline, e->ocol, "records cannot be compared; compare their fields");
        return e->type = TY_BOOL;
    }
    want = e->op == T_AND || e->op == T_OR ? TY_BOOL : TY_INT;
    if (a != want || b != want) {
        Type got = a != want ? a : b;
        const char *hint = "";
        if (got == TY_TEXT && e->op == T_PLUS) hint = " (Text cannot be concatenated)";
        else if (got == TY_TEXT && is_compare(e->op)) hint = " (Text supports only == and !=)";
        fail(e->oline, e->ocol, "'%s' needs %s operands, but the %s side is %s%s", tok_text[e->op],
             type_name(want), a != want ? "left" : "right", type_name(got), hint);
    }
    if (is_arith(e->op)) range_arith(e, e->op, e->a, e->b);
    return e->type = want == TY_BOOL || is_compare(e->op) ? TY_BOOL : TY_INT;
}

static bool check_block(Stmt *s);

/* The target of an assignment must be a visible var. */
static void check_target(const Stmt *s) {
    static const char *const what[] = { "a parameter", "a 'let'", "a 'var'", "a loop index" };
    const Sym *sym = lookup(s->name, s->len);
    if (!sym) fail(s->nline, s->ncol, "unknown name '%.*s'; define it first with 'var'", (int)s->len, s->name);
    if (is_buffer(sym->type))
        fail(s->nline, s->ncol, "'%.*s' is a buffer and cannot be assigned as a whole; assign its elements",
             (int)s->len, s->name);
    if (sym->kind != K_VAR)
        fail(s->nline, s->ncol, "'%.*s' is %s and cannot be assigned; only a 'var' can", (int)s->len, s->name,
             what[sym->kind]);
}

static void check_for(Stmt *s, Type start) {
    int mark = nsyms;
    Type end = check_expr(s->e2), step = s->e3 ? check_expr(s->e3) : TY_INT;
    if (start != TY_INT) fail(s->e->line, s->e->col, "a loop bound must be Int but is %s", type_name(start));
    if (end != TY_INT) fail(s->e2->line, s->e2->col, "a loop bound must be Int but is %s", type_name(end));
    if (step != TY_INT) fail(s->e3->line, s->e3->col, "a loop step must be Int but is %s", type_name(step));
    mark_lets(s->e);
    mark_lets(s->e2);
    mark_lets(s->e3);
    range_index(s);
    Sym *index = define(s->name, s->len, TY_INT, K_INDEX, s->nline, s->ncol);
    index->lo = s->lo;
    index->hi = s->hi;
    check_block(s->then_body); /* it may run zero times, so its returns do not count */
    nsyms = mark;
}

/* Returns true when every path through the block ends in a return. */
static bool check_block(Stmt *s) {
    int mark = nsyms;
    Sym *sym;
    bool returned = false;
    for (; s; s = s->next) {
        if (returned)
            fail(s->line, s->col, "unreachable statement: every path before it has already returned");
        if (s->kind == S_ASSIGN) check_target(s);
        if (s->kind == S_STORE) {
            s->type = check_element(s->name, s->len, s->nline, s->ncol, s->e);
            Type value = check_expr(s->e2);
            if (value != TY_INT)
                fail(s->e2->line, s->e2->col, "an element of '%.*s' is Int, but this value is %s", (int)s->len,
                     s->name, type_name(value));
            continue;
        }
        Type t = check_expr(s->e);
        switch (s->kind) {
        case S_LET: case S_VAR:
            if (s->has_type && s->type != t)
                fail(s->e->line, s->e->col, "'%.*s' is declared %s but its value is %s", (int)s->len, s->name,
                     type_name(s->type), type_name(t));
            if (s->kind == S_VAR && t != TY_INT)
                fail(s->e->line, s->e->col, "a 'var' holds an Int, but this value is %s; use 'let'", type_name(t));
            sym = define(s->name, s->len, t, s->kind == S_VAR ? K_VAR : K_LET, s->nline, s->ncol);
            if (s->kind == S_VAR) break; /* any Int: a loop can assign it later */
            sym->lo = s->e->lo;
            sym->hi = s->e->hi;
            sym->let = s;
            s->prev = last_let;
            last_let = s;
            break;
        case S_ASSIGN:
            if (t != TY_INT)
                fail(s->e->line, s->e->col, "'%.*s' is Int, but this value is %s", (int)s->len, s->name, type_name(t));
            break;
        case S_FOR:
            check_for(s, t);
            break;
        case S_STORE: /* done above */
            break;
        case S_RETURN:
            if (t != fn->ret)
                fail(s->e->line, s->e->col, "function '%.*s' returns %s, but this value is %s", (int)fn->name.len,
                     fn->name.s, type_name(fn->ret), type_name(t));
            fn->lo = min64(fn->lo, s->e->lo);
            fn->hi = max64(fn->hi, s->e->hi);
            returned = true;
            break;
        case S_IF:
            if (t != TY_BOOL)
                fail(s->e->line, s->e->col, "'if' condition must be Bool but is %s", type_name(t));
            returned = check_block(s->then_body);
            if (!s->has_else || !check_block(s->else_body)) returned = false;
            break;
        case S_WHILE:
            if (t != TY_BOOL)
                fail(s->e->line, s->e->col, "'while' condition must be Bool but is %s", type_name(t));
            check_block(s->then_body); /* it may run zero times, so its returns do not count */
            break;
        }
    }
    nsyms = mark; /* names defined in the block go out of scope */
    return returned;
}

static void check_file(void) {
    Fn *last = NULL;
    for (int f = 0; f < nfns; f++) {
        fn = &fns[f];
        module = fn->module;
        g_path = modules[module].path;
        if (module == 0 && (!last || last->host || !fn->host)) last = fn;
        fn->lo = fn->host ? INT64_MIN : INT64_MAX; /* a host function can give any Int; of others, no 'return' seen yet */
        fn->hi = fn->host ? INT64_MAX : INT64_MIN;
        nsyms = 0;
        for (int i = 0; i < fn->nparams; i++) {
            Sym *p = &fn->params[i];
            define(p->name, p->len, p->type, K_PARAM, p->line, p->col);
        }
        if (!fn->host && !check_block(fn->body))
            fail(fn->end_line, fn->end_col, "function '%.*s' can reach its end without a 'return'; every path must return %s",
                 (int)fn->name.len, fn->name.s, type_name(fn->ret));
    }
    for (const Stmt *s = last_let; s; s = s->prev) /* a 'let' mentions only earlier ones */
        if (s->indexes) mark_lets(s->e);
    fn = last;
}

/* ---------- C emitter ---------- */

#define OPND 160 /* a C operand: prefixed name, field of one, Int constant or temporary */

/* A buffer parameter is ok_v_NAME plus its length in elements, ok_n_NAME. A
 * record parameter is a pointer, ok_p_NAME. The function first copies what is
 * behind it to ok_v_NAME, so that no store to a buffer can change it. */
static const char *c_type(Type t) {
    static const char *const types[] = { "int64_t ", "const char *", "bool ", "uint8_t *", "int16_t *", "int ", "ok_host *" };
    return is_record(t) ? records[t - TY_RECORD].c_type : types[t];
}
static int ntmp;

/* C functions that the generated one can call; only the used ones are printed.
 * The _range functions compute, for loop preflights, the range of a op b from
 * the ranges al..ah and bl..bh, or fail if a op b can trap. They must accept
 * anything: a range is 0..0 after a failure, and has al > ah in an inner loop
 * that never runs. */
typedef enum {
    H_ADD, H_SUB, H_MUL, H_DIV, H_MOD, H_ADD_FITS, H_MIN, H_MIN32, H_CLAMP, H_CLAMP32, H_COUNT, H_LAST,
    H_GET_U8, H_GET_I16, H_PUT_U8, H_PUT_I16, H_READ_AT, H_WRITE_AT, H_SYNC,
    H_ADD_RANGE, H_SUB_RANGE, H_MUL_RANGE, H_DIV_RANGE, H_MOD_RANGE, H_MIN_RANGE, H_MAX_RANGE, H_JOIN_RANGE,
    NHELPERS
} Helper;

#define GET(suffix, type) \
    "static int ok_get_" suffix "(const " type " *p, int64_t n, int64_t i, int64_t *r) {\n" \
    "    if (i < 0 || i >= n) return OK_INDEX;\n" \
    "    *r = p[i];\n" \
    "    return OK_OK;\n" \
    "}\n"
#define PUT(suffix, type, lo, hi) \
    "static int ok_put_" suffix "(" type " *p, int64_t n, int64_t i, int64_t v) {\n" \
    "    if (i < 0 || i >= n) return OK_INDEX;\n" \
    "    if (v < " lo " || v > " hi ") return OK_NARROW;\n" \
    "    p[i] = (" type ")v;\n" \
    "    return OK_OK;\n" \
    "}\n"
#define TRANSFER(what, name, qualifier, function) \
    "/* One positional " what " of count bytes at p[0]; EINTR is the only retry. */\n" \
    "static int ok_" name "(int fd, " qualifier "uint8_t *p, int64_t n, int64_t offset, int64_t count, int64_t *r) {\n" \
    "    ssize_t done;\n" \
    "    if (offset < 0 || count < 0 || count > n) return OK_TRANSFER;\n" \
    "    do done = " function "(fd, p, (size_t)count, (off_t)offset); while (done < 0 && errno == EINTR);\n" \
    "    *r = done < 0 ? -1 : (int64_t)done;\n" \
    "    return OK_OK;\n" \
    "}\n"
#define RANGE(name) "static int ok_" name "_range(int64_t al, int64_t ah, int64_t bl, int64_t bh, int64_t *lo, int64_t *hi) {\n"

static const struct { const char *name, *code; } helpers[NHELPERS] = {
    [H_ADD] = { "add",
        "static int ok_add(int64_t a, int64_t b, int64_t *r) {\n"
        "    if (b > 0 ? a > INT64_MAX - b : a < INT64_MIN - b) return OK_OVERFLOW;\n"
        "    *r = a + b;\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_SUB] = { "sub",
        "static int ok_sub(int64_t a, int64_t b, int64_t *r) {\n"
        "    if (b > 0 ? a < INT64_MIN + b : a > INT64_MAX + b) return OK_OVERFLOW;\n"
        "    *r = a - b;\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_MUL] = { "mul",
        "static int ok_mul(int64_t a, int64_t b, int64_t *r) {\n"
        "    if (a > 0 ? (b > 0 ? a > INT64_MAX / b : b < INT64_MIN / a)\n"
        "              : (b > 0 ? a < INT64_MIN / b : a != 0 && b < INT64_MAX / a)) return OK_OVERFLOW;\n"
        "    *r = a * b;\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_DIV] = { "div",
        "static int ok_div(int64_t a, int64_t b, int64_t *r) {\n"
        "    if (b == 0) return OK_DIV_ZERO;\n"
        "    if (a == INT64_MIN && b == -1) return OK_OVERFLOW;\n"
        "    *r = a / b;\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_MOD] = { "mod",
        "static int ok_mod(int64_t a, int64_t b, int64_t *r) {\n"
        "    if (b == 0) return OK_DIV_ZERO;\n"
        "    *r = b == -1 ? 0 : a % b; /* INT64_MIN % -1 would trap */\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_ADD_FITS] = { "add_fits",
        "static bool ok_add_fits(int64_t a, int64_t b) {\n"
        "    return b > 0 ? a <= INT64_MAX - b : a >= INT64_MIN - b;\n"
        "}\n" },
    [H_MIN] = { "min", "static int64_t ok_min(int64_t a, int64_t b) { return b < a ? b : a; }\n" },
    [H_MIN32] = { "min32", "static int32_t ok_min32(int32_t a, int32_t b) { return b < a ? b : a; }\n" },
    [H_CLAMP] = { "clamp",
        "static int ok_clamp(int64_t x, int64_t lo, int64_t hi, int64_t *r) {\n"
        "    if (lo > hi) return OK_CLAMP;\n"
        "    *r = x < lo ? lo : x > hi ? hi : x;\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_CLAMP32] = { "clamp32", /* for lo <= hi */
        "static int32_t ok_clamp32(int32_t x, int32_t lo, int32_t hi) { return x < lo ? lo : x > hi ? hi : x; }\n" },
    [H_COUNT] = { "count",
        "/* How many of a, a + step, a + 2 * step, ... are below b, for step > 0. The\n"
        " * distance between two Ints always fits in uint64_t. */\n"
        "static uint64_t ok_count(int64_t a, int64_t b, int64_t step) {\n"
        "    return a < b ? ((uint64_t)b - (uint64_t)a - 1) / (uint64_t)step + 1 : 0;\n"
        "}\n" },
    [H_LAST] = { "last",
        "/* Upper limit of the index of an inner loop; exact when start, end and step do not vary. */\n"
        "static int ok_last(int64_t al, int64_t ah, int64_t bl, int64_t bh, int64_t sl, int64_t sh, int64_t *r) {\n"
        "    if (bh == INT64_MIN) return OK_OVERFLOW;\n"
        "    *r = bh - 1;\n"
        "    if (al == ah && bl == bh && sl == sh && sl > 0 && al < bl)\n"
        "        *r = (int64_t)((uint64_t)al + ((uint64_t)bl - (uint64_t)al - 1) / (uint64_t)sl * (uint64_t)sl);\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_GET_U8] = { "get_u8", GET("u8", "uint8_t") },
    [H_GET_I16] = { "get_i16", GET("i16", "int16_t") },
    [H_PUT_U8] = { "put_u8", PUT("u8", "uint8_t", "0", "255") },
    [H_PUT_I16] = { "put_i16", PUT("i16", "int16_t", "-32768", "32767") },
    [H_READ_AT] = { "read_at", TRANSFER("read", "read_at", "", "pread") },
    [H_WRITE_AT] = { "write_at", TRANSFER("write", "write_at", "const ", "pwrite") },
    [H_SYNC] = { "sync",
        "static int64_t ok_sync(int fd) {\n"
        "    int e;\n"
        "    do e = fsync(fd); while (e < 0 && errno == EINTR);\n"
        "    return e < 0 ? -1 : 0;\n"
        "}\n" },
    /* These two wrap around first and look at the result. When they compared like
     * ok_add, Clang 23.1.5 -O2 dropped a needed "lo >= 0" from a preflight: its
     * constraint-elimination pass is wrong about limits close to INT64_MIN. */
    [H_ADD_RANGE] = { "add_range", RANGE("add")
        "    *lo = (int64_t)((uint64_t)al + (uint64_t)bl);\n"
        "    *hi = (int64_t)((uint64_t)ah + (uint64_t)bh);\n"
        "    return (bl < 0) != (*lo < al) || (bh < 0) != (*hi < ah) ? OK_OVERFLOW : OK_OK;\n"
        "}\n" },
    [H_SUB_RANGE] = { "sub_range", RANGE("sub")
        "    *lo = (int64_t)((uint64_t)al - (uint64_t)bh);\n"
        "    *hi = (int64_t)((uint64_t)ah - (uint64_t)bl);\n"
        "    return (bh > 0) != (*lo < al) || (bl > 0) != (*hi < ah) ? OK_OVERFLOW : OK_OK;\n"
        "}\n" },
    [H_MUL_RANGE] = { "mul_range", RANGE("mul")
        "    int64_t v[4] = { 0, 0, 0, 0 };\n"
        "    const int e = ok_mul(al, bl, &v[0]) | ok_mul(al, bh, &v[1]) | ok_mul(ah, bl, &v[2]) | ok_mul(ah, bh, &v[3]);\n"
        "    *lo = *hi = v[0];\n"
        "    for (int i = 1; i < 4; i++) {\n"
        "        if (v[i] < *lo) *lo = v[i];\n"
        "        if (v[i] > *hi) *hi = v[i];\n"
        "    }\n"
        "    return e;\n"
        "}\n" },
    [H_DIV_RANGE] = { "div_range", RANGE("div")
        "    if (bl <= 0 || bl > bh) return OK_DIV_ZERO;\n"
        "    *lo = al / (al < 0 ? bl : bh);\n"
        "    *hi = ah / (ah < 0 ? bh : bl);\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_MOD_RANGE] = { "mod_range", RANGE("mod")
        "    if (bl <= 0 || bl > bh) return OK_DIV_ZERO;\n"
        "    *lo = al >= 0 ? 0 : al > -bh ? al : 1 - bh;\n"
        "    *hi = ah <= 0 ? 0 : ah < bh ? ah : bh - 1;\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_MIN_RANGE] = { "min_range", RANGE("min")
        "    *lo = al < bl ? al : bl;\n"
        "    *hi = ah < bh ? ah : bh;\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_MAX_RANGE] = { "max_range", RANGE("max")
        "    *lo = al > bl ? al : bl;\n"
        "    *hi = ah > bh ? ah : bh;\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_JOIN_RANGE] = { "join_range", RANGE("join")
        "    *lo = al < bl ? al : bl;\n"
        "    *hi = ah > bh ? ah : bh;\n"
        "    return OK_OK;\n"
        "}\n" },
};

typedef struct {
    bool helper[NHELPERS];
    bool step, clamp, host; /* the status codes OK_STEP, OK_CLAMP and OK_HOST */
} Used;
static Used used;

/* Marks a helper as used and returns its name. */
static const char *use(Helper h) {
    used.helper[h] = true;
    if (h == H_MUL_RANGE) use(H_MUL);
    if (h == H_CLAMP) used.clamp = true;
    return helpers[h].name;
}

/* The bodies are written to memory first: the helpers they turn out to need come
 * before them in the C file, and a loop preflight that does not pay is dropped. */
static char *body;
static size_t body_len, body_cap;

static void put(const char *fmt, ...) {
    for (;;) {
        va_list ap;
        va_start(ap, fmt);
        int n = vsnprintf(body ? body + body_len : NULL, body_cap - body_len, fmt, ap);
        va_end(ap);
        if (n < 0) fail_file("cannot format the output");
        if ((size_t)n < body_cap - body_len) {
            body_len += (size_t)n;
            return;
        }
        body_cap = 2 * body_cap + (size_t)n + 4096;
        body = realloc(body, body_cap);
        if (!body) fail_file("out of memory");
    }
}

/* Indentation, then the text. */
static void put_at(int in, const char *text) { put("%*s%s", 4 * in, "", text); }

static void put_text(const char *s, size_t len) {
    put("\"");
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\' || c == '?') put("\\%c", c); /* \? avoids trigraphs */
        else if (c >= 0x20 && c < 0x7f) put("%c", c);
        else put("\\%03o", c);
    }
    put("\"");
}

static void int_constant(int64_t v, char *out) {
    if (v == INT64_MIN) snprintf(out, OPND, "INT64_MIN");
    else if (v < 0) snprintf(out, OPND, "(-INT64_C(%" PRId64 "))", -v);
    else snprintf(out, OPND, "INT64_C(%" PRId64 ")", v);
}

static void field_operand(const Expr *e, char *out) {
    snprintf(out, OPND, "ok_v_%.*s.f_%.*s", (int)e->len, e->s, (int)e->field.len, e->field.s);
}

/* Values that always fit are computed in int32_t: C compilers vectorize that
 * far better than int64_t. */
static bool is_small(const Expr *e) { return e->lo >= INT32_MIN && e->hi <= INT32_MAX; }

/* ---------- loop preflight ---------- */

/* A loop that uses buffers is written twice, behind a preflight that runs once,
 * before the loop:
 *
 *     bool ok_f = start < end;
 *     if (ok_f) { compute the range of every index; ok_f &= it is inside the buffer; }
 *     if (ok_f) { the loop without the checks that this proved unnecessary }
 *     else      { the loop with all checks }
 *
 * The preflight computes ranges at run time by the rules of the static ranges,
 * but from the values that parameters, lengths and outer names have just
 * before the loop. It cannot trap, it reads no buffer and no 'var' that the
 * loop assigns, so nothing the loop writes, overlapping buffers included, can
 * make it wrong. The same goes for a function that the loop calls, also one of the
 * host: it can write elements and files, but it cannot change a name or a length of
 * its caller. The ranges do not depend on the number of passes, so a 'while' inside
 * the loop changes nothing: what it assigns is among what the loop assigns.
 * When the preflight fails, the second copy does the writes that precede the
 * error and reports it, as if there were no preflight.
 *
 * An outer loop takes the loops in it along if every index in the nest can be
 * computed. Otherwise the inner loops are tried on their own. An innermost loop
 * may keep the checks of some of its indexes. */

typedef struct {
    bool ok;            /* the range is known */
    bool fixed;         /* and is the constants min..max */
    int64_t min, max;
    char lo[OPND], hi[OPND]; /* C operands */
} Range;

static struct {
    int id;             /* of the current or last preflight; what it proves is marked with it */
    int flag;           /* number of its ok_f */
    int proven, open;   /* indexes that it covers and does not cover */
    bool nested, files; /* the loop contains another loop, a file operation or a call of the host */
    struct { const char *name; size_t len; Range range; } names[MAX_SYMS]; /* defined in the loop */
    int nnames;
    struct { const char *name; size_t len; } assigned[MAX_SYMS]; /* each 'var' that it assigns */
    int nassigned;
} pre;
static int fast;        /* writing the fast copy after this preflight */
static bool checked;    /* writing the copy with all checks: no more preflights */

static Range no_range(void) { return (Range){ .ok = false }; }

static Range constants(int64_t lo, int64_t hi) {
    Range r = { .ok = true, .fixed = true, .min = lo, .max = hi };
    int_constant(lo, r.lo);
    int_constant(hi, r.hi);
    return r;
}

/* What the checker knows about e, if that is a limit on both sides. */
static Range static_range(int64_t lo, int64_t hi) {
    return lo > INT64_MIN && hi < INT64_MAX ? constants(lo, hi) : no_range();
}

static Range operand_range(const char *prefix, const char *s, size_t len) {
    Range r = { .ok = true };
    snprintf(r.lo, OPND, "%s%.*s", prefix, (int)len, s);
    snprintf(r.hi, OPND, "%s", r.lo);
    return r;
}

/* The two operands of a new range variable. */
static Range new_range(void) {
    Range r = { .ok = true };
    ntmp++;
    snprintf(r.lo, OPND, "ok_l%d", ntmp);
    snprintf(r.hi, OPND, "ok_h%d", ntmp);
    return r;
}

static Range combine(Helper h, const Range *a, const Range *b, int in) {
    Range r = new_range();
    put_at(in, "");
    put("int64_t %s = 0, %s = 0;\n", r.lo, r.hi);
    put_at(in, "");
    put("ok_f%d &= ok_%s(%s, %s, %s, %s, &%s, &%s) == OK_OK;\n", pre.flag, use(h), a->lo, a->hi, b->lo, b->hi, r.lo, r.hi);
    return r;
}

static void define_range(const char *name, size_t len, Range r) {
    pre.names[pre.nnames].name = name; /* the checker has limited the visible names to MAX_SYMS */
    pre.names[pre.nnames].len = len;
    pre.names[pre.nnames++].range = r;
}

/* A field never changes, so its value is known unless the loop makes the record. */
static Range field_range(const Expr *e) {
    Range r = { .ok = true };
    for (int i = 0; i < pre.nnames; i++)
        if (pre.names[i].len == e->len && memcmp(pre.names[i].name, e->s, e->len) == 0) return no_range();
    field_operand(e, r.lo);
    field_operand(e, r.hi);
    return r;
}

static Range name_range(const Expr *e) {
    for (int i = pre.nnames - 1; i >= 0; i--)
        if (pre.names[i].len == e->len && memcmp(pre.names[i].name, e->s, e->len) == 0) return pre.names[i].range;
    if (is_constant(e)) return constants(e->lo, e->hi);
    for (int i = 0; e->is_var && i < pre.nassigned; i++)
        if (pre.assigned[i].len == e->len && memcmp(pre.assigned[i].name, e->s, e->len) == 0) return no_range();
    return operand_range("ok_v_", e->s, e->len);
}

/* Whether the range r of e starts below min, or most likely will: the checker
 * may know a constant that e starts at. */
static bool starts_below(const Expr *e, const Range *r, int min) {
    return r->fixed ? r->min < min : e->lo >= INT32_MIN && e->lo < min;
}

/* Tests that the index e with range i is valid for the buffer; false if that is
 * not possible or not worth trying. */
static bool prove_index(const Expr *e, const Range *i, const char *buffer, size_t len, int in) {
    if (!i->ok || starts_below(e, i, 0)) {
        pre.open++;
        return false;
    }
    pre.proven++;
    put_at(in, "");
    put("ok_f%d &= ", pre.flag);
    if (!i->fixed && strcmp(i->lo, "INT64_C(0)") != 0) put("%s >= 0 && ", i->lo);
    put("%s < ok_n_%.*s;\n", i->hi, (int)len, buffer);
    return true;
}

/* Covers the indexes in e. If wanted, also computes the range of e itself, and
 * marks the operations in it that then cannot trap. */
static Range preflight_expr(Expr *e, bool wanted, int in) {
    Range a, b, c;
    Helper h;
    switch (e->kind) {
    case E_INT:
        return constants(e->ival, e->ival);
    case E_TEXT: case E_BOOL:
        return no_range();
    case E_VAR:
        return wanted ? name_range(e) : no_range();
    case E_INDEX:
        a = preflight_expr(e->a, true, in);
        if (prove_index(e->a, &a, e->s, e->len, in)) e->proven = pre.id;
        return constants(e->lo, e->hi);
    case E_NOT:
        preflight_expr(e->a, false, in);
        return no_range();
    case E_NEG:
        a = constants(0, 0);
        b = preflight_expr(e->a, wanted, in);
        h = H_SUB_RANGE;
        break;
    case E_IF:
        preflight_expr(e->a, false, in);
        a = preflight_expr(e->b, wanted, in);
        b = preflight_expr(e->c, wanted, in);
        h = H_JOIN_RANGE;
        break;
    case E_CALL:
        if (e->fn == B_LEN) return operand_range("ok_n_", e->args[0]->s, e->args[0]->len);
        if (e->fn == B_READ_AT || e->fn == B_WRITE_AT || e->fn == B_SYNC) {
            pre.files = true;
            return no_range();
        }
        a = preflight_expr(e->args[0], wanted, in);
        b = preflight_expr(e->args[1], wanted, in);
        h = H_MIN_RANGE;
        if (e->fn == B_MIN) { /* one upper limit is enough */
            if (!a.ok && e->args[0]->lo > INT64_MIN) a = constants(e->args[0]->lo, e->args[0]->hi);
            if (!b.ok && e->args[1]->lo > INT64_MIN) b = constants(e->args[1]->lo, e->args[1]->hi);
        } else if (e->fn == B_CLAMP) { /* min(max(x, lo), hi); x can be anything */
            c = preflight_expr(e->args[2], wanted, in);
            if (!a.ok) a = constants(e->args[0]->lo, e->args[0]->hi);
            if (wanted && b.ok && c.ok && !(a.fixed && b.fixed && c.fixed)) {
                a = combine(H_MAX_RANGE, &a, &b, in);
                return combine(H_MIN_RANGE, &a, &c, in);
            }
            return wanted ? static_range(e->lo, e->hi) : no_range();
        }
        break;
    case E_FIELD:
        return wanted ? field_range(e) : no_range();
    case E_RECORD:
    case E_FN_CALL: /* the indexes in the arguments are the caller's */
        if (e->kind == E_FN_CALL && e->callee->host) { /* like a file operation: index checks do not matter next to it */
            pre.files = true;
            return no_range();
        }
        for (int i = 0; i < e->nargs; i++) preflight_expr(e->args[i], false, in);
        return wanted ? static_range(e->lo, e->hi) : no_range();
    default: /* E_BIN */
        if (!is_arith(e->op)) wanted = false;
        a = preflight_expr(e->a, wanted, in);
        b = preflight_expr(e->b, wanted, in);
        h = e->op == T_PLUS ? H_ADD_RANGE : e->op == T_MINUS ? H_SUB_RANGE : e->op == T_STAR ? H_MUL_RANGE
          : e->op == T_SLASH ? H_DIV_RANGE : H_MOD_RANGE;
    }
    if (!wanted || e->type != TY_INT) return no_range();
    if (!a.ok || !b.ok || (a.fixed && b.fixed)) return static_range(e->lo, e->hi);
    if ((h == H_DIV_RANGE || h == H_MOD_RANGE) && starts_below(e->b, &b, 1)) return static_range(e->lo, e->hi);
    e->proven = pre.id;
    return combine(h, &a, &b, in);
}

static void preflight_block(Stmt *s, int in);

/* A loop inside the one that the preflight is for. */
static void preflight_inner(Stmt *s, int in) {
    Range a = preflight_expr(s->e, true, in), b = preflight_expr(s->e2, true, in), c = no_range(), i;
    if (s->e3) c = preflight_expr(s->e3, true, in);
    pre.nested = true;
    if (s->never) return;
    if (!a.ok || !b.ok || (a.fixed && b.fixed && (!s->e3 || c.fixed))) {
        i = static_range(s->lo, s->hi);
    } else {
        i = new_range();
        put_at(in, "");
        put("int64_t %s = 0;\n", i.hi);
        put_at(in, "");
        if (c.ok) {
            put("ok_f%d &= ok_%s(%s, %s, %s, %s, %s, %s, &%s) == OK_OK;\n", pre.flag, use(H_LAST), a.lo, a.hi, b.lo, b.hi,
                c.lo, c.hi, i.hi);
        } else {
            put("ok_f%d &= ok_%s(%s, INT64_C(1), &%s) == OK_OK;\n", pre.flag, use(H_SUB), b.hi, i.hi);
        }
        snprintf(i.lo, OPND, "%s", a.lo);
    }
    define_range(s->name, s->len, i);
    preflight_block(s->then_body, in);
    pre.nnames--;
}

static void preflight_block(Stmt *s, int in) {
    const int mark = pre.nnames;
    for (; s && !pre.files; s = s->next) {
        Range r;
        switch (s->kind) {
        case S_LET:
            r = preflight_expr(s->e, s->indexes && s->e->type == TY_INT, in);
            define_range(s->name, s->len, r);
            break;
        case S_VAR:
            preflight_expr(s->e, false, in);
            define_range(s->name, s->len, no_range());
            break;
        case S_STORE:
            r = preflight_expr(s->e, true, in);
            if (prove_index(s->e, &r, s->name, s->len, in)) s->proven = pre.id;
            preflight_expr(s->e2, false, in);
            break;
        case S_IF:
            preflight_expr(s->e, false, in);
            preflight_block(s->then_body, in);
            preflight_block(s->else_body, in);
            break;
        case S_FOR:
            preflight_inner(s, in);
            break;
        case S_WHILE:
            pre.nested = true;
            preflight_expr(s->e, false, in);
            preflight_block(s->then_body, in);
            break;
        case S_RETURN: case S_ASSIGN:
            preflight_expr(s->e, false, in);
            break;
        }
    }
    pre.nnames = mark;
}

/* Lists the names assigned in s; false if there are too many. */
static bool find_assigned(const Stmt *s) {
    for (; s; s = s->next) {
        if (!find_assigned(s->then_body) || !find_assigned(s->else_body)) return false;
        if (s->kind != S_ASSIGN) continue;
        int i = 0;
        while (i < pre.nassigned && !(pre.assigned[i].len == s->len && memcmp(pre.assigned[i].name, s->name, s->len) == 0)) i++;
        if (i == MAX_SYMS) return false;
        pre.assigned[i].name = s->name;
        pre.assigned[i].len = s->len;
        if (i == pre.nassigned) pre.nassigned++;
    }
    return true;
}

/* Writes the preflight of loop s, unless a fast copy is not worth it: then it
 * writes nothing and returns false. The operands are those of the loop; count
 * is NULL for a loop without a step. */
static bool preflight(Stmt *s, const char *start, const char *end, const char *step, const char *count, int in) {
    if (s->never || (uint64_t)s->hi - (uint64_t)s->lo < 8) return false; /* a few passes at most */
    pre.proven = pre.open = pre.nnames = pre.nassigned = 0;
    pre.nested = pre.files = false;
    if (!find_assigned(s->then_body)) return false;
    const size_t old_len = body_len;
    const int old_tmp = ntmp;
    const Used old_used = used;
    Range index = new_range();
    pre.id++;
    pre.flag = ntmp;
    put_at(in, "");
    put("bool ok_f%d = %s < %s; /* whether no index in this loop can be out of range */\n", pre.flag, start, end);
    put_at(in, "");
    put("if (ok_f%d) {\n", pre.flag);
    if (is_constant(s->e) && is_constant(s->e2) && (!s->e3 || is_constant(s->e3))) {
        index = constants(s->lo, s->hi);
    } else {
        put_at(in + 1, "");
        if (count) put("const int64_t %s = (int64_t)((uint64_t)%s + (%s - 1) * (uint64_t)%s);\n", index.hi, start, count, step);
        else put("const int64_t %s = %s - 1;\n", index.hi, end);
        put_at(in + 1, "");
        put("(void)%s;\n", index.hi);
        snprintf(index.lo, OPND, "%s", start);
    }
    define_range(s->name, s->len, index);
    preflight_block(s->then_body, in + 1);
    put_at(in, "}\n");
    if (pre.proven > 0 && !pre.files && !(pre.nested && pre.open > 0)) return true;
    body_len = old_len;
    ntmp = old_tmp;
    used = old_used;
    return false;
}

/* ---------- statements and expressions ---------- */

static void gen_expr(const Expr *e, int in, char *out);

static void gen_call(const Expr *e, int in, char *out) {
    char arg[3][OPND];
    const Expr *const *args = (const Expr *const *)e->args;
    if (e->fn == B_LEN) {
        snprintf(out, OPND, "ok_n_%.*s", (int)args[0]->len, args[0]->s);
        return;
    }
    const bool file = e->fn == B_READ_AT || e->fn == B_WRITE_AT || e->fn == B_SYNC;
    for (int i = file ? 2 : 0; i < builtins[e->fn].nargs; i++) gen_expr(args[i], in, arg[file ? i - 2 : i]);
    const int t = ++ntmp;
    const int n = file && e->fn != B_SYNC ? (int)args[1]->len : 0;
    put_at(in, "");
    switch (e->fn) {
    case B_SYNC:
        put("const int64_t ok_t%d = ok_%s(ok_v_%.*s);\n", t, use(H_SYNC), (int)args[0]->len, args[0]->s);
        break;
    case B_ADD_FITS:
        put("const bool ok_t%d = ok_%s(%s, %s);\n", t, use(H_ADD_FITS), arg[0], arg[1]);
        break;
    case B_MIN:
        if (is_small(args[0]) && is_small(args[1]))
            put("const int32_t ok_t%d = ok_%s((int32_t)%s, (int32_t)%s);\n", t, use(H_MIN32), arg[0], arg[1]);
        else
            put("const int64_t ok_t%d = ok_%s(%s, %s);\n", t, use(H_MIN), arg[0], arg[1]);
        break;
    case B_CLAMP:
        if (e->safe && is_small(args[0]) && is_small(args[1]) && is_small(args[2])) {
            put("const int32_t ok_t%d = ok_%s((int32_t)%s, (int32_t)%s, (int32_t)%s);\n", t, use(H_CLAMP32), arg[0], arg[1], arg[2]);
            break;
        }
        put("int64_t ok_t%d;\n", t);
        put_at(in, "");
        put("if ((ok_e = ok_%s(%s, %s, %s, &ok_t%d)) != OK_OK) return ok_e;\n", use(H_CLAMP), arg[0], arg[1], arg[2], t);
        break;
    default: /* read_at, write_at */
        put("int64_t ok_t%d;\n", t);
        put_at(in, "");
        put("if ((ok_e = ok_%s(ok_v_%.*s, ok_v_%.*s, ok_n_%.*s, %s, %s, &ok_t%d)) != OK_OK) return ok_e;\n",
            use(e->fn == B_READ_AT ? H_READ_AT : H_WRITE_AT), (int)args[0]->len, args[0]->s, n, args[1]->s, n, args[1]->s,
            arg[0], arg[1], t);
    }
    snprintf(out, OPND, "ok_t%d", t);
}

/* A call of an earlier function, which has the same C interface for everyone.
 * Nothing is assumed about what it does; the operands are constants, names and
 * temporaries, so it cannot change those that are already computed. A record is
 * always in a C variable, and the callee only reads it. The status of a host
 * function is not one of ours: whatever it is, if not 0, the caller gives OK_HOST. */
static void gen_fn_call(const Expr *e, int in, char *out) {
    char arg[MAX_PARAMS][OPND];
    const Fn *f = e->callee;
    for (int i = 0; i < e->nargs; i++)
        if (!is_borrowed(f->params[i].type)) gen_expr(e->args[i], in, arg[i]);
    const int t = ++ntmp;
    put_at(in, "");
    put("%sok_t%d = %s;\n", c_type(f->ret), t, is_record(f->ret) ? "{ 0 }" : "0");
    put_at(in, "");
    put(f->host ? "if (ok_host_%.*s(" : "if ((ok_e = ok_fn_%.*s(", (int)f->name.len, f->name.s);
    for (int i = 0; i < e->nargs; i++) {
        const Expr *a = e->args[i];
        if (!is_borrowed(f->params[i].type)) put("%s%s, ", is_record(f->params[i].type) ? "&" : "", arg[i]);
        else put("ok_v_%.*s, ", (int)a->len, a->s);
        if (is_buffer(f->params[i].type)) put("ok_n_%.*s, ", (int)a->len, a->s);
    }
    if (f->host) used.host = true;
    put(f->host ? "&ok_t%d) != 0) return OK_HOST;\n" : "&ok_t%d)) != OK_OK) return ok_e;\n", t);
    snprintf(out, OPND, "ok_t%d", t);
}

static void gen_literal(const Expr *e, int in, char *out) {
    char value[MAX_FIELDS][OPND];
    for (int i = 0; i < e->nargs; i++) gen_expr(e->args[i], in, value[i]);
    const int t = ++ntmp;
    put_at(in, "");
    put("const %sok_t%d = {", c_type(e->type), t);
    for (int i = 0; i < e->nargs; i++)
        put("%s .f_%.*s = %s", i ? "," : "", (int)e->record->fields[i].len, e->record->fields[i].s, value[i]);
    put(" };\n");
    snprintf(out, OPND, "ok_t%d", t);
}

/* A new temporary = a op b, where e is the operation and x and y are its
 * operands; x is NULL for a = 0. The only place that writes raw C arithmetic. */
static int gen_arith(const Expr *e, Tok op, const Expr *x, const char *a, const Expr *y, const char *b, int in) {
    static const Helper by_op[] = { H_ADD, H_SUB, H_MUL, H_DIV, H_MOD };
    const int t = ++ntmp;
    put_at(in, "");
    if (e->safe && is_small(e) && (!x || is_small(x)) && is_small(y)) {
        if (x) put("const int32_t ok_t%d = (int32_t)%s %s (int32_t)%s;\n", t, a, tok_text[op], b);
        else put("const int32_t ok_t%d = -(int32_t)%s;\n", t, b);
    } else if (e->safe || (fast && e->proven == fast && op != T_SLASH && op != T_PERCENT)) {
        /* The operands may be int32_t, but the result may not fit it. A division
         * is too slow for a check to matter, unless the divisor is a constant. */
        if (x) put("const int64_t ok_t%d = (int64_t)%s %s (int64_t)%s;\n", t, a, tok_text[op], b);
        else put("const int64_t ok_t%d = -(int64_t)%s;\n", t, b);
    } else {
        put("int64_t ok_t%d;\n", t);
        put_at(in, "");
        put("if ((ok_e = ok_%s(%s, %s, &ok_t%d)) != OK_OK) return ok_e;\n", use(by_op[op - T_PLUS]), a, b, t);
    }
    return t;
}

/* Replaces an int32_t operand by an int64_t one. */
static void widen(char *operand, int in) {
    put_at(in, "");
    put("const int64_t ok_t%d = %s;\n", ++ntmp, operand);
    snprintf(operand, OPND, "ok_t%d", ntmp);
}

/* Emits the statements that compute e and writes the operand holding its
 * value to out. Operators become one statement each, in evaluation order, so
 * that a runtime error can return early and and/or can skip their right side.
 * Arithmetic and buffer accesses go through the checked helpers, except where
 * a range or a preflight has proven that the check cannot fail. An operand
 * naming a var stays valid for the whole expression because only statements
 * assign. Int operands can be int32_t or int64_t. */
static void gen_expr(const Expr *e, int in, char *out) {
    char a[OPND], b[OPND];
    const char *cast = "";
    int t;
    switch (e->kind) {
    case E_INT:
        int_constant(e->ival, out);
        return;
    case E_BOOL:
        snprintf(out, OPND, "%s", e->ival ? "true" : "false");
        return;
    case E_VAR:
        snprintf(out, OPND, "ok_v_%.*s", (int)e->len, e->s);
        return;
    case E_TEXT:
        t = ++ntmp;
        put_at(in, "");
        put("const char *const ok_t%d = ", t);
        put_text(e->s, e->len);
        put(";\n");
        break;
    case E_NEG:
        gen_expr(e->a, in, a);
        t = gen_arith(e, T_MINUS, NULL, "INT64_C(0)", e->a, a, in);
        break;
    case E_NOT:
        gen_expr(e->a, in, a);
        t = ++ntmp;
        put_at(in, "");
        put("const bool ok_t%d = !%s;\n", t, a);
        break;
    case E_IF: /* only the selected branch is evaluated */
        gen_expr(e->a, in, a);
        t = ++ntmp;
        if (e->type == TY_INT && is_small(e)) cast = "(int32_t)";
        put_at(in, "");
        put("%sok_t%d;\n", *cast ? "int32_t " : c_type(e->type), t);
        put_at(in, "");
        put("if (%s) {\n", a);
        gen_expr(e->b, in + 1, b);
        put_at(in + 1, "");
        put("ok_t%d = %s%s;\n", t, cast, b);
        put_at(in, "} else {\n");
        gen_expr(e->c, in + 1, b);
        put_at(in + 1, "");
        put("ok_t%d = %s%s;\n", t, cast, b);
        put_at(in, "}\n");
        break;
    case E_INDEX:
        gen_expr(e->a, in, a);
        t = ++ntmp;
        put_at(in, "");
        if (fast && e->proven == fast) {
            put("const int32_t ok_t%d = ok_v_%.*s[%s];\n", t, (int)e->len, e->s, a);
            break;
        }
        put("int64_t ok_t%d;\n", t);
        put_at(in, "");
        put("if ((ok_e = ok_%s(ok_v_%.*s, ok_n_%.*s, %s, &ok_t%d)) != OK_OK) return ok_e;\n",
            use(e->buf == TY_BYTES ? H_GET_U8 : H_GET_I16), (int)e->len, e->s, (int)e->len, e->s, a, t);
        break;
    case E_CALL:
        gen_call(e, in, out);
        return;
    case E_FN_CALL:
        gen_fn_call(e, in, out);
        return;
    case E_FIELD:
        field_operand(e, out);
        return;
    case E_RECORD:
        gen_literal(e, in, out);
        return;
    default: /* E_BIN */
        gen_expr(e->a, in, a);
        if (e->op == T_AND || e->op == T_OR) {
            t = ++ntmp;
            put_at(in, "");
            put("bool ok_t%d = %s;\n", t, a);
            put_at(in, "");
            put("if (%sok_t%d) {\n", e->op == T_AND ? "" : "!", t);
            gen_expr(e->b, in + 1, b);
            put_at(in + 1, "");
            put("ok_t%d = %s;\n", t, b);
            put_at(in, "}\n");
            break;
        }
        gen_expr(e->b, in, b);
        if (is_arith(e->op)) {
            t = gen_arith(e, e->op, e->a, a, e->b, b, in);
            break;
        }
        if (e->a->type == TY_INT && is_small(e->a) && is_small(e->b)) { /* comparisons */
            cast = "(int32_t)";
        } else if (e->a->type == TY_INT) { /* C compilers warn about an int32_t and a constant beyond it */
            if (is_small(e->a) && e->b->kind == E_INT) widen(a, in);
            if (is_small(e->b) && e->a->kind == E_INT) widen(b, in);
        }
        t = ++ntmp;
        put_at(in, "");
        if (e->a->type == TY_TEXT) put("const bool ok_t%d = strcmp(%s, %s) %s 0;\n", t, a, b, tok_text[e->op]);
        else put("const bool ok_t%d = %s%s %s %s%s;\n", t, cast, a, tok_text[e->op], cast, b);
    }
    snprintf(out, OPND, "ok_t%d", t);
}

static void gen_block(Stmt *s, int in);

/* One copy of a loop. */
static void gen_loop(Stmt *s, const char *start, const char *end, const char *step, const char *count, int in) {
    const int n = (int)s->len;
    put_at(in, "");
    if (count) { /* counting passes: the index itself never goes past the last value */
        const int k = ++ntmp;
        put("for (uint64_t ok_k%d = 0; ok_k%d < %s; ok_k%d++) {\n", k, k, count, k);
        put_at(in + 1, "");
        put("const int64_t ok_v_%.*s = (int64_t)((uint64_t)%s + ok_k%d * (uint64_t)%s);\n", n, s->name, start, k, step);
        put_at(in + 1, "");
        put("(void)ok_v_%.*s;\n", n, s->name);
    } else {
        put("for (int64_t ok_v_%.*s = %s; ok_v_%.*s < %s; ok_v_%.*s++) {\n", n, s->name, start, n, s->name, end, n, s->name);
    }
    gen_block(s->then_body, in + 1);
    put_at(in, "}\n");
}

/* start, bound and by are the operands of the start, the end and the step. The
 * loop uses copies because its body may assign a var that they name. */
static void gen_for(Stmt *s, const char *start, const char *bound, const char *by, int in) {
    char from[OPND], end[OPND], step[OPND] = "", count_name[OPND], *count = NULL;
    snprintf(from, OPND, "%s", start);
    snprintf(end, OPND, "ok_t%d", ++ntmp);
    put_at(in, "");
    put("const int64_t %s = %s;\n", end, bound);
    if (s->e3 && !(s->e3->kind == E_INT && s->e3->ival == 1)) {
        count = count_name;
        snprintf(from, OPND, "ok_t%d", ++ntmp);
        snprintf(step, OPND, "ok_t%d", ++ntmp);
        snprintf(count, OPND, "ok_t%d", ++ntmp);
        put_at(in, "");
        put("const int64_t %s = %s, %s = %s;\n", from, start, step, by);
        if (s->e3->lo <= 0) {
            used.step = true;
            put_at(in, "");
            put("if (%s <= 0) return OK_STEP;\n", step);
        }
        put_at(in, "");
        put("const uint64_t %s = ok_%s(%s, %s, %s);\n", count, use(H_COUNT), from, end, step);
    }
    if (fast || checked || !preflight(s, from, end, step, count, in)) {
        gen_loop(s, from, end, step, count, in);
        return;
    }
    put_at(in, "");
    put("if (ok_f%d) {\n", pre.flag);
    fast = pre.id;
    gen_loop(s, from, end, step, count, in + 1);
    fast = 0;
    put_at(in, "} else {\n");
    checked = true;
    gen_loop(s, from, end, step, count, in + 1);
    checked = false;
    put_at(in, "}\n");
}

/* The condition is a series of statements. Without a controlling expression, C
 * compilers cannot assume that the loop ends. */
static void gen_while(Stmt *s, int in) {
    char condition[OPND];
    put_at(in, "for (;;) {\n");
    gen_expr(s->e, in + 1, condition);
    put_at(in + 1, "");
    put("if (!%s) break;\n", condition);
    gen_block(s->then_body, in + 1);
    put_at(in, "}\n");
}

static void gen_store(const Stmt *s, const char *index, const char *value, int in) {
    const int n = (int)s->len, lo = elem[s->type].lo, hi = elem[s->type].hi;
    if (!fast || s->proven != fast) {
        put_at(in, "");
        put("if ((ok_e = ok_%s(ok_v_%.*s, ok_n_%.*s, %s, %s)) != OK_OK) return ok_e;\n",
            use(s->type == TY_BYTES ? H_PUT_U8 : H_PUT_I16), n, s->name, n, s->name, index, value);
        return;
    }
    if (s->e2->lo < lo || s->e2->hi > hi) {
        put_at(in, "");
        put("if (%s < %d || %s > %d) return OK_NARROW;\n", value, lo, value, hi);
    }
    put_at(in, "");
    put("ok_v_%.*s[%s] = (%s)%s;\n", n, s->name, index, elem[s->type].c, value);
}

static void gen_block(Stmt *s, int in) {
    char v[OPND], w[OPND], x[OPND];
    for (; s; s = s->next) {
        const int n = (int)s->len;
        if (s->kind == S_WHILE) {
            gen_while(s, in);
            continue;
        }
        gen_expr(s->e, in, v);
        if (s->e2) gen_expr(s->e2, in, w);
        if (s->e3) gen_expr(s->e3, in, x);
        switch (s->kind) {
        case S_LET: case S_VAR:
            put_at(in, "");
            if (s->kind == S_LET && s->e->type == TY_INT && is_small(s->e))
                put("const int32_t ok_v_%.*s = (int32_t)%s;\n", n, s->name, v);
            else
                put("%s%sok_v_%.*s = %s;\n", c_type(s->e->type), s->kind == S_LET ? "const " : "", n, s->name, v);
            put_at(in, "");
            put("(void)ok_v_%.*s;\n", n, s->name);
            break;
        case S_RETURN:
            put_at(in, "");
            put("*ok_out = %s;\n", v);
            put_at(in, "return OK_OK;\n");
            break;
        case S_IF:
            put_at(in, "");
            put("if (%s) {\n", v);
            gen_block(s->then_body, in + 1);
            if (s->has_else) {
                put_at(in, "} else {\n");
                gen_block(s->else_body, in + 1);
            }
            put_at(in, "}\n");
            break;
        case S_ASSIGN:
            put_at(in, "");
            put("ok_v_%.*s = %s;\n", n, s->name, v);
            break;
        case S_STORE:
            gen_store(s, v, w, in);
            break;
        case S_FOR:
            gen_for(s, v, w, x, in);
            break;
        case S_WHILE: /* done above */
            break;
        }
    }
}

/* ---------- C file and header ---------- */

static void print_signature(const Fn *f) { printf("%sfn %s -> %s", f->host ? "host " : "", f->usage, type_name(f->ret)); }

static void print_c_signature(const Fn *f) {
    printf("int ok_%s_%.*s(", f->host ? "host" : "fn", (int)f->name.len, f->name.s);
    for (int i = 0; i < f->nparams; i++) {
        const Sym *p = &f->params[i];
        if (is_record(p->type)) printf("const %s*ok_p_%.*s, ", c_type(p->type), (int)p->len, p->name);
        else printf("%sok_v_%.*s, ", c_type(p->type), (int)p->len, p->name);
        if (is_buffer(p->type)) printf("int64_t ok_n_%.*s, ", (int)p->len, p->name);
    }
    printf("%s*ok_out)", c_type(f->ret));
}

/* The C types of the records. The host can include the headers of several files,
 * and -include one ahead of the emitted C, so each type is defined only once.
 * Two files can declare the same record, but not one name with other fields. */
static void print_records(void) {
    for (const Record *r = records; r < records + nrecords; r++) {
        printf("/* record %s */\n#ifndef OK_REC_%s\n#define OK_REC_%s 0x%016" PRIx64 "u\ntypedef struct {\n", r->usage,
               r->type_name, r->type_name, r->shape);
        for (int i = 0; i < r->nfields; i++)
            printf("    %sf_%.*s;\n", c_type(r->types[i]), (int)r->fields[i].len, r->fields[i].s);
        printf("} ok_rec_%s;\n#elif OK_REC_%s != 0x%016" PRIx64 "u\n", r->type_name, r->type_name, r->shape);
        printf("#error \"another OkLang file declares record %s with other fields\"\n#endif\n\n", r->type_name);
    }
}

/* A signature as a comment, and the C declaration. */
static void print_declaration(const Fn *f) {
    printf("\n/* ");
    print_signature(f);
    puts(" */");
    print_c_signature(f);
    puts(";");
}

static bool has_host(void) { /* a host function */
    for (const Fn *f = fns; f < fns + nfns; f++)
        if (f->host) return true;
    return false;
}

/* What the C program has to define. The type is never complete here. */
static void print_host(void) {
    if (!host_type) return;
    puts("/* The context of the C program behind a Host. Never NULL; only passed on. */\ntypedef struct ok_host ok_host;\n");
    if (!has_host()) return;
    puts("/* The C program defines these. Each returns 0 and stores the result in *ok_out. Any\n"
         " * other status stops the function that called it, which then returns 8 (OK_HOST). */");
    for (const Fn *f = fns; f < fns + nfns; f++)
        if (f->host) print_declaration(f);
    puts("");
}

/* The include guard names the interface, not only the file, so that it never
 * hides a different one. */
static void emit_header(void) {
    uint64_t h = HASH_START;
    for (const Record *r = records; r < records + nrecords; r++) h = hash(h, r->usage);
    for (const Fn *f = fns; f < fns + nfns; f++) h = hash(hash(hash(h, f->host ? "host " : ""), f->usage), type_name(f->ret));
    puts("/* Generated by OkLang (ok header). Do not edit. */");
    for (int i = 0; i < 2; i++)
        printf("#%s OK_H_%.*s_%016" PRIx64 "\n", i ? "define" : "ifndef", (int)fn->name.len, fn->name.s, h);
    puts("\n#include <stdbool.h>\n#include <stdint.h>\n\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n");
    print_records();
    print_host();
    puts("/* Each function returns 0 and stores the result in *ok_out, or returns another\n"
         " * status and leaves *ok_out untouched. ok_n_ is a length in elements. */");
    for (const Fn *f = fns; f < fns + nfns; f++)
        if (!f->host) print_declaration(f);
    puts("\n#ifdef __cplusplus\n}\n#endif\n#endif");
}

static bool has_borrowed(const Fn *f) { /* a Bytes, Samples, File or Host parameter */
    for (int i = 0; i < f->nparams; i++)
        if (is_borrowed(f->params[i].type)) return true;
    return false;
}

static bool has_record(const Fn *f) { /* as a parameter or as the result */
    for (int i = 0; i < f->nparams; i++)
        if (is_record(f->params[i].type)) return true;
    return is_record(f->ret);
}

static void print_function(const Fn *f) {
    print_c_signature(f);
    puts(";\n");
    print_c_signature(f);
    puts(" {");
    puts("    int ok_e = OK_OK; /* status of the last checked operation */\n    (void)ok_e;");
    for (int i = 0; i < f->nparams; i++) {
        const int len = (int)f->params[i].len;
        if (is_record(f->params[i].type))
            printf("    const %sok_v_%.*s = *ok_p_%.*s;\n", c_type(f->params[i].type), len, f->params[i].name, len,
                   f->params[i].name);
        printf("    (void)ok_v_%.*s;\n", len, f->params[i].name);
        if (is_buffer(f->params[i].type)) printf("    (void)ok_n_%.*s;\n", (int)f->params[i].len, f->params[i].name);
    }
    fwrite(body + f->code, 1, f->code_len, stdout);
    puts("}");
}

/* For the last function, which is the current one. */
static void emit_main(void) {
    bool int_param = false;
    for (int i = 0; i < fn->nparams; i++)
        if (fn->params[i].type == TY_INT) int_param = true;
    puts("\n/* Command-line wrapper: one argument per parameter. -DOK_NO_MAIN leaves it out. */");
    puts("#ifndef OK_NO_MAIN");
    if (int_param)
        puts("static bool ok_parse_int(const char *s, int64_t *r) {\n"
             "    const bool neg = *s == '-';\n"
             "    int64_t v = 0; /* accumulated as a negative number: its range is larger */\n"
             "    if (neg) s++;\n"
             "    if (*s == '\\0') return false;\n"
             "    for (; *s; s++) {\n"
             "        if (*s < '0' || *s > '9') return false;\n"
             "        const int d = *s - '0';\n"
             "        if (v < (INT64_MIN + d) / 10) return false;\n"
             "        v = v * 10 - d;\n"
             "    }\n"
             "    if (!neg && v == INT64_MIN) return false;\n"
             "    *r = neg ? v : -v;\n"
             "    return true;\n"
             "}\n");
    puts("int main(int argc, char **argv) {");
    printf("    if (argc != %d) {\n        fprintf(stderr, \"usage: %%s", fn->nparams + 1);
    for (int i = 0; i < fn->nparams; i++)
        printf(" <%.*s: %s>", (int)fn->params[i].len, fn->params[i].name, type_name(fn->params[i].type));
    puts("\\n\", argc > 0 ? argv[0] : \"prog\");\n        return 2;\n    }");
    for (int i = 0; i < fn->nparams; i++) {
        int n = i + 1, len = (int)fn->params[i].len;
        const char *name = fn->params[i].name;
        switch (fn->params[i].type) {
        case TY_INT:
            printf("    int64_t ok_a%d;\n    if (!ok_parse_int(argv[%d], &ok_a%d)) {\n", n, n, n);
            printf("        fprintf(stderr, \"error: argument %d (%.*s) must be an Int in the 64-bit range, got '%%s'\\n\", argv[%d]);\n",
                   n, len, name, n);
            puts("        return 2;\n    }");
            break;
        case TY_BOOL:
            printf("    const bool ok_a%d = strcmp(argv[%d], \"true\") == 0;\n", n, n);
            printf("    if (!ok_a%d && strcmp(argv[%d], \"false\") != 0) {\n", n, n);
            printf("        fprintf(stderr, \"error: argument %d (%.*s) must be true or false, got '%%s'\\n\", argv[%d]);\n",
                   n, len, name, n);
            puts("        return 2;\n    }");
            break;
        case TY_TEXT:
            printf("    const char *const ok_a%d = argv[%d];\n", n, n);
            break;
        default: /* borrowed: emit_file leaves the wrapper out */
            break;
        }
    }
    printf("    %sresult;\n    const int status = ok_fn_%.*s(", c_type(fn->ret), (int)fn->name.len, fn->name.s);
    for (int i = 0; i < fn->nparams; i++) printf("ok_a%d, ", i + 1);
    puts("&result);\n"
         "    if (status != OK_OK) {\n"
         "        fprintf(stderr, \"runtime error: %s\\n\", status == OK_OVERFLOW ? \"Int overflow\"");
    if (used.step) puts("                : status == OK_STEP ? \"loop step is not positive\"");
    if (used.clamp) puts("                : status == OK_CLAMP ? \"clamp with lo above hi\"");
    puts("                : \"division by zero\");\n"
         "        return 3;\n"
         "    }");
    if (fn->ret == TY_INT) puts("    printf(\"%\" PRId64 \"\\n\", result);");
    else if (fn->ret == TY_BOOL) puts("    puts(result ? \"true\" : \"false\");");
    else puts("    printf(\"%s\\n\", result);");
    puts("    return fflush(stdout) == 0 ? 0 : 1;\n}\n#endif");
}

/* The builtin functions of gcc and clang do the check and the operation in one
 * step, without the division that the portable check of a product needs. That an
 * overflow is unlikely must be said: gcc otherwise takes the code after a series
 * of checks for rarely used and makes it small instead of fast. The portable C of
 * the helper stays in the file, for other C compilers. */
static void print_helper(Helper h) {
    static const char *const builtin[] = { "add", "sub", "mul" }; /* H_ADD, H_SUB, H_MUL */
    static bool defined;
    const char *code = helpers[h].code;
    if (!OKLANG_OPTIMIZE || h > H_MUL) {
        puts(code);
        return;
    }
    if (!defined)
        puts("/* Checked arithmetic. Other C compilers, and -DOK_NO_BUILTINS, get portable C that does the same. */\n"
             "#if defined(__LP64__) && (defined(__clang__) || (defined(__GNUC__) && __GNUC__ >= 5)) && !defined(OK_NO_BUILTINS)\n"
             "#define OK_BUILTINS\n#endif\n");
    defined = true;
    const char *check = strchr(code, '\n') + 1, *end = strstr(check, "    return OK_OK;\n");
    printf("%.*s#ifdef OK_BUILTINS\n    int64_t v;\n    if (__builtin_expect(__builtin_%s_overflow(a, b, &v), 0)) return OK_OVERFLOW;\n"
           "    *r = v;\n#else\n%.*s#endif\n%s\n", (int)(check - code), code, builtin[h], (int)(end - check), check, end);
}

static void emit_file(void) {
    bool borrowed = false;
    for (Fn *f = fns; f < fns + nfns; f++) {
        if (has_borrowed(f)) borrowed = true;
        f->code = body_len;
        gen_block(f->body, 1);
        f->code_len = body_len - f->code;
    }
    const bool files = used.helper[H_READ_AT] || used.helper[H_WRITE_AT] || used.helper[H_SYNC];
    puts("/* Generated by OkLang (ok emit). Do not edit. */");
    for (const Fn *f = fns; f < fns + nfns; f++) {
        printf("/* ");
        print_signature(f);
        puts(" */");
    }
    if (files)
        puts("#ifndef _POSIX_C_SOURCE\n#define _POSIX_C_SOURCE 200809L /* pread, pwrite, fsync */\n#endif\n"
             "#ifndef _FILE_OFFSET_BITS\n#define _FILE_OFFSET_BITS 64\n#endif\n"
             "#include <errno.h>\n#include <sys/types.h>\n#include <unistd.h>");
    puts("#include <inttypes.h>\n#include <stdbool.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n");
    puts("#define OK_OK 0\n#define OK_OVERFLOW 1\n#define OK_DIV_ZERO 2");
    if (borrowed)
        puts("#define OK_INDEX 3    /* buffer index out of range */\n"
             "#define OK_NARROW 4   /* value does not fit the buffer element */\n"
             "#define OK_TRANSFER 5 /* offset or count of read_at or write_at out of range */");
    if (used.step) puts("#define OK_STEP 6     /* loop step is not positive */");
    if (used.clamp) puts("#define OK_CLAMP 7    /* clamp with lo above hi */");
    if (used.host) puts("#define OK_HOST 8     /* a function of the C program failed */");
    puts("");
    if (files) puts("_Static_assert(sizeof(off_t) == 8, \"OkLang needs 64-bit file offsets\");\n");
    for (int h = 0; h < NHELPERS; h++)
        if (used.helper[h]) print_helper((Helper)h);
    print_records();
    print_host();
    puts(nfns == 1 ? "/* The function itself. Returns OK_OK and stores the result in *ok_out, or"
                   : "/* The functions. Each returns OK_OK and stores the result in *ok_out, or");
    puts(borrowed || used.step || used.clamp || used.host
                  ? " * returns another OK_ code and leaves *ok_out untouched; elements and file\n"
                    " * data written before that stay written. ok_n_ is a length in elements. */"
                  : " * returns OK_OVERFLOW / OK_DIV_ZERO and leaves *ok_out untouched. */");
    for (const Fn *f = fns; f < fns + nfns; f++) {
        if (f->host) continue;
        if (f > fns) puts("");
        print_function(f);
    }
    if (has_host())
        puts("\n/* No command-line wrapper: only native code can define the host functions. */");
    else if (has_borrowed(fn))
        puts("\n/* No command-line wrapper: only native code can pass Bytes, Samples and File. */");
    else if (has_record(fn))
        puts("\n/* No command-line wrapper: only native code can pass and receive records. */");
    else
        emit_main();
}

/* ---------- driver ---------- */

int main(int argc, char **argv) {
    const char *cmd = argc == 3 ? argv[1] : "";
    size_t n = strlen(cmd);
    if (n > 3 && strcmp(cmd + n - 3, "-v1") == 0) { /* check-v1, emit-v1 */
        v1 = true;
        n -= 3;
    }
    const bool emit = n == 4 && memcmp(cmd, "emit", 4) == 0;
    const bool header = !v1 && strcmp(cmd, "header") == 0;
    if (!emit && !header && !(n == 5 && memcmp(cmd, "check", 5) == 0)) {
        fputs("usage: ok check FILE.ok\n"
              "       ok emit FILE.ok > FILE.c\n"
              "       ok header FILE.ok > FILE.h\n"
              "       ok check-v1 FILE.ok, ok emit-v1 FILE.ok   (language v0.1 rules)\n", stderr);
        return 2;
    }
    parse_program(argv[2]);
    check_file();
    if (emit) {
        emit_file();
    } else if (header) {
        emit_header();
    } else {
        print_signature(fn);
        putchar('\n');
    }
    if (fflush(stdout) != 0 || ferror(stdout)) {
        fputs("ok: cannot write the output\n", stderr);
        return 1;
    }
    return 0;
}
