/* ok.c - OkLang proof of concept: a file of typed functions -> C11.
 *
 * Pipeline: read -> lex + parse -> type check -> emit. Nothing is emitted
 * until the whole program has passed the checker. The first error is reported as
 * FILE:LINE:COL and ends the process. Memory is not freed, except the operands of
 * a statement that has been written: the compiler is a short-lived process working
 * on a few small files.
 *
 * User text never reaches the C output raw: names get an ok_ prefix, Int
 * literals are re-printed from their value and Text literals are re-escaped.
 *
 * The words added after v0.2 (var, for, in, step, record, use, host, while, const,
 * break, continue, drop, Bytes, Samples, File, Host and the built-in function names)
 * are recognized by position and are not reserved, so every older program keeps its
 * meaning.
 *
 * A function can call the ones before it in the file, and nothing else besides
 * the built-in functions. So a call is resolved while it is parsed, there is no
 * recursion, and the C functions need no declarations ahead of their use. The
 * same goes for records: a type or a literal names one that is declared above it. A
 * constant is computed when it is parsed, and each use of it below becomes a literal.
 *
 * A file can use the functions, records and constants of other files, its modules (see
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
#define MAX_CONSTS 1024   /* constants in a file */
#define MAX_ALL_CONSTS 4096
#define MAX_FIELDS 64     /* fields in a record */
#define MAX_DEPTH 100     /* nesting of blocks and expressions */
#define MAX_SYMS 1024     /* names visible at once */
#define MAX_ASSIGNED 1024 /* names that a loop assigns, for it to get a preflight */
#define MAX_ARGS 4        /* arguments of a built-in function */
#define INT_RANGE_MSG "Int literal is out of range (the largest Int is 9223372036854775807)"

#if defined(__GNUC__) || defined(__clang__) /* parameter f is a format for printf, a is the first argument for it */
#define FORMAT(f, a) __attribute__((format(printf, f, a)))
#else
#define FORMAT(f, a)
#endif

/* ---------- diagnostics ---------- */

static const char *g_path;

FORMAT(3, 4)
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

/* ---------- memory ---------- */

static void *alloc(size_t n) {
    void *p = calloc(1, n);
    if (!p) fail_file("out of memory");
    return p;
}

static void *resize(void *p, size_t n) {
    p = realloc(p, n);
    if (!p) fail_file("out of memory");
    return p;
}

/* A table grows in blocks that never move, because the syntax tree points into them.
 * It has no limit itself: the parser has one for everything, with a message. */
#define BLOCK 16
typedef struct {
    size_t size;        /* of an entry */
    int count, nblocks;
    char **blocks;
} Table;
#define TABLE(type) { .size = sizeof(type) }

static void *entry(const Table *t, int i) { return t->blocks[i / BLOCK] + (size_t)(i % BLOCK) * t->size; }

/* The place for one more entry, all zero in a table that has only grown. The
 * table has it once count goes up; before that, nobody finds it. */
static void *new_entry(Table *t) {
    if (t->count == t->nblocks * BLOCK) {
        t->blocks = resize(t->blocks, (size_t)(t->nblocks + 1) * sizeof *t->blocks);
        t->blocks[t->nblocks++] = alloc(BLOCK * t->size);
    }
    return entry(t, t->count);
}

/* Text of any length that is written piece by piece. */
typedef struct {
    char *s;
    size_t len, cap;
} Buf;

FORMAT(2, 0)
static void vadd(Buf *b, const char *fmt, va_list ap) {
    for (;;) {
        va_list again;
        va_copy(again, ap);
        const int n = vsnprintf(b->s ? b->s + b->len : NULL, b->cap - b->len, fmt, again);
        va_end(again);
        if (n < 0) fail_file("cannot format the output");
        if ((size_t)n < b->cap - b->len) {
            b->len += (size_t)n;
            return;
        }
        b->cap = 2 * b->cap + (size_t)n + 64;
        b->s = resize(b->s, b->cap);
    }
}

FORMAT(2, 3)
static void add(Buf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vadd(b, fmt, ap);
    va_end(ap);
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
    T_DOT, /* v0.6 */
    T_AND_BITS, T_OR_BITS, T_XOR, T_SHL, T_SHR, T_FLIP /* v0.8; T_AND_BITS..T_SHR have two operands */
} Tok;

static const char *const tok_text[] = {
    "end of file", "name", "Int literal", "Text literal",
    "fn", "let", "if", "then", "else", "return", "true", "false", "and", "or", "not",
    "Int", "Text", "Bool",
    "(", ")", "{", "}", ",", ":", ";", "->",
    "=", "==", "!=", "<", "<=", ">", ">=",
    "+", "-", "*", "/", "%",
    "[", "]", "..", ".",
    "&", "|", "^", "<<", ">>", "~"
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
static bool is_bits(Tok k) { return k >= T_AND_BITS && k <= T_SHR; }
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
    case '<': if (d == '=') { pos++; return T_LE; } if (d == '<' && !v1) { pos++; return T_SHL; } return T_LT;
    case '>': if (d == '=') { pos++; return T_GE; } if (d == '>' && !v1) { pos++; return T_SHR; } return T_GT;
    case '!': if (d == '=') { pos++; return T_NE; } fail(line, col, "unexpected '!'; use 'not'");
    case '/': if (d == '*') fail(line, col, "block comments are not supported; use //"); return T_SLASH;
    case '&': if (v1 || d == '&') fail(line, col, "unexpected '&'; use 'and'"); return T_AND_BITS;
    case '|': if (v1 || d == '|') fail(line, col, "unexpected '|'; use 'or'"); return T_OR_BITS;
    case '^': if (!v1) return T_XOR; break;
    case '~': if (!v1) return T_FLIP; break;
    case '\'': fail(line, col, "unexpected \"'\"; Text literals use double quotes");
    default: break;
    }
    if (c >= 0x80) fail(line, col, "non-ASCII character outside a Text literal or comment");
    if (c < 0x20 || c == 0x7f) fail(line, col, "invalid control character (byte 0x%02X)", c);
    fail(line, col, "unexpected character '%c'", c);
}

/* The value of a digit in this base, or -1. */
static int digit(unsigned char c, unsigned base) {
    const int v = is_digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    return v < (int)base ? v : -1;
}

/* Decimal digits, or 0x and hexadecimal ones. Only a decimal literal can be 2^63, for a '-' before it. */
static void lex_int(size_t start) {
    const bool hex = !v1 && src[pos] == '0' && pos + 1 < src_len && src[pos + 1] == 'x';
    const unsigned base = hex ? 16 : 10;
    uint64_t v = 0;
    bool big = false;
    if (hex) pos += 2;
    const size_t first = pos;
    for (; pos < src_len && digit(src[pos], base) >= 0; pos++) {
        const unsigned d = (unsigned)digit(src[pos], base);
        if (v > (UINT64_MAX - d) / base) big = true;
        else v = v * base + d;
    }
    const int at = col + (int)(pos - start);
    if (pos == first) fail(line, at, "expected a hexadecimal digit after '0x'");
    if (pos < src_len && src[pos] == '.' && pos + 1 < src_len && is_digit(src[pos + 1]))
        fail(line, at, "Int literals have no decimal point; there are no fractional numbers");
    if (pos < src_len && is_word(src[pos]))
        fail(line, at, "unexpected '%c' in Int literal (%s digits only)", src[pos], hex ? "hexadecimal" : "decimal");
    if (big || v > (uint64_t)INT64_MAX + !hex) fail(line, col, INT_RANGE_MSG);
    tok.kind = T_INT;
    tok.num = v;
    tok.len = pos - start;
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
        lex_int(start);
    } else if (c == '"') {
        lex_text(start);
    } else {
        tok.kind = lex_punct(c);
        tok.len = pos - start;
    }
    col += (int)(pos - start); /* every token is on one line */
}

/* ---------- syntax tree ---------- */

/* C functions that the generated one can call; their text is in "helpers" below. */
typedef enum {
    H_ADD, H_SUB, H_MUL, H_DIV, H_MOD, H_ADD_FITS, H_MIN, H_MIN32, H_CLAMP, H_CLAMP32, H_COUNT, H_LAST,
    H_GET_U8, H_GET_I16, H_PUT_U8, H_PUT_I16, H_READ_AT, H_WRITE_AT, H_SYNC,
    H_ADD_RANGE, H_SUB_RANGE, H_MUL_RANGE, H_DIV_RANGE, H_MOD_RANGE, H_MIN_RANGE, H_MAX_RANGE, H_JOIN_RANGE,
    H_SIGNED, H_SHIFT_DOWN, H_SHL, H_SHR,
    NHELPERS
} Helper;

/* Every type exists once, so types are compared by address. Those of the language
 * are the ty_ constants, those that a program makes are in the table 'types'.
 *
 * Bytes, Samples and File are borrowed: only a parameter can have such a type,
 * and only indexing and calls accept it. So is Host, which only calls accept.
 *
 * TK_STORED is the form of a value in memory. No expression has such a type: an
 * element is read as a 'value', and has to fit lo..hi when it is stored.
 *
 * TK_NONE is the result of a function without one. A call of it is a statement. */
typedef enum { TK_INT, TK_TEXT, TK_BOOL, TK_RECORD, TK_BUFFER, TK_FILE, TK_HOST, TK_STORED, TK_NONE } TypeKind;

typedef struct Type {
    TypeKind kind;
    const char *name;
    const char *c;               /* the C type, up to the name that it declares */
    const struct Record *record; /* TK_RECORD */
    const struct Type *elem;     /* TK_BUFFER: the TK_STORED type of its elements */
    const struct Type *value;    /* these are for TK_STORED */
    const char *cast;
    int64_t lo, hi;
    Helper get, put;             /* checked access to an element */
} Type;

static const Type ty_int = { .kind = TK_INT, .name = "Int", .c = "int64_t " };
static const Type ty_text = { .kind = TK_TEXT, .name = "Text", .c = "const char *" };
static const Type ty_bool = { .kind = TK_BOOL, .name = "Bool", .c = "bool " };
static const Type ty_u8 = { .kind = TK_STORED, .name = "U8", .value = &ty_int, .cast = "(uint8_t)", .lo = 0, .hi = 255,
                            .get = H_GET_U8, .put = H_PUT_U8 };
static const Type ty_i16 = { .kind = TK_STORED, .name = "I16", .value = &ty_int, .cast = "(int16_t)", .lo = -32768, .hi = 32767,
                             .get = H_GET_I16, .put = H_PUT_I16 };
static const Type ty_bytes = { .kind = TK_BUFFER, .name = "Bytes", .c = "uint8_t *", .elem = &ty_u8 };
static const Type ty_samples = { .kind = TK_BUFFER, .name = "Samples", .c = "int16_t *", .elem = &ty_i16 };
static const Type ty_file = { .kind = TK_FILE, .name = "File", .c = "int " };
static const Type ty_host = { .kind = TK_HOST, .name = "Host", .c = "ok_host *" };
static const Type ty_none = { .kind = TK_NONE, .name = "" };

static Table types = TABLE(Type);

static bool is_buffer(const Type *t) { return t->kind == TK_BUFFER; }
static bool is_record(const Type *t) { return t->kind == TK_RECORD; }
static bool is_borrowed(const Type *t) { return is_buffer(t) || t->kind == TK_FILE || t->kind == TK_HOST; }

/* A file of the program. The given one is the first. */
typedef struct {
    const char *name;   /* NAME, for the file NAME.ok */
    const char *path;
    Table uses;         /* of const Module *: those that it names, and no others, are visible in it */
    int nfns, nrecords, nconsts;
    bool loaded;        /* false while it, or a module that it uses, is parsed */
} Module;

static Table modules = TABLE(Module);
static Module *module;  /* the current one */

static bool is_visible(const Module *m) {
    for (int i = 0; i < module->uses.count; i++)
        if (*(const Module **)entry(&module->uses, i) == m) return true;
    return m == module;
}

/* A field of a record, or a parameter of a function. */
typedef struct {
    Token name;
    const Type *type;
} Member;

static Member *member(const Table *t, int i) { return entry(t, i); }
static void add_member(Table *t, Token name, const Type *type) {
    *(Member *)new_entry(t) = (Member){ name, type };
    t->count++;
}

/* A record is a flat value that never changes. */
typedef struct Record {
    Token name;
    Table fields;          /* of Member: Int or Bool */
    const Type *type;
    const char *usage;     /* NAME { FIELD: TYPE, ... } */
    uint64_t shape;        /* hash of the usage */
    const Module *module;  /* where it is declared */
} Record;

static Table records = TABLE(Record);
static Record *record_at(int i) { return entry(&records, i); }

/* A program can have functions with the names of those from B_NEW on. They came with v0.8, and
 * where such a function is visible, the name means it and not the built-in one. */
typedef enum { B_LEN, B_READ_AT, B_WRITE_AT, B_SYNC, B_ADD_FITS, B_MIN, B_CLAMP, B_WRAP_ADD, B_WRAP_MUL, NBUILTINS } Builtin;
#define B_NEW B_WRAP_ADD
static const struct {
    const char *name, *usage;
    const Type *result;
    int nargs;
    const Type *args[MAX_ARGS]; /* len takes any buffer */
} builtins[NBUILTINS] = {
    { "len", "len(buffer)", &ty_int, 1, { &ty_bytes } },
    { "read_at", "read_at(file, bytes, offset, count)", &ty_int, 4, { &ty_file, &ty_bytes, &ty_int, &ty_int } },
    { "write_at", "write_at(file, bytes, offset, count)", &ty_int, 4, { &ty_file, &ty_bytes, &ty_int, &ty_int } },
    { "sync", "sync(file)", &ty_int, 1, { &ty_file } },
    { "add_fits", "add_fits(x, y)", &ty_bool, 2, { &ty_int, &ty_int } },
    { "min", "min(a, b)", &ty_int, 2, { &ty_int, &ty_int } },
    { "clamp", "clamp(x, lo, hi)", &ty_int, 3, { &ty_int, &ty_int, &ty_int } },
    { "wrap_add", "wrap_add(a, b)", &ty_int, 2, { &ty_int, &ty_int } },
    { "wrap_mul", "wrap_mul(a, b)", &ty_int, 2, { &ty_int, &ty_int } },
};

/* What a loop preflight knows about an Int; see "loop preflight". */
typedef struct {
    bool ok;             /* the range is known */
    bool fixed;          /* and is the constants min..max */
    int64_t min, max;
    const char *lo, *hi; /* C operands */
} Range;

/* A name in a function. It is never moved and never used again for another name. */
typedef enum { K_PARAM, K_LET, K_VAR, K_INDEX } SymKind;

typedef struct Sym {
    Token name;
    const Type *type;
    SymKind kind;
    int64_t lo, hi;     /* Int: range of its values */
    struct Stmt *let;   /* K_LET */
    struct Sym *outer;  /* the one before it that is still visible */
    int visible;        /* how many are visible, this one included */
    int loop;           /* the last preflight of a loop that contains the definition */
    Range range;        /* what that preflight knows about its value */
} Sym;

/* E_CALL calls a built-in function, E_FN_CALL a function of the file. E_RECORD is a
 * record literal.
 *
 * A place is a name (E_VAR), PLACE[index] (E_INDEX) or PLACE.FIELD (E_FIELD). It can
 * be read; the target of an assignment is one too. The parser allows only a name
 * before the '[' or the '.'. */
typedef enum {
    E_INT, E_TEXT, E_BOOL, E_VAR, E_NEG, E_FLIP, E_NOT, E_BIN, E_IF, E_INDEX, E_CALL, E_FN_CALL, E_FIELD, E_RECORD
} EKind; /* E_FLIP is ~a */

typedef struct Expr {
    EKind kind;
    Tok op;             /* E_NEG, E_FLIP, E_NOT, E_BIN */
    bool parens;        /* it has parentheses around it */
    const Type *type;   /* set by the checker */
    int line, col;      /* where the expression starts */
    int oline, ocol;    /* where its operator is */
    int depth;          /* height of the tree below this node; the place before a '[' or '.' does not count */
    int64_t ival;       /* E_INT value, E_BOOL 0/1 */
    const char *s;      /* E_TEXT bytes */
    size_t len;
    Token name;         /* E_VAR; E_FIELD: that of the field */
    Sym *sym;           /* E_VAR: what the name means, set by the checker */
    struct Expr *a, *b, *c; /* E_IF: condition, then, else; E_INDEX: a[b]; E_FIELD: a.name */
    Builtin fn;         /* E_CALL */
    const struct Fn *callee; /* E_FN_CALL */
    const Record *record; /* E_RECORD */
    struct Expr **args; /* E_CALL, E_FN_CALL; E_RECORD: one per field */
    int nargs;
    int64_t lo, hi;     /* Int: every value this expression can give is in lo..hi */
    bool safe;          /* Int: the ranges of the operands prove that the operation itself cannot trap */
    int proven;         /* the last loop preflight whose success proves the same; E_INDEX: that the index is valid */
} Expr;

/* The name that a place starts with. */
static const Expr *root(const Expr *place) {
    while (place->kind != E_VAR) place = place->a;
    return place;
}

/* S_CALL calls a function without a result, S_DROP one with a result that nobody wants. */
typedef enum { S_LET, S_IF, S_RETURN, S_VAR, S_ASSIGN, S_FOR, S_WHILE, S_BREAK, S_CONTINUE, S_CALL, S_DROP } SKind;

typedef struct Stmt {
    SKind kind;
    int line, col;
    Token name;         /* S_LET, S_VAR, S_FOR: the defined name */
    Sym *sym;           /* and what the checker makes of it */
    const Type *type;   /* S_LET, S_VAR: the annotation, or NULL */
    Expr *target;       /* S_ASSIGN: a place */
    Expr *e;            /* value, condition, result or call; S_FOR start; NULL in 'return;', 'break;' and 'continue;' */
    Expr *e2;           /* S_FOR end */
    Expr *e3;           /* S_FOR step, or NULL */
    int64_t lo, hi;     /* S_FOR: range of the loop index */
    bool never;         /* S_FOR: the ranges prove that the body never runs */
    bool indexes;       /* S_LET: an index or the bound of a loop depends on it */
    struct Stmt *prev;  /* S_LET: the one before it in the source */
    struct Stmt *then_body, *else_body; /* S_IF, S_FOR, S_WHILE; else-if is a one-statement body */
    bool has_else;
    struct Stmt *next;
} Stmt;

typedef struct Fn {
    Token name;
    Table params;       /* of Member */
    const char *usage;  /* NAME(PARAM: TYPE, ...) */
    const Type *ret;    /* ty_none if it has no result */
    int64_t lo, hi;     /* Int: every result is in lo..hi; set by the checker */
    Stmt *body;
    bool reaches_end;   /* the end of the body returns, which only a function without a result can do */
    int end_line, end_col; /* the closing brace */
    size_t code, code_len; /* where the emitter has put the C of the body */
    bool host;          /* defined by the C program: there is no body */
    Module *module;     /* where it is */
} Fn;

static Table fns = TABLE(Fn); /* the complete ones, in source order, modules first; only these can be called */
static Fn *fn_at(int i) { return entry(&fns, i); }
static Fn *fn;          /* the current one, NULL in a constant; after the checker, the last one of the given file */

static bool has_result(const Fn *f) { return f->ret != &ty_none; }

/* A constant of a file. It has no name in C, so another file can have one with the same name. */
typedef struct {
    Token name;
    const Expr *value;    /* E_INT or E_TEXT */
    const Module *module; /* where it is declared */
} Const;

static Table consts = TABLE(Const);
static const Const *const_at(int i) { return entry(&consts, i); }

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
    for (int i = 0; i < records.count; i++)
        if (same_name(&record_at(i)->name, name)) return record_at(i);
    return NULL;
}

static const Record *find_record(const Token *name) {
    const Record *r = find_any_record(name);
    return r && is_visible(r->module) ? r : NULL;
}

/* The constant that a name means in the current module, or NULL. No two that are visible have one name. */
static const Const *find_const(const Token *name) {
    for (int i = 0; i < consts.count; i++)
        if (same_name(&const_at(i)->name, name) && is_visible(const_at(i)->module)) return const_at(i);
    return NULL;
}

/* Explains why a name that exists cannot be used here. */
static void fail_if_hidden(const char *what, const Token *name, const Module *m) {
    if (!is_visible(m))
        fail(name->line, name->col, "%s '%.*s' is in module '%s'; to name it here, add: use %s;", what, (int)name->len, name->s,
             m->name, m->name);
}

static int find_field(const Record *r, const Token *name) {
    int i = 0;
    while (i < r->fields.count && !same_name(&member(&r->fields, i)->name, name)) i++;
    return i;
}

/* The name of a new parameter, variable or loop index. It cannot be that of a
 * record, so that NAME { always starts a literal if NAME is a record. Nor can it hide a constant. */
static Token expect_new_name(const char *what) {
    Token t = expect_name(what);
    if (find_record(&t))
        fail(t.line, t.col, "'%.*s' is a record; parameters, variables and loop indexes need other names", (int)t.len, t.s);
    if (find_const(&t))
        fail(t.line, t.col, "'%.*s' is a constant; parameters, variables and loop indexes need other names", (int)t.len, t.s);
    return t;
}

static bool host_type; /* whether the program has a parameter of the built-in type Host */

/* The borrowed type of that name, or NULL. */
static const Type *find_borrowed(const Token *name) {
    static const Type *const all[] = { &ty_bytes, &ty_samples, &ty_file, &ty_host };
    for (size_t i = 0; i < sizeof all / sizeof *all; i++)
        if (is_name(name, all[i]->name)) return all[i];
    return NULL;
}

static const Type *parse_type(bool param) {
    const Type *t = &ty_int;
    if (tok.kind == T_KTEXT) t = &ty_text;
    else if (tok.kind == T_KBOOL) t = &ty_bool;
    else if (tok.kind != T_KINT) {
        const Record *r = tok.kind == T_NAME ? find_any_record(&tok) : NULL; /* also one named Host, as in v0.6 */
        t = find_borrowed(&tok);
        if (r) fail_if_hidden("record", &tok, r->module);
        if (r) t = r->type;
        else if (v1 || !t)
            fail(tok.line, tok.col, "expected a type (%s) but found %s%s",
                 v1 ? "Int, Text or Bool" : param ? "Int, Text, Bool, Bytes, Samples, File or a record declared above"
                                                  : "Int, Text, Bool or a record declared above", describe(),
                 !v1 && param ? "; a context of the C program is a Host" : "");
        else if (!param)
            fail(tok.line, tok.col, "only a parameter can have type %s; use Int, Text, Bool or a record here", t->name);
        if (t == &ty_host) host_type = true;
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

/* Whether another operator can be next to the one of x. */
static bool is_open(const Expr *x) { return !x->parens && (x->kind == E_BIN || x->kind == E_NEG || x->kind == E_FLIP); }

/* A bit operator next to another operator that computes an Int needs parentheses, whichever comes
 * first, so nobody has to know the order. A series of the same one does not. x is an operand of op. */
static void check_mixed(const Expr *x, const Token *op) {
    if (!is_open(x)) return;
    const bool bits = is_bits(op->kind) || op->kind == T_FLIP || is_bits(x->op) || x->op == T_FLIP;
    if (!bits || x->op == op->kind) return;
    const bool before = x->oline < op->line || (x->oline == op->line && x->ocol < op->col);
    const Tok first = before ? x->op : op->kind, second = before ? op->kind : x->op;
    fail(before ? op->line : x->oline, before ? op->col : x->ocol, "'%s' and '%s' next to each other need parentheses, "
         "which say what comes first", tok_text[first], tok_text[second]);
}

static Expr *unary(EKind kind, const Token *op, Expr *a) {
    Expr *e = new_expr(kind, op->line, op->col);
    e->op = op->kind;
    e->oline = op->line;
    e->ocol = op->col;
    e->a = a;
    e->depth = a->depth + 1;
    return e;
}

static Expr *binary(const Token *op, Expr *a, Expr *b) {
    Expr *e = new_expr(E_BIN, a->line, a->col);
    e->op = op->kind;
    e->oline = op->line;
    e->ocol = op->col;
    e->a = a;
    e->b = b;
    e->depth = 1 + (a->depth > b->depth ? a->depth : b->depth);
    if (e->depth > MAX_DEPTH)
        fail(op->line, op->col, "expression nests more than %d operations; split it with 'let'", MAX_DEPTH);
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
    for (int i = 0; i < fns.count; i++)
        if (same_name(&fn_at(i)->name, name)) return fn_at(i);
    return NULL;
}

/* The current token is the "(" after the function name. */
static Expr *parse_call(Token name) {
    int f = find_builtin(&name);
    const Fn *callee = f >= B_NEW ? find_fn(&name) : NULL;
    const int len = (int)name.len;
    if (v1) fail(tok.line, tok.col, "function calls are not supported");
    if (f != NBUILTINS && callee && !is_visible(callee->module)) callee = NULL; /* only a visible one hides the built-in one */
    if (callee) f = NBUILTINS;
    if (f >= B_NEW && !callee && fn && same_name(&fn->name, &name))
        fail(tok.line, tok.col, "function '%.*s' cannot call itself; there is no recursion", len, name.s);
    if (f == NBUILTINS && !callee)
        fail(tok.line, tok.col, "unknown function '%.*s'; only len, read_at, write_at, sync, add_fits, min, clamp "
                                "and functions defined earlier in this file can be called%s (and wrap_add, wrap_mul)", len, name.s,
             module->uses.count ? ", or in a module that it uses" : "");
    if (callee) fail_if_hidden("function", &name, callee->module);
    const int nargs = callee ? callee->params.count : builtins[f].nargs;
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
    e->args = alloc((size_t)r->fields.count * sizeof *e->args);
    enter();
    next();
    for (; e->nargs < r->fields.count; e->nargs++) {
        const Token *want = &member(&r->fields, e->nargs)->name;
        if (tok.kind == T_RBRACE)
            fail(tok.line, tok.col, "field '%.*s' is missing; a literal gives every field: %s", (int)want->len, want->s, r->usage);
        if (e->nargs > 0) expect(T_COMMA, "',' and the next field");
        const Token got = expect_name("a field name");
        if (find_field(r, &got) == r->fields.count)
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

static Expr *new_name(Token name) {
    Expr *e = new_expr(E_VAR, name.line, name.col);
    e->name = name;
    return e;
}

/* A use of a constant is a literal with its value. */
static Expr *new_constant(const Const *k, const Token *name) {
    Expr *e = new_expr(k->value->kind, name->line, name->col);
    e->ival = k->value->ival;
    e->s = k->value->s;
    e->len = k->value->len;
    if (tok.kind == T_LBRACKET || tok.kind == T_DOT)
        fail(name->line, name->col, "'%.*s' is a constant with one value; it has no %s", (int)name->len, name->s,
             tok.kind == T_DOT ? "fields" : "elements");
    return e;
}

/* place "[" expr "]"; the current token is the "[" */
static Expr *parse_element(Expr *place) {
    Expr *e = new_expr(E_INDEX, place->line, place->col);
    e->a = place;
    e->b = parse_subscript();
    e->depth = e->b->depth + 1;
    return e;
}

/* place "." NAME; the current token is the "." */
static Expr *parse_field(Expr *place) {
    Expr *e = new_expr(E_FIELD, place->line, place->col);
    next();
    e->a = place;
    e->name = expect_name("a field name after '.'");
    return e;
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
        if (find_const(&name)) return new_constant(find_const(&name), &name);
        e = new_name(name);
        return tok.kind == T_LBRACKET ? parse_element(e) : tok.kind == T_DOT ? parse_field(e) : e;
    case T_LPAREN:
        enter();
        next();
        e = parse_expr();
        expect(T_RPAREN, "')'");
        depth--;
        e->parens = true;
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
    const Token op = tok;
    if (op.kind != T_MINUS && op.kind != T_FLIP) return parse_primary();
    next();
    if (op.kind == T_MINUS && tok.kind == T_INT) { /* fold, so that -9223372036854775808 can be written */
        Expr *e = new_expr(E_INT, op.line, op.col);
        e->ival = tok.num > (uint64_t)INT64_MAX ? INT64_MIN : -(int64_t)tok.num;
        next();
        return e;
    }
    enter();
    Expr *a = parse_unary();
    depth--;
    check_mixed(a, &op);
    return unary(op.kind == T_FLIP ? E_FLIP : E_NEG, &op, a);
}

/* The rest of a op b, after the operator; higher parses what binds more tightly than op. */
static Expr *parse_right(const Token *op, Expr *a, Expr *(*higher)(void)) {
    check_mixed(a, op);
    Expr *b = higher();
    const Expr *first = b; /* the operator of b that is next to op */
    while (first->kind == E_BIN && !first->parens && is_open(first->a)) first = first->a;
    check_mixed(first, op);
    return binary(op, a, b);
}

static Expr *parse_mul(void) {
    Expr *a = parse_unary();
    while (tok.kind == T_STAR || tok.kind == T_SLASH || tok.kind == T_PERCENT) {
        Token op = tok;
        next();
        a = parse_right(&op, a, parse_unary);
    }
    return a;
}

static Expr *parse_add(void) {
    Expr *a = parse_mul();
    while (tok.kind == T_PLUS || tok.kind == T_MINUS) {
        Token op = tok;
        next();
        a = parse_right(&op, a, parse_mul);
    }
    return a;
}

/* & | ^ << >> have one level. */
static Expr *parse_bits(void) {
    Expr *a = parse_add();
    while (is_bits(tok.kind)) {
        Token op = tok;
        next();
        a = parse_right(&op, a, parse_add);
    }
    return a;
}

static Expr *parse_compare(void) {
    Expr *a = parse_bits();
    if (is_compare(tok.kind)) {
        Token op = tok;
        next();
        a = binary(&op, a, parse_bits());
        if (is_compare(tok.kind))
            fail(tok.line, tok.col, "comparisons cannot be chained; combine them with 'and' or use parentheses");
    }
    return a;
}

static Expr *parse_not(void) {
    if (tok.kind != T_NOT) return parse_compare();
    const Token op = tok;
    next();
    enter();
    Expr *a = parse_not();
    depth--;
    return unary(E_NOT, &op, a);
}

static Expr *parse_and(void) {
    Expr *a = parse_not();
    while (tok.kind == T_AND) {
        Token op = tok;
        next();
        a = binary(&op, a, parse_not());
    }
    return a;
}

static Expr *parse_or(void) {
    Expr *a = parse_and();
    while (tok.kind == T_OR) {
        Token op = tok;
        next();
        a = binary(&op, a, parse_and());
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
static int loops; /* how many are open in the current function */

static Stmt *parse_loop_body(void) {
    loops++;
    Stmt *s = parse_block();
    loops--;
    return s;
}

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

/* The rest of a let or var statement, from the name on. */
static Stmt *parse_binding(Stmt *s, const char *what) {
    s->name = expect_new_name(what);
    if (tok.kind == T_COLON) {
        next();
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
    s->name = expect_new_name("a name after 'for'");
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
    s->then_body = parse_loop_body();
    return s;
}

/* The rest of a loop after "while": expr block. It can go on for ever, so it is
 * only for functions that get a Host: those can wait, and ask when to stop. */
static Stmt *parse_while(Stmt *s) {
    int i = 0;
    while (i < fn->params.count && member(&fn->params, i)->type != &ty_host) i++;
    if (i == fn->params.count)
        fail(s->line, s->col, "there is no 'while'; a loop is: for i in 0..n { ... } "
                              "(only a function with a Host parameter can use 'while')");
    s->e = parse_expr();
    s->then_body = parse_loop_body();
    return s;
}

/* The place in the source of the next token from p on. Finds no errors: next() does. */
static size_t skip_space(size_t p) {
    for (;; p++) {
        if (p + 1 < src_len && src[p] == '/' && src[p + 1] == '/')
            while (p < src_len && src[p] != '\n') p++;
        if (p >= src_len || (src[p] != ' ' && src[p] != '\t' && src[p] != '\r' && src[p] != '\n')) return p;
    }
}

static bool is_next(char c) {
    const size_t p = skip_space(pos);
    return p < src_len && src[p] == (unsigned char)c;
}

/* Whether the "(" that is the current token belongs to a statement NAME ( ... ) ; whatever the
 * name is. So "while (a) and b {" is a loop, and "while (a);" calls a function named while. */
static bool at_call(void) {
    size_t p = pos;
    for (int open = 1; open > 0; p++) {
        p = skip_space(p);
        if (p >= src_len || src[p] == ';') return false;
        if (src[p] == '(') open++;
        else if (src[p] == ')') open--;
        else if (src[p] == '"')
            for (p++; p < src_len && src[p] != '"' && src[p] != '\n'; p++)
                if (src[p] == '\\') p++;
    }
    p = skip_space(p);
    return p < src_len && src[p] == ';';
}

/* A call as a statement, S_CALL or S_DROP. The current token is the "(" after the name. */
static Stmt *parse_call_stmt(Stmt *s, Token name) {
    s->e = parse_call(name);
    expect(T_SEMI, "';'");
    return s;
}

/* Statements that start with a name: var, for, while, break, continue, drop, calls and both kinds of assignment. */
static Stmt *parse_name_stmt(void) {
    Token name = tok;
    Stmt *s;
    next();
    if (tok.kind == T_ASSIGN || tok.kind == T_LBRACKET) {
        if (find_const(&name)) fail(name.line, name.col, "'%.*s' is a constant and cannot be assigned", (int)name.len, name.s);
        s = stmt_at(S_ASSIGN, name);
        s->target = new_name(name);
        if (tok.kind == T_LBRACKET) s->target = parse_element(s->target);
        expect(T_ASSIGN, "'='");
        s->e = parse_expr();
        expect(T_SEMI, "';'");
        return s;
    }
    if (tok.kind == T_LPAREN && at_call()) return parse_call_stmt(stmt_at(S_CALL, name), name);
    if (is_name(&name, "drop") && tok.kind == T_NAME && is_next('(')) {
        const Token called = tok;
        next();
        return parse_call_stmt(stmt_at(S_DROP, name), called);
    }
    if (tok.kind == T_SEMI && (is_name(&name, "break") || is_name(&name, "continue"))) {
        if (loops == 0) fail(name.line, name.col, "'%.*s' is not in a loop", (int)name.len, name.s);
        next();
        return stmt_at(is_name(&name, "break") ? S_BREAK : S_CONTINUE, name);
    }
    if (is_name(&name, "var")) return parse_binding(stmt_at(S_VAR, name), "a name after 'var'");
    if (is_name(&name, "for")) return parse_for(stmt_at(S_FOR, name));
    if (tok.kind == T_DOT)
        fail(name.line, name.col, "a record never changes, so its fields cannot be assigned; make a new one with 'let'");
    if (is_name(&name, "while")) return parse_while(stmt_at(S_WHILE, name));
    if (tok.kind == T_LPAREN) { /* not one with a ";" after it */
        const Fn *f = find_fn(&name);
        if (f && is_visible(f->module) && !has_result(f)) return parse_call_stmt(stmt_at(S_CALL, name), name); /* says what is wrong */
        fail(name.line, name.col, "a call is not a statement; use its result, for example: let result = %.*s(...);",
             (int)name.len, name.s);
    }
    if ((is_arith(tok.kind) || is_bits(tok.kind)) && pos < src_len && src[pos] == '=')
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
        if (has_result(fn)) {
            if (tok.kind == T_SEMI) fail(tok.line, tok.col, "'return' needs a value");
            s->e = parse_expr();
        } else if (tok.kind != T_SEMI) {
            fail(tok.line, tok.col, "function '%.*s' has no result, so its 'return' has no value; write: return;", (int)fn->name.len, fn->name.s);
        }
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
static void check_fn_name(const Token *name, const Module *m) {
    if (find_builtin(name) >= B_NEW) return;
    g_path = m->path;
    fail(name->line, name->col, "'%.*s' is a built-in function; in a %s with several functions, none can have its name",
         (int)name->len, name->s, modules.count > 1 ? "program" : "file");
}

/* what is "function" or "record"; how is what the old one is. */
static _Noreturn void fail_duplicate(const char *what, const char *how, const Token *name, const Token *old, const Module *m) {
    if (m == module)
        fail(name->line, name->col, "%s '%.*s' is already %s at line %d, column %d", what, (int)name->len, name->s, how,
             old->line, old->col);
    fail(name->line, name->col, "%s '%.*s' is already %s in module '%s' (%s:%d:%d); the names of %ss are unique in a program",
         what, (int)name->len, name->s, how, m->name, m->path, old->line, old->col, what);
}

/* start, then "NAME: TYPE" for each member, then end. */
static const char *make_usage(const char *start, const Table *members, const char *end) {
    Buf b = { 0 };
    add(&b, "%s", start);
    for (int i = 0; i < members->count; i++) {
        const Member *m = member(members, i);
        add(&b, "%s%.*s: %s", i ? ", " : "", (int)m->name.len, m->name.s, m->type->name);
    }
    add(&b, "%s", end);
    return b.s;
}

/* FNV-1a, continued from h. */
static uint64_t hash(uint64_t h, const char *s) {
    for (; *s; s++) h = (h ^ (unsigned char)*s) * UINT64_C(0x100000001b3);
    return h;
}
#define HASH_START UINT64_C(0xcbf29ce484222325)

/* Names the record and its type, once the fields are known. */
static void name_record(Record *r) {
    Type *t = new_entry(&types);
    Buf name = { 0 }, c = { 0 }, start = { 0 };
    add(&name, "%.*s", (int)r->name.len, r->name.s);
    add(&c, "ok_rec_%s ", name.s);
    add(&start, "%s { ", name.s);
    *t = (Type){ .kind = TK_RECORD, .name = name.s, .c = c.s, .record = r };
    types.count++;
    r->type = t;
    r->usage = make_usage(start.s, &r->fields, " }");
    r->shape = hash(HASH_START, r->usage);
}

static bool at_record(void) { return !v1 && is_name(&tok, "record"); }
static bool at_host(void) { return !v1 && is_name(&tok, "host"); }
static bool at_use(void) { return !v1 && is_name(&tok, "use"); }
static bool at_const(void) { return !v1 && is_name(&tok, "const"); }

/* A constant and a record of one name cannot both be visible: NAME { would be unclear. */
static _Noreturn void fail_const_record(const Token *name) {
    fail(name->line, name->col, "'%.*s' cannot be the name of a constant and of a record", (int)name->len, name->s);
}

static const Expr *check_const(Expr *e);

/* "const" NAME "=" expr ";" */
static void parse_const(void) {
    if (module->nconsts++ == MAX_CONSTS) fail(tok.line, tok.col, "more than %d constants", MAX_CONSTS);
    if (consts.count == MAX_ALL_CONSTS) fail(tok.line, tok.col, "more than %d constants in the program", MAX_ALL_CONSTS);
    Const *k = new_entry(&consts);
    next();
    k->module = module;
    k->name = expect_name("a constant name");
    const Const *old = find_const(&k->name);
    if (old && old->module == module) fail_duplicate("constant", "declared", &k->name, &old->name, module);
    if (old)
        fail(k->name.line, k->name.col, "constant '%.*s' is already declared in module '%s' (%s:%d:%d), which this file uses",
             (int)k->name.len, k->name.s, old->module->name, old->module->path, old->name.line, old->name.col);
    if (find_record(&k->name)) fail_const_record(&k->name);
    expect(T_ASSIGN, "'='");
    fn = NULL; /* a call is not in a function */
    k->value = tok.kind == T_TEXT ? parse_operand() : check_const(parse_expr());
    expect(T_SEMI, "';'");
    consts.count++; /* from here on it can be used */
}

/* "record" NAME "{" NAME ":" TYPE { "," NAME ":" TYPE } "}" */
static void parse_record(void) {
    if (module->nrecords++ == MAX_RECORDS) fail(tok.line, tok.col, "more than %d records", MAX_RECORDS);
    if (records.count == MAX_ALL_RECORDS) fail(tok.line, tok.col, "more than %d records in the program", MAX_ALL_RECORDS);
    Record *r = new_entry(&records);
    next();
    r->module = module;
    r->fields = (Table)TABLE(Member);
    r->name = expect_name("a record name");
    const Record *old = find_any_record(&r->name);
    if (old) fail_duplicate("record", "declared", &r->name, &old->name, old->module);
    const Type *t = find_borrowed(&r->name);
    if (t && (t != &ty_host || host_type)) /* a v0.6 program can have a record Host */
        fail(r->name.line, r->name.col, "'%s' is a built-in type", t->name);
    if (find_const(&r->name)) fail_const_record(&r->name);
    expect(T_LBRACE, "'{'");
    while (tok.kind != T_RBRACE || r->fields.count == 0) {
        if (r->fields.count > 0) expect(T_COMMA, "',' or '}'");
        if (r->fields.count == MAX_FIELDS) fail(tok.line, tok.col, "more than %d fields", MAX_FIELDS);
        const Token name = expect_name("a field name");
        if (find_field(r, &name) < r->fields.count)
            fail(name.line, name.col, "field '%.*s' is already declared", (int)name.len, name.s);
        expect(T_COLON, "':' and a type after the field name");
        if (tok.kind != T_KINT && tok.kind != T_KBOOL)
            fail(tok.line, tok.col, "a field must be Int or Bool, but found %s", describe());
        add_member(&r->fields, name, tok.kind == T_KINT ? &ty_int : &ty_bool);
        next();
    }
    next();
    name_record(r);
    records.count++; /* from here on it can be used */
}

/* NAME "(" [ NAME ":" TYPE { "," NAME ":" TYPE } ] ")" [ "->" TYPE ], after "fn" */
static void parse_signature(void) {
    fn->module = module;
    fn->name = expect_name("a function name");
    if (fns.count == 1) check_fn_name(&fn_at(0)->name, fn_at(0)->module);
    if (fns.count > 0) check_fn_name(&fn->name, module);
    const Fn *old = find_fn(&fn->name);
    if (old) fail_duplicate("function", "defined", &fn->name, &old->name, old->module);
    expect(T_LPAREN, "'('");
    fn->params = (Table)TABLE(Member);
    while (tok.kind != T_RPAREN) {
        if (fn->params.count > 0) expect(T_COMMA, "',' or ')'");
        if (fn->params.count == MAX_PARAMS) fail(tok.line, tok.col, "more than %d parameters", MAX_PARAMS);
        Token name = expect_new_name("a parameter name");
        expect(T_COLON, "':' and a type after the parameter name");
        add_member(&fn->params, name, parse_type(true));
        if (fn->host && member(&fn->params, 0)->type != &ty_host)
            fail(name.line, name.col, "the first parameter of a host function must be a Host");
    }
    if (fn->host && fn->params.count == 0) fail(tok.line, tok.col, "the first parameter of a host function must be a Host");
    next();
    if (!v1 && tok.kind == (fn->host ? T_SEMI : T_LBRACE)) {
        fn->ret = &ty_none;
    } else {
        expect(T_ARROW, "'->' and a return type");
        if (fn->host && tok.kind == T_KTEXT) fail(tok.line, tok.col, "a host function returns an Int, a Bool or a record, not Text");
        fn->ret = parse_type(false);
    }
    Buf start = { 0 };
    add(&start, "%.*s(", (int)fn->name.len, fn->name.s);
    fn->usage = make_usage(start.s, &fn->params, ")");
}

static void parse_function(void) {
    if (module->nfns++ == MAX_FNS) fail(tok.line, tok.col, "more than %d functions", MAX_FNS);
    if (fns.count == MAX_ALL_FNS) fail(tok.line, tok.col, "more than %d functions in the program", MAX_ALL_FNS);
    fn = new_entry(&fns);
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
    fns.count++; /* from here on it can be called */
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

static Module *module_at(int i) { return entry(&modules, i); }

static Module *new_module(const char *name, const char *path) {
    Module *m = new_entry(&modules);
    *m = (Module){ .name = name, .path = path, .uses = TABLE(const Module *) };
    modules.count++;
    return m;
}

/* The current file uses module m, which is not complete. The modules that are being
 * parsed are, in the order of the table, a chain in which each uses the next one. */
static _Noreturn void fail_cycle(const Token *name, const Module *m) {
    if (m == module) fail(name->line, name->col, "module '%s' cannot use itself", m->name);
    Buf chain = { 0 };
    bool found = false;
    for (int i = 0; i < modules.count; i++) {
        if (module_at(i) == m) found = true;
        if (found && !module_at(i)->loaded) add(&chain, "%s -> ", module_at(i)->name);
    }
    fail(name->line, name->col, "modules cannot use each other in a circle: %s%s", chain.s, m->name);
}

/* The length of the directory of a path, with the '/'. */
static int directory_length(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? (int)(slash + 1 - path) : 0;
}

/* The current file names module m now. Nothing in m can have the name of a constant that is visible already, and
 * no constant of m that of a visible record. The file itself has declared nothing yet. */
static void check_names(const Token *name, const Module *m) {
    for (int i = 0; i < consts.count; i++) {
        const Const *k = const_at(i);
        if (k->module != m) continue;
        const Const *old = find_const(&k->name);
        if (old)
            fail(name->line, name->col, "modules '%s' and '%s' both declare the constant '%.*s'; one file cannot use both", old->module->name,
                 m->name, (int)k->name.len, k->name.s);
        const Record *r = find_record(&k->name);
        if (r)
            fail(name->line, name->col, "'%.*s' is a record in module '%s' and a constant in module '%s'; one file cannot use both",
                 (int)k->name.len, k->name.s, r->module->name, m->name);
    }
    for (int i = 0; i < records.count; i++) {
        const Record *r = record_at(i);
        const Const *k = r->module == m ? find_const(&r->name) : NULL;
        if (k)
            fail(name->line, name->col, "'%.*s' is a constant in module '%s' and a record in module '%s'; one file cannot use both",
                 (int)r->name.len, r->name.s, k->module->name, m->name);
    }
}

static const Module *load_module(const Token *name) {
    if (modules.count == MAX_MODULES) fail(name->line, name->col, "more than %d files in the program", MAX_MODULES);
    const char *given = module_at(0)->path;
    Buf path = { 0 }, text = { 0 };
    add(&path, "%.*s%.*s.ok", directory_length(given), given, (int)name->len, name->s);
    add(&text, "%.*s", (int)name->len, name->s);
    FILE *f = open_module(name, path.s);
    Module *const m = new_module(text.s, path.s), *const old_module = module;

    const unsigned char *const old_src = src;
    const size_t old_len = src_len, old_pos = pos;
    const int old_line = line, old_col = col;
    const Token old_tok = tok;
    module = m;
    g_path = m->path;
    read_source(f);
    parse_file();
    module = old_module;
    g_path = module->path;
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
    const Module *m = NULL;
    for (int i = 0; i < modules.count && !m; i++)
        if (is_name(&name, module_at(i)->name)) m = module_at(i);
    if (m && !m->loaded) fail_cycle(&name, m);
    if (m && is_visible(m)) fail(name.line, name.col, "module '%s' is already used in this file", m->name);
    if (!m) m = load_module(&name);
    check_names(&name, m);
    *(const Module **)new_entry(&module->uses) = m;
    module->uses.count++;
}

/* Parses the current module, and first those that it uses. */
static void parse_file(void) {
    pos = src_len >= 3 && memcmp(src, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0; /* UTF-8 BOM */
    line = col = 1;
    next();
    while (at_use()) parse_use();
    do {
        if (at_record()) parse_record();
        else if (at_const()) parse_const();
        else parse_function();
        if (v1 && tok.kind == T_FN) fail(tok.line, tok.col, "only one function per file");
    } while (tok.kind == T_FN || at_record() || at_const() || at_host());
    if (at_use()) fail(tok.line, tok.col, "'use' must come first in the file, before every function and record");
    if (tok.kind != T_EOF)
        fail(tok.line, tok.col, "expected %s but found %s",
             v1 ? "end of file after the function" : "'fn', 'record' or end of file", describe());
    if (module == module_at(0) && module->nfns == 0)
        fail(tok.line, tok.col, "expected 'fn' but found end of file; a file needs at least one function");
    module->loaded = true;
}

/* The given file. Its name matters only if a module uses it. */
static void parse_program(const char *path) {
    g_path = path;
    FILE *f = fopen(path, "rb");
    if (!f) fail_file(strerror(errno));
    read_source(f);
    const char *base = path + directory_length(path);
    const size_t n = strlen(base);
    const bool ok = n > 3 && strcmp(base + n - 3, ".ok") == 0; /* else no "use" can name it */
    Buf name = { 0 };
    add(&name, ok ? "%.*s" : "(%.*s)", (int)(ok ? n - 3 : n), base);
    module = new_module(name.s, path);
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

/* a << n, if that fits. It is a * 2^n: the bits that go must all be copies of the sign, and the new sign too. */
static bool shift_fits(int64_t a, int64_t n) { return (a < 0 ? ~(uint64_t)a : (uint64_t)a) >> (63 - n) == 0; }

/* Range and safety of e = a op b for the bit operators. A result of & | ^ is known if it cannot be negative:
 * by a constant on one side of &, and of the others by two operands that are not negative. */
static void range_bits(Expr *e, Tok op, const Expr *a, const Expr *b) {
    if (op == T_SHL || op == T_SHR) {
        e->safe = b->lo >= 0 && b->hi <= 63 && (op == T_SHR || (shift_fits(a->lo, b->hi) && shift_fits(a->hi, b->hi)));
        return;
    }
    e->safe = true;
    if (op == T_AND_BITS) {
        const bool left = is_constant(a) && a->lo >= 0, right = is_constant(b) && b->lo >= 0;
        if (left || right) e->lo = 0;
        if (left) e->hi = a->lo;
        if (right) e->hi = min64(e->hi, b->lo);
    } else if (a->lo >= 0 && b->lo >= 0) {
        e->lo = e->hi = 0;
        while (e->hi < max64(a->hi, b->hi)) e->hi = 2 * e->hi + 1; /* 1, 3, 7, ... up to the largest Int */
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
    if (e->kind == E_FIELD) return; /* a preflight does not look into the 'let' of a record */
    if (e->kind == E_FN_CALL) return; /* the range of its result does not depend on the arguments */
    if (e->kind == E_FLIP || (e->kind == E_BIN && is_bits(e->op)) || (e->kind == E_CALL && e->fn >= B_NEW)) return; /* nor of these */
    if (e->kind == E_VAR && e->sym->let) e->sym->let->indexes = true;
    mark_lets(e->a);
    mark_lets(e->b);
    mark_lets(e->c);
    for (int i = 0; i < e->nargs; i++) mark_lets(e->args[i]);
}

/* ---------- type checker ---------- */

static Sym *scope;      /* the last name that is visible */
static Stmt *last_let;

static Sym *lookup(const Token *name) {
    Sym *s = scope;
    while (s && !same_name(&s->name, name)) s = s->outer;
    return s;
}

static Sym *define(const Token *name, const Type *type, SymKind kind) {
    const Sym *old = lookup(name);
    const int visible = scope ? scope->visible : 0;
    if (old)
        fail(name->line, name->col, "'%.*s' is already defined at line %d, column %d; names cannot be redefined or shadowed",
             (int)name->len, name->s, old->name.line, old->name.col);
    if (visible == MAX_SYMS) fail(name->line, name->col, "more than %d names in scope", MAX_SYMS);
    Sym *s = alloc(sizeof *s);
    *s = (Sym){ .name = *name, .type = type, .kind = kind, .lo = INT64_MIN, .hi = INT64_MAX, .outer = scope, .visible = visible + 1 };
    return scope = s;
}

static const Type *check_expr(Expr *e);

/* The type of a place or an argument: it may also be the name of a borrowed parameter. */
static const Type *check_place(Expr *e) {
    if (e->kind != E_VAR) return check_expr(e);
    e->sym = lookup(&e->name);
    for (int i = 0; !e->sym && i < consts.count; i++)
        if (same_name(&const_at(i)->name, &e->name)) fail_if_hidden("constant", &e->name, const_at(i)->module);
    if (!e->sym) fail(e->line, e->col, "unknown name '%.*s'", (int)e->name.len, e->name.s);
    e->lo = e->sym->lo;
    e->hi = e->sym->hi;
    return e->type = e->sym->type;
}

/* The type that argument i of a call must have. */
static const Type *parameter(const Expr *call, int i) {
    return call->callee ? member(&call->callee->params, i)->type : builtins[call->fn].args[i];
}

static const Type *check_call(Expr *e) {
    const Fn *f = e->callee;
    const bool any_buffer = !f && e->fn == B_LEN;
    for (int i = 0; i < e->nargs; i++) {
        Expr *arg = e->args[i];
        const Type *got = check_place(arg), *want = parameter(e, i);
        if (any_buffer ? !is_buffer(got) : got != want)
            fail(arg->line, arg->col, "argument %d of %s must be %s but is %s", i + 1, f ? f->usage : builtins[e->fn].usage,
                 any_buffer ? "a Bytes or Samples parameter" : want->name, got->name);
    }
    if (!f) range_call(e);
    else if (OKLANG_OPTIMIZE && f->ret == &ty_int) e->lo = f->lo, e->hi = f->hi;
    return e->type = f ? f->ret : builtins[e->fn].result;
}

/* PLACE.FIELD */
static const Type *check_field(Expr *e) {
    const Type *t = check_place(e->a);
    const Token *name = &root(e)->name;
    if (!is_record(t))
        fail(e->line, e->col, "'%.*s' is %s; only a record has fields", (int)name->len, name->s, t->name);
    const Record *r = t->record;
    const int i = find_field(r, &e->name);
    if (i == r->fields.count)
        fail(e->name.line, e->name.col, "there is no field '%.*s' in %s", (int)e->name.len, e->name.s, r->usage);
    return e->type = member(&r->fields, i)->type;
}

static const Type *check_literal(Expr *e) {
    const Record *r = e->record;
    for (int i = 0; i < e->nargs; i++) {
        const Expr *value = e->args[i];
        const Member *m = member(&r->fields, i);
        const Type *t = check_expr(e->args[i]);
        if (t != m->type)
            fail(value->line, value->col, "field '%.*s' of %s is %s, but this value is %s", (int)m->name.len, m->name.s,
                 r->type->name, m->type->name, t->name);
    }
    return e->type = r->type;
}

/* PLACE[index], for a read or a write. */
static const Type *check_element(Expr *e) {
    const Type *t = check_place(e->a);
    const Token *name = &root(e)->name;
    if (!is_buffer(t))
        fail(e->line, e->col, "'%.*s' is %s; only Bytes and Samples have elements", (int)name->len, name->s, t->name);
    const Type *index = check_expr(e->b);
    if (index != &ty_int) fail(e->b->line, e->b->col, "an index must be Int but is %s", index->name);
    mark_lets(e->b);
    e->lo = t->elem->lo;
    e->hi = t->elem->hi;
    return e->type = t->elem->value;
}

static const Type *check_expr(Expr *e) {
    static const Expr zero = { .kind = E_INT };
    const Type *a, *b, *want;
    switch (e->kind) {
    case E_INT:
        e->lo = e->hi = e->ival;
        return e->type = &ty_int;
    case E_TEXT: return e->type = &ty_text;
    case E_BOOL: return e->type = &ty_bool;
    case E_VAR:
        a = check_place(e);
        if (is_borrowed(a))
            fail(e->line, e->col, a->kind == TK_HOST ? "'%.*s' is a Host; it can only be passed to a function"
                                : a->kind == TK_FILE ? "'%.*s' is a File; it can only be passed to a function"
                                                     : "'%.*s' is a buffer; use an element of it, its len, or pass it to a function",
                 (int)e->name.len, e->name.s);
        return a;
    case E_INDEX: return check_element(e);
    case E_CALL: case E_FN_CALL:
        if (e->callee && !has_result(e->callee))
            fail(e->line, e->col, "function '%.*s' has no result; its call is a statement: %.*s(...);", (int)e->callee->name.len,
                 e->callee->name.s, (int)e->callee->name.len, e->callee->name.s);
        return check_call(e);
    case E_FIELD: return check_field(e);
    case E_RECORD: return check_literal(e);
    case E_NEG:
        a = check_expr(e->a);
        if (a != &ty_int) fail(e->oline, e->ocol, "unary '-' needs an Int operand but got %s", a->name);
        range_arith(e, T_MINUS, &zero, e->a);
        return e->type = &ty_int;
    case E_FLIP:
        a = check_expr(e->a);
        if (a != &ty_int) fail(e->oline, e->ocol, "'~' needs an Int operand but got %s", a->name);
        return e->type = &ty_int;
    case E_NOT:
        a = check_expr(e->a);
        if (a != &ty_bool) fail(e->oline, e->ocol, "'not' needs a Bool operand but got %s", a->name);
        return e->type = &ty_bool;
    case E_IF:
        a = check_expr(e->a);
        if (a != &ty_bool) fail(e->a->line, e->a->col, "'if' condition must be Bool but is %s", a->name);
        a = check_expr(e->b);
        b = check_expr(e->c);
        if (a != b)
            fail(e->c->line, e->c->col, "both branches of a conditional expression must have the same type, "
                                        "but 'then' gives %s and 'else' gives %s", a->name, b->name);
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
                 tok_text[e->op], a->name, b->name);
        if (is_record(a)) fail(e->oline, e->ocol, "records cannot be compared; compare their fields");
        return e->type = &ty_bool;
    }
    want = e->op == T_AND || e->op == T_OR ? &ty_bool : &ty_int;
    if (a != want || b != want) {
        const Type *got = a != want ? a : b;
        const char *hint = "";
        if (got == &ty_text && e->op == T_PLUS) hint = " (Text cannot be concatenated)";
        else if (got == &ty_text && is_compare(e->op)) hint = " (Text supports only == and !=)";
        else if (got == &ty_bool && e->op == T_AND_BITS) hint = " (for Bool, use 'and')";
        else if (got == &ty_bool && e->op == T_OR_BITS) hint = " (for Bool, use 'or')";
        fail(e->oline, e->ocol, "'%s' needs %s operands, but the %s side is %s%s", tok_text[e->op],
             want->name, a != want ? "left" : "right", got->name, hint);
    }
    if (is_arith(e->op)) range_arith(e, e->op, e->a, e->b);
    if (is_bits(e->op)) range_bits(e, e->op, e->a, e->b);
    return e->type = want == &ty_bool || is_compare(e->op) ? &ty_bool : &ty_int;
}

/* The same Int in two's complement, without a cast of what does not fit. */
static int64_t to_signed(uint64_t v) { return v <= INT64_MAX ? (int64_t)v : -(int64_t)(UINT64_MAX - v) - 1; }

/* The value of an Int constant, by the rules of the operators. What stops a function is an error here. */
static int64_t constant_value(const Expr *e) {
    int64_t a, b, r = 0;
    switch (e->kind) {
    case E_INT: return e->ival;
    case E_FLIP: return -1 - constant_value(e->a);
    case E_NEG:
        if (!fits(T_MINUS, 0, constant_value(e->a), &r)) fail(e->oline, e->ocol, "Int overflow in a constant");
        return r;
    case E_CALL:
        if (e->fn != B_WRAP_ADD && e->fn != B_WRAP_MUL) break;
        a = constant_value(e->args[0]);
        b = constant_value(e->args[1]);
        return to_signed(e->fn == B_WRAP_ADD ? (uint64_t)a + (uint64_t)b : (uint64_t)a * (uint64_t)b);
    case E_BIN:
        if (!is_arith(e->op) && !is_bits(e->op)) break;
        a = constant_value(e->a);
        b = constant_value(e->b);
        if ((e->op == T_SLASH || e->op == T_PERCENT) && b == 0) fail(e->oline, e->ocol, "division by zero in a constant");
        if ((e->op == T_SHL || e->op == T_SHR) && (b < 0 || b > 63))
            fail(e->oline, e->ocol, "the shift count in a constant is %" PRId64 "; it must be 0 to 63", b);
        if ((is_arith(e->op) && e->op < T_SLASH && !fits(e->op, a, b, &r)) || (e->op == T_SLASH && a == INT64_MIN && b == -1)
            || (e->op == T_SHL && !shift_fits(a, b)))
            fail(e->oline, e->ocol, "Int overflow in a constant");
        switch (e->op) {
        case T_SLASH: return a / b;
        case T_PERCENT: return b == -1 ? 0 : a % b;
        case T_AND_BITS: return to_signed((uint64_t)a & (uint64_t)b);
        case T_OR_BITS: return to_signed((uint64_t)a | (uint64_t)b);
        case T_XOR: return to_signed((uint64_t)a ^ (uint64_t)b);
        case T_SHL: return to_signed((uint64_t)a << b);
        case T_SHR: return a < 0 ? -1 - (int64_t)((uint64_t)(-1 - a) >> b) : (int64_t)((uint64_t)a >> b);
        default: return r; /* + - * */
        }
    default: break;
    }
    fail(e->line, e->col, "an Int constant is made of Int literals, constants declared above, - + * / %% ~ & | ^ << >>, wrap_add and wrap_mul");
}

/* The value of a constant that is not a Text literal. */
static const Expr *check_const(Expr *e) {
    const Type *t = check_expr(e);
    if (t == &ty_text) fail(e->line, e->col, "a Text constant is one literal");
    if (t != &ty_int) fail(e->line, e->col, "a constant is an Int or a Text, but this value is %s", t->name);
    Expr *value = new_expr(E_INT, e->line, e->col);
    value->ival = constant_value(e);
    return value;
}

typedef enum { FALLS, LEAVES, RETURNS } Flow; /* past its end; out of the loop or its pass; out of the function */
static Flow min_flow(Flow a, Flow b) { return a < b ? a : b; }
static Flow check_block(Stmt *s);

/* A name as the target of an assignment must be a visible var. */
static void check_target(Expr *e) {
    static const char *const what[] = { "a parameter", "a 'let'", "a 'var'", "a loop index" };
    const Token *name = &e->name;
    const Sym *sym = lookup(name);
    if (!sym) fail(e->line, e->col, "unknown name '%.*s'; define it first with 'var'", (int)name->len, name->s);
    if (is_buffer(sym->type))
        fail(e->line, e->col, "'%.*s' is a buffer and cannot be assigned as a whole; assign its elements", (int)name->len, name->s);
    if (sym->kind != K_VAR)
        fail(e->line, e->col, "'%.*s' is %s and cannot be assigned; only a 'var' can", (int)name->len, name->s, what[sym->kind]);
    check_place(e);
}

static void check_assign(Stmt *s) {
    const bool element = s->target->kind == E_INDEX;
    if (element) check_element(s->target);
    else check_target(s->target);
    const Type *t = check_expr(s->e), *want = s->target->type;
    const Token *name = &root(s->target)->name;
    if (t != want)
        fail(s->e->line, s->e->col, "%s'%.*s' is %s, but this value is %s", element ? "an element of " : "", (int)name->len, name->s,
             want->name, t->name);
}

static void check_for(Stmt *s, const Type *start) {
    Sym *const old = scope;
    const Type *end = check_expr(s->e2), *step = s->e3 ? check_expr(s->e3) : &ty_int;
    if (start != &ty_int) fail(s->e->line, s->e->col, "a loop bound must be Int but is %s", start->name);
    if (end != &ty_int) fail(s->e2->line, s->e2->col, "a loop bound must be Int but is %s", end->name);
    if (step != &ty_int) fail(s->e3->line, s->e3->col, "a loop step must be Int but is %s", step->name);
    mark_lets(s->e);
    mark_lets(s->e2);
    mark_lets(s->e3);
    range_index(s);
    s->sym = define(&s->name, &ty_int, K_INDEX);
    s->sym->lo = s->lo;
    s->sym->hi = s->hi;
    check_block(s->then_body); /* it may run zero times, so its returns do not count */
    scope = old;
}

/* A call as a statement: of a function without a result, or of one with a result after "drop". */
static void check_call_stmt(Expr *e, bool drop) {
    const Fn *f = e->callee;
    const char *name = f ? f->name.s : builtins[e->fn].name;
    const int len = f ? (int)f->name.len : (int)strlen(name);
    if (drop && f && !has_result(f))
        fail(e->line, e->col, "function '%.*s' has no result to drop; write: %.*s(...);", len, name, len, name);
    if (!drop && (!f || has_result(f)))
        fail(e->line, e->col, "function '%.*s' returns %s, and such a call is not a statement; use its result, for example: "
             "let result = %.*s(...); or write: drop %.*s(...);", len, name, (f ? f->ret : builtins[e->fn].result)->name, len, name, len, name);
    check_call(e);
}

/* Where the paths through the block go: FALLS if one of them reaches its end, RETURNS if all of them return. */
static Flow check_block(Stmt *s) {
    Sym *const old = scope;
    Flow flow = FALLS;
    for (; s; s = s->next) {
        if (flow == RETURNS)
            fail(s->line, s->col, "unreachable statement: every path before it has already returned");
        if (flow == LEAVES)
            fail(s->line, s->col, "unreachable statement: every path before it ends in 'break', 'continue' or 'return'");
        switch (s->kind) {
        case S_ASSIGN:
            check_assign(s);
            continue;
        case S_BREAK: case S_CONTINUE:
            flow = LEAVES;
            continue;
        case S_CALL: case S_DROP:
            check_call_stmt(s->e, s->kind == S_DROP);
            continue;
        default:
            break;
        }
        if (!s->e) { /* return; */
            flow = RETURNS;
            continue;
        }
        const Type *t = check_expr(s->e);
        switch (s->kind) {
        case S_LET: case S_VAR:
            if (s->type && s->type != t)
                fail(s->e->line, s->e->col, "'%.*s' is declared %s but its value is %s", (int)s->name.len, s->name.s,
                     s->type->name, t->name);
            if (s->kind == S_VAR && is_record(t))
                fail(s->e->line, s->e->col, "a 'var' holds an Int, a Bool or a Text, but this value is %s; use 'let'", t->name);
            s->sym = define(&s->name, t, s->kind == S_VAR ? K_VAR : K_LET);
            if (s->kind == S_VAR) break; /* any value: a loop can assign it later */
            s->sym->lo = s->e->lo;
            s->sym->hi = s->e->hi;
            s->sym->let = s;
            s->prev = last_let;
            last_let = s;
            break;
        case S_ASSIGN: case S_BREAK: case S_CONTINUE: case S_CALL: case S_DROP: /* done above */
            break;
        case S_FOR:
            check_for(s, t);
            break;
        case S_RETURN:
            if (t != fn->ret)
                fail(s->e->line, s->e->col, "function '%.*s' returns %s, but this value is %s", (int)fn->name.len,
                     fn->name.s, fn->ret->name, t->name);
            fn->lo = min64(fn->lo, s->e->lo);
            fn->hi = max64(fn->hi, s->e->hi);
            flow = RETURNS;
            break;
        case S_IF:
            if (t != &ty_bool)
                fail(s->e->line, s->e->col, "'if' condition must be Bool but is %s", t->name);
            flow = check_block(s->then_body);
            flow = s->has_else ? min_flow(flow, check_block(s->else_body)) : FALLS;
            break;
        case S_WHILE:
            if (t != &ty_bool)
                fail(s->e->line, s->e->col, "'while' condition must be Bool but is %s", t->name);
            check_block(s->then_body); /* it may run zero times, so its returns do not count */
            break;
        }
    }
    scope = old; /* names defined in the block go out of scope */
    return flow;
}

static void check_file(void) {
    Fn *last = NULL;
    for (int f = 0; f < fns.count; f++) {
        fn = fn_at(f);
        module = fn->module;
        g_path = module->path;
        if (fn->module == module_at(0) && (!last || last->host || !fn->host)) last = fn;
        fn->lo = fn->host ? INT64_MIN : INT64_MAX; /* a host function can give any Int; of others, no 'return' seen yet */
        fn->hi = fn->host ? INT64_MAX : INT64_MIN;
        scope = NULL;
        for (int i = 0; i < fn->params.count; i++) define(&member(&fn->params, i)->name, member(&fn->params, i)->type, K_PARAM);
        if (!fn->host && check_block(fn->body) != RETURNS) fn->reaches_end = true;
        if (fn->reaches_end && has_result(fn))
            fail(fn->end_line, fn->end_col, "function '%.*s' can reach its end without a 'return'; every path must return %s",
                 (int)fn->name.len, fn->name.s, fn->ret->name);
    }
    for (const Stmt *s = last_let; s; s = s->prev) /* a 'let' mentions only earlier ones */
        if (s->indexes) mark_lets(s->e);
    fn = last;
    module = module_at(0);
}

/* ---------- C emitter ---------- */

static int ntmp;

/* What a generated function can return. The number is the place in this list. The C
 * always defines the first three, and the others if something in the program can give them. */
typedef enum {
    ST_OK, ST_OVERFLOW, ST_DIV_ZERO, ST_INDEX, ST_NARROW, ST_TRANSFER, ST_STEP, ST_CLAMP, ST_HOST,
    ST_SHIFT = 10, /* 9 is reserved for conversions of F32 and F64 */
    NSTATUSES
} Status;
static const struct { const char *name, *text; } statuses[NSTATUSES] = {
    [ST_OK] = { "OK_OK", NULL },
    [ST_OVERFLOW] = { "OK_OVERFLOW", "Int overflow" },
    [ST_DIV_ZERO] = { "OK_DIV_ZERO", "division by zero" },
    [ST_INDEX] = { "OK_INDEX", "buffer index out of range" },
    [ST_NARROW] = { "OK_NARROW", "value does not fit the buffer element" },
    [ST_TRANSFER] = { "OK_TRANSFER", "offset or count of read_at or write_at out of range" },
    [ST_STEP] = { "OK_STEP", "loop step is not positive" },
    [ST_CLAMP] = { "OK_CLAMP", "clamp with lo above hi" },
    [ST_HOST] = { "OK_HOST", "a function of the C program failed" },
    [ST_SHIFT] = { "OK_SHIFT", "shift count not in 0..63" },
};

/* ---------- helpers ---------- */

/* Only the used ones are printed. The _range functions compute, for loop preflights,
 * the range of a op b from the ranges al..ah and bl..bh, or fail if a op b can
 * trap. They must accept anything: a range is 0..0 after a failure, and has
 * al > ah in an inner loop that never runs. */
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
    /* C defines what bits do only for unsigned numbers. Compilers see that this function does nothing. */
    [H_SIGNED] = { "signed",
        "/* The Int with these bits. Nothing here is a cast of a number that does not fit. */\n"
        "static int64_t ok_signed(uint64_t v) { return v <= INT64_MAX ? (int64_t)v : -(int64_t)(UINT64_MAX - v) - 1; }\n" },
    [H_SHIFT_DOWN] = { "shift_down",
        "/* a / 2^n, rounded down, for n in 0..63. */\n"
        "static int64_t ok_shift_down(int64_t a, int64_t n) {\n"
        "    return a < 0 ? -1 - (int64_t)((uint64_t)(-1 - a) >> n) : (int64_t)((uint64_t)a >> n);\n"
        "}\n" },
    [H_SHL] = { "shl",
        "/* a * 2^n. The bits of a that go, and the one that becomes the sign, must all be like the sign of a. */\n"
        "static int ok_shl(int64_t a, int64_t n, int64_t *r) {\n"
        "    if (n < 0 || n > 63) return OK_SHIFT;\n"
        "    if ((a < 0 ? ~(uint64_t)a : (uint64_t)a) >> (63 - n) != 0) return OK_OVERFLOW;\n"
        "    *r = ok_signed((uint64_t)a << n);\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_SHR] = { "shr",
        "static int ok_shr(int64_t a, int64_t n, int64_t *r) {\n"
        "    if (n < 0 || n > 63) return OK_SHIFT;\n"
        "    *r = ok_shift_down(a, n);\n"
        "    return OK_OK;\n"
        "}\n" },
};

typedef struct {
    bool helper[NHELPERS];
    bool status[NSTATUSES];
} Used;
static Used used;

/* Marks a helper as used and returns its name. */
static const char *use(Helper h) {
    used.helper[h] = true;
    if (h == H_MUL_RANGE) use(H_MUL);
    if (h == H_CLAMP) used.status[ST_CLAMP] = true;
    if (h == H_SHL) use(H_SIGNED);
    if (h == H_SHR) use(H_SHIFT_DOWN);
    if (h == H_SHL || h == H_SHR) used.status[ST_SHIFT] = true;
    return helpers[h].name;
}

/* ---------- writing C ---------- */

/* The bodies are written to memory first: the helpers they turn out to need come
 * before them in the C file, and a loop preflight that does not pay is dropped. */
static Buf body;

FORMAT(1, 2)
static void put(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vadd(&body, fmt, ap);
    va_end(ap);
}

/* Indentation, then the text. */
FORMAT(2, 3)
static void put_at(int in, const char *fmt, ...) {
    va_list ap;
    put("%*s", 4 * in, "");
    va_start(ap, fmt);
    vadd(&body, fmt, ap);
    va_end(ap);
}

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

/* The only place that writes a way out of a generated function; the three below use it.
 * status is a name of the list above, or ok_e for what a call has just given. */
static void put_exit(const char *status) { put("return %s;\n", status); }

/* The end of a function that has computed its result, or has none: NULL. */
static void put_return(int in, const char *result) {
    if (result) put_at(in, "*ok_out = %s;\n", result);
    put("%*s", 4 * in, "");
    put_exit(statuses[ST_OK].name);
}

/* Leaves the function with a status if the C condition holds. */
FORMAT(3, 4)
static void put_trap(Status status, int in, const char *condition, ...) {
    va_list ap;
    used.status[status] = true;
    put_at(in, "if (");
    va_start(ap, condition);
    vadd(&body, condition, ap);
    va_end(ap);
    put(") ");
    put_exit(statuses[status].name);
}

/* Calls a C function that returns one of our statuses, and passes on any but OK_OK. */
FORMAT(2, 3)
static void put_checked(int in, const char *call, ...) {
    va_list ap;
    put_at(in, "if ((ok_e = ");
    va_start(ap, call);
    vadd(&body, call, ap);
    va_end(ap);
    put(") != OK_OK) ");
    put_exit("ok_e");
}

/* ---------- operands ---------- */

/* An operand is a piece of C without side effects: a constant, a place or a temporary.
 * It can have any length. The memory of the operands made since a mark is given back when
 * what they are for has been written: a statement, or a preflight that was dropped. */
typedef struct Operand {
    struct Operand *older;
    char s[];
} Operand;
static Operand *operands; /* the last one; a mark is a copy of this */

FORMAT(1, 2)
static const char *text(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) fail_file("cannot format the output");
    Operand *o = alloc(sizeof *o + (size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(o->s, (size_t)n + 1, fmt, ap);
    va_end(ap);
    o->older = operands;
    operands = o;
    return o->s;
}

static void release(Operand *mark) {
    while (operands != mark) {
        Operand *o = operands;
        operands = o->older;
        free(o);
    }
}

static const char *new_temp(void) { return text("ok_t%d", ++ntmp); }

static const char *int_constant(int64_t v) {
    if (v == INT64_MIN) return "INT64_MIN";
    return v < 0 ? text("(-INT64_C(%" PRId64 "))", -v) : text("INT64_C(%" PRId64 ")", v);
}

/* A buffer parameter is ok_v_NAME plus its length in elements, ok_n_NAME. A
 * record parameter is a pointer, ok_p_NAME. The function first copies what is
 * behind it to ok_v_NAME, so that no store to a buffer can change it. */
static const char *variable(const Token *name) { return text("ok_v_%.*s", (int)name->len, name->s); }

/* A name, or a field of a place. Reading an element is a checked operation: see gen_expr. */
static const char *place(const Expr *e) {
    if (e->kind == E_FIELD) return text("%s.f_%.*s", place(e->a), (int)e->name.len, e->name.s);
    return variable(&e->name);
}

/* The length of the buffer that is at a place. */
static const char *length(const Expr *e) { return text("ok_n_%.*s", (int)e->name.len, e->name.s); }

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

static struct {
    int id;             /* of the current or last preflight; what it proves is marked with it */
    int flag;           /* number of its ok_f */
    int proven, open;   /* indexes that it covers and does not cover */
    bool nested, files; /* the loop contains another loop, a file operation or a call of the host */
    Table assigned;     /* of Token: each name of a 'var' that the loop assigns */
} pre = { .assigned = TABLE(Token) };
static int fast;        /* writing the fast copy after this preflight */
static bool checked;    /* writing the copy with all checks: no more preflights */

static Range no_range(void) { return (Range){ .ok = false }; }

static Range constants(int64_t lo, int64_t hi) {
    return (Range){ .ok = true, .fixed = true, .min = lo, .max = hi, .lo = int_constant(lo), .hi = int_constant(hi) };
}

/* What the checker knows about e, if that is a limit on both sides. */
static Range static_range(int64_t lo, int64_t hi) {
    return lo > INT64_MIN && hi < INT64_MAX ? constants(lo, hi) : no_range();
}

/* Of something that has one value during the whole loop. */
static Range operand_range(const char *operand) { return (Range){ .ok = true, .lo = operand, .hi = operand }; }

/* The two operands of a new range variable. */
static Range new_range(void) {
    ntmp++;
    return (Range){ .ok = true, .lo = text("ok_l%d", ntmp), .hi = text("ok_h%d", ntmp) };
}

static Range combine(Helper h, const Range *a, const Range *b, int in) {
    Range r = new_range();
    put_at(in, "int64_t %s = 0, %s = 0;\n", r.lo, r.hi);
    put_at(in, "ok_f%d &= ok_%s(%s, %s, %s, %s, &%s, &%s) == OK_OK;\n", pre.flag, use(h), a->lo, a->hi, b->lo, b->hi, r.lo, r.hi);
    return r;
}

/* The name is defined in the loop, with this range. */
static void define_range(Sym *sym, Range r) {
    sym->loop = pre.id;
    sym->range = r;
}

/* Where 'name' is in pre.assigned; its count if it is not there. */
static int find_name(const Token *name) {
    int i = 0;
    while (i < pre.assigned.count && !same_name(entry(&pre.assigned, i), name)) i++;
    return i;
}

/* A field never changes, so its value is known unless the loop makes the record. */
static Range field_range(const Expr *e) {
    return root(e)->sym->loop == pre.id ? no_range() : operand_range(place(e));
}

static Range name_range(const Expr *e) {
    if (e->sym->loop == pre.id) return e->sym->range;
    if (is_constant(e)) return constants(e->lo, e->hi);
    if (e->sym->kind == K_VAR && find_name(&e->name) < pre.assigned.count) return no_range();
    return operand_range(place(e));
}

/* Whether the range r of e starts below min, or most likely will: the checker
 * may know a constant that e starts at. */
static bool starts_below(const Expr *e, const Range *r, int min) {
    return r->fixed ? r->min < min : e->lo >= INT32_MIN && e->lo < min;
}

/* Tests that the index of the element e, with range i, is valid, and marks e if so.
 * That may not be possible, or not worth trying. */
static void prove_index(Expr *e, const Range *i, int in) {
    if (!i->ok || starts_below(e->b, i, 0)) {
        pre.open++;
        return;
    }
    pre.proven++;
    e->proven = pre.id;
    put_at(in, "ok_f%d &= ", pre.flag);
    if (!i->fixed && strcmp(i->lo, "INT64_C(0)") != 0) put("%s >= 0 && ", i->lo);
    put("%s < %s;\n", i->hi, length(e->a));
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
        a = preflight_expr(e->b, true, in);
        prove_index(e, &a, in);
        return constants(e->lo, e->hi);
    case E_NOT: case E_FLIP:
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
        if (e->fn == B_LEN) return operand_range(length(e->args[0]));
        if (e->fn == B_READ_AT || e->fn == B_WRITE_AT || e->fn == B_SYNC) {
            pre.files = true;
            return no_range();
        }
        if (e->fn >= B_NEW) { /* the same as for the bit operators below */
            for (int i = 0; i < e->nargs; i++) preflight_expr(e->args[i], false, in);
            return wanted ? static_range(e->lo, e->hi) : no_range();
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
        if (is_bits(e->op)) { /* the checker may know a range of the result; the operands can be anything, and can trap */
            preflight_expr(e->a, false, in);
            preflight_expr(e->b, false, in);
            return wanted ? static_range(e->lo, e->hi) : no_range();
        }
        if (!is_arith(e->op)) wanted = false;
        a = preflight_expr(e->a, wanted, in);
        b = preflight_expr(e->b, wanted, in);
        h = e->op == T_PLUS ? H_ADD_RANGE : e->op == T_MINUS ? H_SUB_RANGE : e->op == T_STAR ? H_MUL_RANGE
          : e->op == T_SLASH ? H_DIV_RANGE : H_MOD_RANGE;
    }
    if (!wanted || e->type != &ty_int) return no_range();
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
        put_at(in, "int64_t %s = 0;\n", i.hi);
        if (c.ok)
            put_at(in, "ok_f%d &= ok_%s(%s, %s, %s, %s, %s, %s, &%s) == OK_OK;\n", pre.flag, use(H_LAST), a.lo, a.hi, b.lo, b.hi,
                   c.lo, c.hi, i.hi);
        else
            put_at(in, "ok_f%d &= ok_%s(%s, INT64_C(1), &%s) == OK_OK;\n", pre.flag, use(H_SUB), b.hi, i.hi);
        i.lo = a.lo;
    }
    define_range(s->sym, i);
    preflight_block(s->then_body, in);
}

static void preflight_block(Stmt *s, int in) {
    for (; s && !pre.files; s = s->next) {
        switch (s->kind) {
        case S_LET:
            define_range(s->sym, preflight_expr(s->e, s->indexes && s->e->type == &ty_int, in));
            break;
        case S_VAR:
            preflight_expr(s->e, false, in);
            define_range(s->sym, no_range());
            break;
        case S_ASSIGN:
            preflight_expr(s->target, false, in);
            preflight_expr(s->e, false, in);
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
        case S_RETURN: case S_CALL: case S_DROP:
            if (s->e) preflight_expr(s->e, false, in);
            break;
        case S_BREAK: case S_CONTINUE: /* the ranges cover all passes, also those that do not run */
            break;
        }
    }
}

/* Lists the names assigned in s; false if there are too many. The table could take
 * more, but the limit decides which C comes out, so it is the one of v0.7. */
static bool find_assigned(const Stmt *s) {
    for (; s; s = s->next) {
        if (!find_assigned(s->then_body) || !find_assigned(s->else_body)) return false;
        if (s->kind != S_ASSIGN || s->target->kind != E_VAR) continue;
        const int i = find_name(&s->target->name);
        if (i == MAX_ASSIGNED) return false;
        if (i < pre.assigned.count) continue;
        *(Token *)new_entry(&pre.assigned) = s->target->name;
        pre.assigned.count++;
    }
    return true;
}

/* The operands of a loop. Without a step, count and step are NULL. */
typedef struct {
    const char *start, *end, *step;
    const char *count;  /* how many passes */
} Loop;

/* Writes the preflight of loop s, unless a fast copy is not worth it: then it
 * writes nothing and returns false. */
static bool preflight(Stmt *s, const Loop *l, int in) {
    if (s->never || (uint64_t)s->hi - (uint64_t)s->lo < 8) return false; /* a few passes at most */
    pre.proven = pre.open = pre.assigned.count = 0;
    pre.nested = pre.files = false;
    if (!find_assigned(s->then_body)) return false;
    const size_t old_len = body.len;
    const int old_tmp = ntmp;
    const Used old_used = used;
    Operand *const mark = operands;
    Range index = new_range();
    pre.id++;
    pre.flag = ntmp;
    put_at(in, "bool ok_f%d = %s < %s; /* whether no index in this loop can be out of range */\n", pre.flag, l->start, l->end);
    put_at(in, "if (ok_f%d) {\n", pre.flag);
    if (is_constant(s->e) && is_constant(s->e2) && (!s->e3 || is_constant(s->e3))) {
        index = constants(s->lo, s->hi);
    } else {
        if (l->count) put_at(in + 1, "const int64_t %s = (int64_t)((uint64_t)%s + (%s - 1) * (uint64_t)%s);\n", index.hi, l->start, l->count, l->step);
        else put_at(in + 1, "const int64_t %s = %s - 1;\n", index.hi, l->end);
        put_at(in + 1, "(void)%s;\n", index.hi);
        index.lo = l->start;
    }
    define_range(s->sym, index);
    preflight_block(s->then_body, in + 1);
    put_at(in, "}\n");
    if (pre.proven > 0 && !pre.files && !(pre.nested && pre.open > 0)) return true;
    body.len = old_len;
    ntmp = old_tmp;
    used = old_used;
    release(mark);
    return false;
}

/* ---------- statements and expressions ---------- */

static const char *gen_expr(const Expr *e, int in);

/* An argument as it stands in the C call. The type is that of the parameter. A record
 * is always in a C variable, and the callee only reads it. */
static const char *gen_arg(const Expr *e, const Type *type, int in) {
    if (is_buffer(type)) return text("%s, %s", place(e), length(e));
    if (is_borrowed(type)) return place(e);
    const char *value = gen_expr(e, in);
    return is_record(type) ? text("&%s", value) : value;
}

static const char *gen_call(const Expr *e, int in) {
    if (e->fn == B_LEN) return length(e->args[0]);
    const char *arg[MAX_ARGS];
    for (int i = 0; i < e->nargs; i++) arg[i] = gen_arg(e->args[i], parameter(e, i), in);
    const char *t = new_temp();
    switch (e->fn) {
    case B_SYNC:
        put_at(in, "const int64_t %s = ok_%s(%s);\n", t, use(H_SYNC), arg[0]);
        break;
    case B_ADD_FITS:
        put_at(in, "const bool %s = ok_%s(%s, %s);\n", t, use(H_ADD_FITS), arg[0], arg[1]);
        break;
    case B_MIN:
        if (is_small(e->args[0]) && is_small(e->args[1]))
            put_at(in, "const int32_t %s = ok_%s((int32_t)%s, (int32_t)%s);\n", t, use(H_MIN32), arg[0], arg[1]);
        else
            put_at(in, "const int64_t %s = ok_%s(%s, %s);\n", t, use(H_MIN), arg[0], arg[1]);
        break;
    case B_CLAMP:
        if (e->safe && is_small(e->args[0]) && is_small(e->args[1]) && is_small(e->args[2])) {
            put_at(in, "const int32_t %s = ok_%s((int32_t)%s, (int32_t)%s, (int32_t)%s);\n", t, use(H_CLAMP32), arg[0], arg[1], arg[2]);
            break;
        }
        put_at(in, "int64_t %s;\n", t);
        put_checked(in, "ok_%s(%s, %s, %s, &%s)", use(H_CLAMP), arg[0], arg[1], arg[2], t);
        break;
    case B_WRAP_ADD: case B_WRAP_MUL:
        put_at(in, "const int64_t %s = ok_%s((uint64_t)%s %s (uint64_t)%s);\n", t, use(H_SIGNED), arg[0], e->fn == B_WRAP_ADD ? "+" : "*", arg[1]);
        break;
    default: /* read_at, write_at */
        put_at(in, "int64_t %s;\n", t);
        put_checked(in, "ok_%s(%s, %s, %s, %s, &%s)", use(e->fn == B_READ_AT ? H_READ_AT : H_WRITE_AT), arg[0], arg[1], arg[2], arg[3], t);
    }
    return t;
}

/* A call of an earlier function, which has the same C interface for everyone.
 * Nothing is assumed about what it does; the operands are constants, names and
 * temporaries, so it cannot change those that are already computed. The status of a host
 * function is not one of ours: whatever it is, if not 0, the caller gives OK_HOST. */
static const char *gen_fn_call(const Expr *e, int in) {
    const Fn *f = e->callee;
    const char *args = "", *t = NULL;
    for (int i = 0; i < e->nargs; i++) args = text("%s%s%s", args, i ? ", " : "", gen_arg(e->args[i], parameter(e, i), in));
    const int len = (int)f->name.len;
    if (has_result(f)) {
        t = new_temp();
        put_at(in, "%s%s = %s;\n", f->ret->c, t, is_record(f->ret) ? "{ 0 }" : "0");
        args = text("%s%s&%s", args, e->nargs ? ", " : "", t);
    }
    if (f->host) put_trap(ST_HOST, in, "ok_host_%.*s(%s) != 0", len, f->name.s, args);
    else put_checked(in, "ok_fn_%.*s(%s)", len, f->name.s, args);
    return t; /* NULL without a result */
}

static const char *gen_literal(const Expr *e, int in) {
    const char *value[MAX_FIELDS];
    for (int i = 0; i < e->nargs; i++) value[i] = gen_expr(e->args[i], in);
    const char *t = new_temp();
    put_at(in, "const %s%s = {", e->type->c, t);
    for (int i = 0; i < e->nargs; i++) {
        const Token *field = &member(&e->record->fields, i)->name;
        put("%s .f_%.*s = %s", i ? "," : "", (int)field->len, field->s, value[i]);
    }
    put(" };\n");
    return t;
}

/* A new temporary = a op b, where e is the operation and x and y are its
 * operands; x is NULL for a = 0. The only place that writes raw C arithmetic. */
static const char *gen_arith(const Expr *e, Tok op, const Expr *x, const char *a, const Expr *y, const char *b, int in) {
    static const Helper by_op[] = { H_ADD, H_SUB, H_MUL, H_DIV, H_MOD };
    const char *t = new_temp();
    if (e->safe && is_small(e) && (!x || is_small(x)) && is_small(y)) {
        if (x) put_at(in, "const int32_t %s = (int32_t)%s %s (int32_t)%s;\n", t, a, tok_text[op], b);
        else put_at(in, "const int32_t %s = -(int32_t)%s;\n", t, b);
    } else if (e->safe || (fast && e->proven == fast && op != T_SLASH && op != T_PERCENT)) {
        /* The operands may be int32_t, but the result may not fit it. A division
         * is too slow for a check to matter, unless the divisor is a constant. */
        if (x) put_at(in, "const int64_t %s = (int64_t)%s %s (int64_t)%s;\n", t, a, tok_text[op], b);
        else put_at(in, "const int64_t %s = -(int64_t)%s;\n", t, b);
    } else {
        put_at(in, "int64_t %s;\n", t);
        put_checked(in, "ok_%s(%s, %s, &%s)", use(by_op[op - T_PLUS]), a, b, t);
    }
    return t;
}

/* A new temporary = a op b for a bit operator. The operations are on unsigned numbers. A known range starts
 * at 0, so the result then needs no more than a cast. */
static const char *gen_bits(const Expr *e, const char *a, const char *b, int in) {
    const char *t = new_temp(), *op = tok_text[e->op];
    const bool shift = e->op == T_SHL || e->op == T_SHR;
    if (shift && !e->safe) {
        put_at(in, "int64_t %s;\n", t);
        put_checked(in, "ok_%s(%s, %s, &%s)", use(e->op == T_SHL ? H_SHL : H_SHR), a, b, t);
    } else if (e->op == T_SHR && e->a->lo < 0) {
        put_at(in, "const int64_t %s = ok_%s(%s, %s);\n", t, use(H_SHIFT_DOWN), a, b);
    } else if (shift && e->a->lo >= 0) {
        put_at(in, "const int64_t %s = (int64_t)((uint64_t)%s %s %s);\n", t, a, op, b);
    } else if (is_small(e) && is_small(e->a) && is_small(e->b)) {
        put_at(in, "const int32_t %s = (int32_t)((uint32_t)%s %s (uint32_t)%s);\n", t, a, op, b);
    } else if (e->lo >= 0) {
        put_at(in, "const %s%s = (%s)((uint64_t)%s %s (uint64_t)%s);\n", is_small(e) ? "int32_t " : "int64_t ", t,
               is_small(e) ? "int32_t" : "int64_t", a, op, b);
    } else {
        put_at(in, "const int64_t %s = ok_%s((uint64_t)%s %s (uint64_t)%s);\n", t, use(H_SIGNED), a, op, b);
    }
    return t;
}

/* An int64_t operand for an int32_t one. */
static const char *widen(const char *operand, int in) {
    const char *t = new_temp();
    put_at(in, "const int64_t %s = %s;\n", t, operand);
    return t;
}

/* Emits the statements that compute e and returns the operand that holds its
 * value. Operators become one statement each, in evaluation order, so
 * that a runtime error can return early and and/or can skip their right side.
 * Arithmetic and buffer accesses go through the checked helpers, except where
 * a range or a preflight has proven that the check cannot fail. An operand
 * naming a var stays valid for the whole expression because only statements
 * assign. Int operands can be int32_t or int64_t. */
static const char *gen_expr(const Expr *e, int in) {
    const char *a, *b, *t, *cast = "";
    switch (e->kind) {
    case E_INT: return int_constant(e->ival);
    case E_BOOL: return e->ival ? "true" : "false";
    case E_VAR: case E_FIELD: return place(e);
    case E_CALL: return gen_call(e, in);
    case E_FN_CALL: return gen_fn_call(e, in);
    case E_RECORD: return gen_literal(e, in);
    case E_TEXT:
        t = new_temp();
        put_at(in, "const char *const %s = ", t);
        put_text(e->s, e->len);
        put(";\n");
        return t;
    case E_NEG:
        a = gen_expr(e->a, in);
        return gen_arith(e, T_MINUS, NULL, "INT64_C(0)", e->a, a, in);
    case E_FLIP:
        a = gen_expr(e->a, in);
        t = new_temp();
        put_at(in, "const int64_t %s = ok_%s(~(uint64_t)%s);\n", t, use(H_SIGNED), a);
        return t;
    case E_NOT:
        a = gen_expr(e->a, in);
        t = new_temp();
        put_at(in, "const bool %s = !%s;\n", t, a);
        return t;
    case E_IF: /* only the selected branch is evaluated */
        a = gen_expr(e->a, in);
        t = new_temp();
        if (e->type == &ty_int && is_small(e)) cast = "(int32_t)";
        put_at(in, "%s%s;\n", *cast ? "int32_t " : e->type->c, t);
        put_at(in, "if (%s) {\n", a);
        b = gen_expr(e->b, in + 1);
        put_at(in + 1, "%s = %s%s;\n", t, cast, b);
        put_at(in, "} else {\n");
        b = gen_expr(e->c, in + 1);
        put_at(in + 1, "%s = %s%s;\n", t, cast, b);
        put_at(in, "}\n");
        return t;
    case E_INDEX:
        b = gen_expr(e->b, in);
        t = new_temp();
        if (fast && e->proven == fast) {
            put_at(in, "const int32_t %s = %s[%s];\n", t, place(e->a), b);
            return t;
        }
        put_at(in, "int64_t %s;\n", t);
        put_checked(in, "ok_%s(%s, %s, %s, &%s)", use(e->a->type->elem->get), place(e->a), length(e->a), b, t);
        return t;
    case E_BIN:
        break;
    }
    a = gen_expr(e->a, in);
    if (e->op == T_AND || e->op == T_OR) {
        t = new_temp();
        put_at(in, "bool %s = %s;\n", t, a);
        put_at(in, "if (%s%s) {\n", e->op == T_AND ? "" : "!", t);
        b = gen_expr(e->b, in + 1);
        put_at(in + 1, "%s = %s;\n", t, b);
        put_at(in, "}\n");
        return t;
    }
    b = gen_expr(e->b, in);
    if (is_arith(e->op)) return gen_arith(e, e->op, e->a, a, e->b, b, in);
    if (is_bits(e->op)) return gen_bits(e, a, b, in);
    if (e->a->type == &ty_int && is_small(e->a) && is_small(e->b)) { /* comparisons */
        cast = "(int32_t)";
    } else if (e->a->type == &ty_int) { /* C compilers warn about an int32_t and a constant beyond it */
        if (is_small(e->a) && e->b->kind == E_INT) a = widen(a, in);
        if (is_small(e->b) && e->a->kind == E_INT) b = widen(b, in);
    }
    t = new_temp();
    if (e->a->type == &ty_text) put_at(in, "const bool %s = strcmp(%s, %s) %s 0;\n", t, a, b, tok_text[e->op]);
    else put_at(in, "const bool %s = %s%s %s %s%s;\n", t, cast, a, tok_text[e->op], cast, b);
    return t;
}

static void gen_block(Stmt *s, int in);

/* One copy of a loop. */
static void gen_loop(Stmt *s, const Loop *l, int in) {
    const char *i = variable(&s->name);
    if (l->count) { /* counting passes: the index itself never goes past the last value */
        const int k = ++ntmp;
        put_at(in, "for (uint64_t ok_k%d = 0; ok_k%d < %s; ok_k%d++) {\n", k, k, l->count, k);
        put_at(in + 1, "const int64_t %s = (int64_t)((uint64_t)%s + ok_k%d * (uint64_t)%s);\n", i, l->start, k, l->step);
        put_at(in + 1, "(void)%s;\n", i);
    } else {
        put_at(in, "for (int64_t %s = %s; %s < %s; %s++) {\n", i, l->start, i, l->end, i);
    }
    gen_block(s->then_body, in + 1);
    put_at(in, "}\n");
}

/* The loop uses copies of the start, the end and the step because its body may
 * assign a var that they name. */
static void gen_for(Stmt *s, int in) {
    const char *start = gen_expr(s->e, in), *end = gen_expr(s->e2, in), *step = s->e3 ? gen_expr(s->e3, in) : NULL;
    Loop l = { .start = start, .end = new_temp() };
    put_at(in, "const int64_t %s = %s;\n", l.end, end);
    if (s->e3 && !(s->e3->kind == E_INT && s->e3->ival == 1)) {
        l.start = new_temp();
        l.step = new_temp();
        l.count = new_temp();
        put_at(in, "const int64_t %s = %s, %s = %s;\n", l.start, start, l.step, step);
        if (s->e3->lo <= 0) put_trap(ST_STEP, in, "%s <= 0", l.step);
        put_at(in, "const uint64_t %s = ok_%s(%s, %s, %s);\n", l.count, use(H_COUNT), l.start, l.end, l.step);
    }
    if (fast || checked || !preflight(s, &l, in)) {
        gen_loop(s, &l, in);
        return;
    }
    put_at(in, "if (ok_f%d) {\n", pre.flag);
    fast = pre.id;
    gen_loop(s, &l, in + 1);
    fast = 0;
    put_at(in, "} else {\n");
    checked = true;
    gen_loop(s, &l, in + 1);
    checked = false;
    put_at(in, "}\n");
}

/* The condition is a series of statements. Without a controlling expression, C
 * compilers cannot assume that the loop ends. */
static void gen_while(Stmt *s, int in) {
    put_at(in, "for (;;) {\n");
    const char *condition = gen_expr(s->e, in + 1);
    put_at(in + 1, "if (!%s) break;\n", condition);
    gen_block(s->then_body, in + 1);
    put_at(in, "}\n");
}

/* The index of the target, then the value, then the check of both, then the store. */
static void gen_assign(const Stmt *s, int in) {
    const Expr *to = s->target;
    const char *index = to->kind == E_INDEX ? gen_expr(to->b, in) : NULL, *value = gen_expr(s->e, in);
    if (!index) {
        put_at(in, "%s = %s;\n", place(to), value);
        return;
    }
    const Type *elem = to->a->type->elem;
    if (!fast || to->proven != fast) {
        put_checked(in, "ok_%s(%s, %s, %s, %s)", use(elem->put), place(to->a), length(to->a), index, value);
        return;
    }
    if (s->e->lo < elem->lo || s->e->hi > elem->hi)
        put_trap(ST_NARROW, in, "%s < %" PRId64 " || %s > %" PRId64, value, elem->lo, value, elem->hi);
    put_at(in, "%s[%s] = %s%s;\n", place(to->a), index, elem->cast, value);
}

static void gen_let(const Stmt *s, int in) {
    const char *value = gen_expr(s->e, in), *name = variable(&s->name);
    if (s->kind == S_LET && s->e->type == &ty_int && is_small(s->e))
        put_at(in, "const int32_t %s = (int32_t)%s;\n", name, value);
    else
        put_at(in, "%s%s%s = %s;\n", s->e->type->c, s->kind == S_LET ? "const " : "", name, value);
    put_at(in, "(void)%s;\n", name);
}

static void gen_block(Stmt *s, int in) {
    for (; s; s = s->next) {
        Operand *const mark = operands;
        const char *value;
        switch (s->kind) {
        case S_LET: case S_VAR:
            gen_let(s, in);
            break;
        case S_RETURN:
            value = s->e ? gen_expr(s->e, in) : NULL;
            put_return(in, value);
            break;
        case S_BREAK:
            put_at(in, "break;\n");
            break;
        case S_CONTINUE:
            put_at(in, "continue;\n");
            break;
        case S_CALL:
            gen_fn_call(s->e, in);
            break;
        case S_DROP:
            value = gen_expr(s->e, in);
            put_at(in, "(void)%s;\n", value);
            break;
        case S_IF:
            value = gen_expr(s->e, in);
            put_at(in, "if (%s) {\n", value);
            gen_block(s->then_body, in + 1);
            if (s->has_else) {
                put_at(in, "} else {\n");
                gen_block(s->else_body, in + 1);
            }
            put_at(in, "}\n");
            break;
        case S_ASSIGN:
            gen_assign(s, in);
            break;
        case S_FOR:
            gen_for(s, in);
            break;
        case S_WHILE:
            gen_while(s, in);
            break;
        }
        release(mark);
    }
}

/* ---------- C file and header ---------- */

static void print_signature(const Fn *f) {
    printf("%sfn %s%s%s", f->host ? "host " : "", f->usage, has_result(f) ? " -> " : "", f->ret->name);
}

static void print_c_signature(const Fn *f) {
    printf("int ok_%s_%.*s(", f->host ? "host" : "fn", (int)f->name.len, f->name.s);
    for (int i = 0; i < f->params.count; i++) {
        const Member *p = member(&f->params, i);
        const int len = (int)p->name.len;
        if (i > 0) printf(", ");
        if (is_record(p->type)) printf("const %s*ok_p_%.*s", p->type->c, len, p->name.s);
        else printf("%sok_v_%.*s", p->type->c, len, p->name.s);
        if (is_buffer(p->type)) printf(", int64_t ok_n_%.*s", len, p->name.s);
    }
    if (has_result(f)) printf("%s%s*ok_out)", f->params.count ? ", " : "", f->ret->c);
    else printf("%s)", f->params.count ? "" : "void");
}

/* The C types of the records. The host can include the headers of several files,
 * and -include one ahead of the emitted C, so each type is defined only once.
 * Two files can declare the same record, but not one name with other fields. */
static void print_records(void) {
    for (int k = 0; k < records.count; k++) {
        const Record *r = record_at(k);
        const char *name = r->type->name;
        printf("/* record %s */\n#ifndef OK_REC_%s\n#define OK_REC_%s 0x%016" PRIx64 "u\ntypedef struct {\n", r->usage,
               name, name, r->shape);
        for (int i = 0; i < r->fields.count; i++) {
            const Member *m = member(&r->fields, i);
            printf("    %sf_%.*s;\n", m->type->c, (int)m->name.len, m->name.s);
        }
        printf("} ok_rec_%s;\n#elif OK_REC_%s != 0x%016" PRIx64 "u\n", name, name, r->shape);
        printf("#error \"another OkLang file declares record %s with other fields\"\n#endif\n\n", name);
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

/* One more sentence for the comment about ok_out, if the program needs it. */
static const char *no_result_note(bool host) {
    for (int i = 0; i < fns.count; i++)
        if (fn_at(i)->host == host && !has_result(fn_at(i))) return "\n * One without a result has no ok_out.";
    return "";
}

static bool has_host(void) { /* a host function */
    for (int i = 0; i < fns.count; i++)
        if (fn_at(i)->host) return true;
    return false;
}

/* What the C program has to define. The type is never complete here. */
static void print_host(void) {
    if (!host_type) return;
    puts("/* The context of the C program behind a Host. Never NULL; only passed on. */\ntypedef struct ok_host ok_host;\n");
    if (!has_host()) return;
    printf("/* The C program defines these. Each returns 0 and stores the result in *ok_out. Any\n"
           " * other status stops the function that called it, which then returns 8 (OK_HOST).%s */\n", no_result_note(true));
    for (int i = 0; i < fns.count; i++)
        if (fn_at(i)->host) print_declaration(fn_at(i));
    puts("");
}

/* The include guard names the interface, not only the file, so that it never
 * hides a different one. */
static void emit_header(void) {
    uint64_t h = HASH_START;
    for (int i = 0; i < records.count; i++) h = hash(h, record_at(i)->usage);
    for (int i = 0; i < fns.count; i++) {
        const Fn *f = fn_at(i);
        h = hash(hash(hash(h, f->host ? "host " : ""), f->usage), f->ret->name);
    }
    puts("/* Generated by OkLang (ok header). Do not edit. */");
    for (int i = 0; i < 2; i++)
        printf("#%s OK_H_%.*s_%016" PRIx64 "\n", i ? "define" : "ifndef", (int)fn->name.len, fn->name.s, h);
    puts("\n#include <stdbool.h>\n#include <stdint.h>\n\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n");
    print_records();
    print_host();
    printf("/* Each function returns 0 and stores the result in *ok_out, or returns another\n"
           " * status and leaves *ok_out untouched. ok_n_ is a length in elements.%s */\n", no_result_note(false));
    for (int i = 0; i < fns.count; i++)
        if (!fn_at(i)->host) print_declaration(fn_at(i));
    puts("\n#ifdef __cplusplus\n}\n#endif\n#endif");
}

static bool has_borrowed(const Fn *f) { /* a Bytes, Samples, File or Host parameter */
    for (int i = 0; i < f->params.count; i++)
        if (is_borrowed(member(&f->params, i)->type)) return true;
    return false;
}

static bool has_record(const Fn *f) { /* as a parameter or as the result */
    for (int i = 0; i < f->params.count; i++)
        if (is_record(member(&f->params, i)->type)) return true;
    return is_record(f->ret);
}

static void print_function(const Fn *f) {
    print_c_signature(f);
    puts(";\n");
    print_c_signature(f);
    puts(" {");
    puts("    int ok_e = OK_OK; /* status of the last checked operation */\n    (void)ok_e;");
    for (int i = 0; i < f->params.count; i++) {
        const Member *p = member(&f->params, i);
        const int len = (int)p->name.len;
        if (is_record(p->type)) printf("    const %sok_v_%.*s = *ok_p_%.*s;\n", p->type->c, len, p->name.s, len, p->name.s);
        printf("    (void)ok_v_%.*s;\n", len, p->name.s);
        if (is_buffer(p->type)) printf("    (void)ok_n_%.*s;\n", len, p->name.s);
    }
    fwrite(body.s + f->code, 1, f->code_len, stdout);
    puts("}");
}

/* For the last function, which is the current one. */
static void emit_main(void) {
    bool int_param = false;
    const int nparams = fn->params.count;
    for (int i = 0; i < nparams; i++)
        if (member(&fn->params, i)->type == &ty_int) int_param = true;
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
    printf("    if (argc != %d) {\n        fprintf(stderr, \"usage: %%s", nparams + 1);
    for (int i = 0; i < nparams; i++) {
        const Member *p = member(&fn->params, i);
        printf(" <%.*s: %s>", (int)p->name.len, p->name.s, p->type->name);
    }
    puts("\\n\", argc > 0 ? argv[0] : \"prog\");\n        return 2;\n    }");
    for (int i = 0; i < nparams; i++) {
        const Member *p = member(&fn->params, i);
        const int n = i + 1, len = (int)p->name.len;
        const char *name = p->name.s;
        switch (p->type->kind) {
        case TK_INT:
            printf("    int64_t ok_a%d;\n    if (!ok_parse_int(argv[%d], &ok_a%d)) {\n", n, n, n);
            printf("        fprintf(stderr, \"error: argument %d (%.*s) must be an Int in the 64-bit range, got '%%s'\\n\", argv[%d]);\n",
                   n, len, name, n);
            puts("        return 2;\n    }");
            break;
        case TK_BOOL:
            printf("    const bool ok_a%d = strcmp(argv[%d], \"true\") == 0;\n", n, n);
            printf("    if (!ok_a%d && strcmp(argv[%d], \"false\") != 0) {\n", n, n);
            printf("        fprintf(stderr, \"error: argument %d (%.*s) must be true or false, got '%%s'\\n\", argv[%d]);\n",
                   n, len, name, n);
            puts("        return 2;\n    }");
            break;
        case TK_TEXT:
            printf("    const char *const ok_a%d = argv[%d];\n", n, n);
            break;
        default: /* borrowed: emit_file leaves the wrapper out */
            break;
        }
    }
    printf("    %sresult;\n    const int status = ok_fn_%.*s(", fn->ret->c, (int)fn->name.len, fn->name.s);
    for (int i = 0; i < nparams; i++) printf("ok_a%d, ", i + 1);
    puts("&result);\n"
         "    if (status != OK_OK) {\n"
         "        fprintf(stderr, \"runtime error: %s\\n\", status == OK_OVERFLOW ? \"Int overflow\"");
    for (int i = ST_STEP; i < NSTATUSES; i++) /* those before it need a buffer, which this function does not have */
        if (used.status[i]) printf("                : status == %s ? \"%s\"\n", statuses[i].name, statuses[i].text);
    puts("                : \"division by zero\");\n"
         "        return 3;\n"
         "    }");
    if (fn->ret == &ty_int) puts("    printf(\"%\" PRId64 \"\\n\", result);");
    else if (fn->ret == &ty_bool) puts("    puts(result ? \"true\" : \"false\");");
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
    for (int i = 0; i < fns.count; i++) {
        Fn *f = fn_at(i);
        if (has_borrowed(f)) borrowed = true;
        f->code = body.len;
        gen_block(f->body, 1);
        if (f->reaches_end) put_return(1, NULL);
        f->code_len = body.len - f->code;
    }
    if (borrowed) used.status[ST_INDEX] = used.status[ST_NARROW] = used.status[ST_TRANSFER] = true;
    const bool files = used.helper[H_READ_AT] || used.helper[H_WRITE_AT] || used.helper[H_SYNC];
    puts("/* Generated by OkLang (ok emit). Do not edit. */");
    for (int i = 0; i < fns.count; i++) {
        printf("/* ");
        print_signature(fn_at(i));
        puts(" */");
    }
    if (files)
        puts("#ifndef _POSIX_C_SOURCE\n#define _POSIX_C_SOURCE 200809L /* pread, pwrite, fsync */\n#endif\n"
             "#ifndef _FILE_OFFSET_BITS\n#define _FILE_OFFSET_BITS 64\n#endif\n"
             "#include <errno.h>\n#include <sys/types.h>\n#include <unistd.h>");
    puts("#include <inttypes.h>\n#include <stdbool.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n");
    puts("#define OK_OK 0\n#define OK_OVERFLOW 1\n#define OK_DIV_ZERO 2");
    bool more = false; /* than overflow and division by zero */
    for (int i = ST_INDEX; i < NSTATUSES; i++) {
        if (!used.status[i]) continue;
        const int n = printf("#define %s %d", statuses[i].name, i);
        printf("%*s/* %s */\n", 22 - n, "", statuses[i].text);
        more = true;
    }
    puts("");
    if (files) puts("_Static_assert(sizeof(off_t) == 8, \"OkLang needs 64-bit file offsets\");\n");
    for (int h = 0; h < NHELPERS; h++)
        if (used.helper[h]) print_helper((Helper)h);
    print_records();
    print_host();
    puts(fns.count == 1 ? "/* The function itself. Returns OK_OK and stores the result in *ok_out, or"
                        : "/* The functions. Each returns OK_OK and stores the result in *ok_out, or");
    printf("%s%s */\n", more ? " * returns another OK_ code and leaves *ok_out untouched; elements and file\n"
                              " * data written before that stay written. ok_n_ is a length in elements."
                            : " * returns OK_OVERFLOW / OK_DIV_ZERO and leaves *ok_out untouched.", no_result_note(false));
    for (int i = 0; i < fns.count; i++) {
        if (fn_at(i)->host) continue;
        if (i > 0) puts("");
        print_function(fn_at(i));
    }
    if (has_host())
        puts("\n/* No command-line wrapper: only native code can define the host functions. */");
    else if (has_borrowed(fn))
        puts("\n/* No command-line wrapper: only native code can pass Bytes, Samples and File. */");
    else if (has_record(fn))
        puts("\n/* No command-line wrapper: only native code can pass and receive records. */");
    else if (!has_result(fn))
        puts("\n/* No command-line wrapper: the function has no result to print. */");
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
