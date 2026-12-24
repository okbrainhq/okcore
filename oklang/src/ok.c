/* ok.c - OkLang proof of concept: a file of typed functions -> C11.
 *
 * Pipeline: read -> lex + parse -> type check -> emit. Nothing is emitted
 * until the whole program has passed the checker. The first error is reported as
 * FILE:LINE:COL and ends the process. Memory is not freed, except the operands of
 * a statement that has been written: the compiler is a short-lived process working
 * on a few small files.
 *
 * User text never reaches the C output raw: names get an ok_ prefix, Int and float
 * literals are re-printed from their value and Text literals are re-escaped. The exceptions are the names that
 * C has given (see "what C declares"), which are identifiers, and the path of a header, which has only the characters of one.
 *
 * The words added after v0.2 (var, for, in, step, record, use, host, while, const, state, include, extern, as,
 * handle, nullable, break, continue, drop, mut, ref, len, Bytes, Samples, File, Host and the built-in function names)
 * are recognized by position and are not reserved, so every older program keeps its
 * meaning. The types F32, F64, U8, Size, ... and the functions that came with v0.8 are not reserved either: a
 * record or a function of the program with such a name is used instead, where it is visible.
 *
 * A record is a value; a state is memory that belongs to somebody else, or to a 'var' of a function, and its
 * fields can be assigned. What a program does with it is always about a place in it: see "paths" below. A state can also
 * have pointers to buffers that the C program owns ("buffer fields"), with their lengths next to them. An 'extern state' is
 * a view of a struct that C declares, and the C compiler compares the two.
 *
 * A function can call the ones before it in the file, and nothing else besides
 * the built-in functions. So a call is resolved while it is parsed, there is no
 * recursion, and the C functions need no declarations ahead of their use. The
 * same goes for records: a type or a literal names one that is declared above it. A
 * constant is computed when it is parsed, and each use of it below becomes a literal; only a
 * table of constants has a name in C.
 *
 * A file can use the functions, records and constants of other files, its modules (see
 * "modules" below). They are parsed first, once each, into the same tables, so
 * the C of a program with modules is that of one file with everything in it.
 *
 * A host function is only declared here; the C program defines it. Nothing is
 * assumed about its result or about the buffers that it was given. Only a
 * function with a Host parameter can call one, or contain a 'while' loop. An 'extern fn' is a function that
 * C has already, with a signature of its own: see "functions of C". A handle is a pointer that only such functions look behind.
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
/* For tests, which compare with a compiler that has less of it: with 0 no loop is written twice, and with 1 all of a
 * preflight is next to its loop, and nothing before the loop around. See "loop preflight". */
#ifndef OKLANG_PREFLIGHT
#define OKLANG_PREFLIGHT 2
#endif
/* Also for tests: a state whose name starts with this counts as one that has more than plain data. One with a buffer field, a handle or
 * a view in it is not plain by itself. */
#ifndef OKLANG_NOT_PLAIN
#define OKLANG_NOT_PLAIN ""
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
#define MAX_INCLUDES 256  /* C headers in a program */
#define MAX_ALL_CONSTS 4096
#define MAX_FIELDS 64     /* fields in a record */
#define MAX_STATE_FIELDS 256 /* fields in a state */
#define MAX_STATE INT32_MAX /* bytes of a state: an object of that size is possible on every target */
#define MAX_DIMENSIONS 3  /* of an array in a state */
#define MAX_STEPS 16      /* fields and indexes in a path */
#define MAX_DEPTH 100     /* nesting of blocks and expressions */
#define MAX_SYMS 1024     /* names visible at once */
#define MAX_ASSIGNED 1024 /* names that a loop assigns, for it to get a preflight */
#define MAX_ARGS 4        /* arguments of a built-in function */
#define MAX_TABLE 4096    /* elements of a table of constants */
#define MAX_ARRAYS 65536  /* bytes of the arrays and states that a function declares */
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
    T_AND_BITS, T_OR_BITS, T_XOR, T_SHL, T_SHR, T_FLIP, /* v0.8; T_AND_BITS..T_SHR have two operands */
    T_FLOAT
} Tok;

static const char *const tok_text[] = {
    "end of file", "name", "Int literal", "Text literal",
    "fn", "let", "if", "then", "else", "return", "true", "false", "and", "or", "not",
    "Int", "Text", "Bool",
    "(", ")", "{", "}", ",", ":", ";", "->",
    "=", "==", "!=", "<", "<=", ">", ">=",
    "+", "-", "*", "/", "%",
    "[", "]", "..", ".",
    "&", "|", "^", "<<", ">>", "~",
    "float literal"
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
    case T_NAME: case T_INT: case T_FLOAT:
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

static bool is_digit_at(size_t p) { return p < src_len && is_digit(src[p]); }

/* Whether a part of a float literal starts here: a point or an exponent, each with a digit after it. */
static bool at_fraction(void) { return pos < src_len && src[pos] == '.' && is_digit_at(pos + 1); }
static bool at_exponent(void) {
    return pos < src_len && src[pos] == 'e' && (is_digit_at(pos + 1) || (pos + 1 < src_len && src[pos + 1] == '-' && is_digit_at(pos + 2)));
}

/* The rest of a float literal: DIGITS [ "." DIGITS ] [ "e" [ "-" ] DIGITS ], after the first digits, with at least
 * one of the two parts. Its value depends on the type that it gets; see "float literals". */
static void lex_float(size_t start) {
    if (at_fraction())
        for (pos++; is_digit_at(pos); pos++) { }
    if (at_exponent())
        for (pos += 2; is_digit_at(pos); pos++) { }
    if (pos < src_len && is_word(src[pos]))
        fail(line, col + (int)(pos - start), "unexpected '%c' in float literal (it is like 0.5, 1e-10 or 2.5e3, and what it is used with "
             "decides its type)", src[pos]);
    tok.kind = T_FLOAT;
    tok.len = pos - start;
}

/* Decimal digits, or 0x and hexadecimal ones. Only a decimal literal can be 2^63, for a '-' before it.
 * With a point or an exponent, it is a float literal. */
static void lex_number(size_t start) {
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
    if (!hex && !v1 && (at_fraction() || at_exponent())) {
        lex_float(start);
        return;
    }
    if (at_fraction())
        fail(line, at, hex ? "hexadecimal literals have no decimal point" : "Int literals have no decimal point; there are no fractional numbers");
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
        lex_number(start);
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
    H_ABS, H_MAX, H_MAX32, H_MIN_F32, H_MIN_F64, H_MAX_F32, H_MAX_F64,
    H_TO_INT, H_ROUND_EVEN, H_ROUND_SAT, H_F32_BITS, H_F32_FROM_BITS,
    H_GET_I8, H_GET_U16, H_GET_U32, H_GET_I32, H_GET_U64, H_GET_I64, H_GET_F32, H_GET_F64,
    H_PUT_I8, H_PUT_U16, H_PUT_U32, H_PUT_I32, H_PUT_U64, H_PUT_I64, H_PUT_F32, H_PUT_F64,
    H_SLICE, H_COPY, H_TEXT_LEN, H_TEXT_IS, H_COUNTER, H_LEAST, H_END, H_EXTENT,
    H_FITS_SIZE, H_GET_SIZE, H_PUT_SIZE, H_SIZE_EXTENT,
    NHELPERS
} Helper;

/* Every type exists once, so types are compared by address. Those of the language
 * are the ty_ constants, those that a program makes are in the table 'types'.
 *
 * Buffers, among them Bytes and Samples, and File are borrowed: only a parameter can have such a type,
 * and only indexing and calls accept it. So is Host, which only calls accept.
 *
 * A TK_BUFFER with a size is an array that a function declares, one in a state, or a table of constants. It is used
 * like a buffer parameter, and its length is known here. Only one in a state can have arrays as elements.
 *
 * As a field of a state, a TK_BUFFER without a size is a pointer, whose length is in the Member. It has the same type as a
 * buffer parameter, and an array in a state can have such pointers as elements.
 *
 * TK_STATE is a struct in memory. Each state has two types, a read-only one, which also stands for the state as a
 * field and as an element, and one that can be changed ("mut").
 *
 * TK_STORED is the form of a value in memory. No expression has such a type: an
 * element is read as a 'value', and has to fit lo..hi when it is stored. U64 is the one that
 * reinterprets: it holds the 64 bits of an Int. Size, Char and Void are there for what C declares: size_t, of which a value
 * that is no Int stops the function; char, which is read and written as an unsigned char; and the bytes behind a void *,
 * which has no 'value', so it is no number, and only a buffer can have it as elements. Inside a function, the
 * pointer of a Char[] or a Void[] is always a uint8_t *; see "views".
 *
 * TK_HANDLE is a pointer to something of C that the program never looks at. Only C makes one, and it is the address of
 * something for as long as the function runs, or NULL if the type is 'nullable'. Each has these two types.
 *
 * TK_NONE is the result of a function without one. A call of it is a statement.
 *
 * TK_FLOAT is F32 and F64, and ty_open for an expression whose float literals can still become
 * both; see "types of float literals". No other part of the compiler sees ty_open. */
typedef enum { TK_INT, TK_TEXT, TK_BOOL, TK_RECORD, TK_BUFFER, TK_FILE, TK_HOST, TK_STORED, TK_NONE, TK_FLOAT, TK_STATE, TK_HANDLE } TypeKind;

typedef struct Type {
    TypeKind kind;
    const char *name;
    const char *c;               /* the C type, up to the name that it declares */
    const struct Record *record; /* TK_RECORD, TK_STATE, TK_HANDLE */
    const struct Type *elem;     /* TK_BUFFER: the type of its elements in memory: TK_STORED, a state, and in a state also Bool or a buffer */
    bool writable;               /* TK_BUFFER, TK_STATE; an array in a state says nothing about that itself */
    bool nullable;               /* TK_HANDLE */
    int64_t size;                /* TK_BUFFER: the length of an array or a table, else 0 */
    const struct Type *value;    /* these are for TK_STORED */
    const char *cast;            /* also for TK_FLOAT */
    int64_t lo, hi;
    Helper get, put;             /* checked access to an element */
    int bytes, align;            /* of everything that can be in memory: also for ty_bool, a TK_STATE, and a TK_BUFFER with a size */
    int bytes32, align32;        /* the same where a pointer has 4 bytes; it has 8 for the two above */
    struct Type *next;           /* TK_BUFFER: see buffer_type */
} Type;

static const Type ty_int = { .kind = TK_INT, .name = "Int", .c = "int64_t " };
static const Type ty_text = { .kind = TK_TEXT, .name = "Text", .c = "const char *" };
static const Type ty_bool = { .kind = TK_BOOL, .name = "Bool", .c = "bool ", .bytes = 1, .align = 1, .bytes32 = 1, .align32 = 1 };
#define STORED(type, ctype, value_type, low, high, helper, n) \
    { .kind = TK_STORED, .name = #type, .c = #ctype " ", .value = &(value_type), .cast = "(" #ctype ")", .lo = (low), .hi = (high), \
      .get = H_GET_##helper, .put = H_PUT_##helper, .bytes = (n), .align = (n), .bytes32 = (n), .align32 = (n) }
static const Type ty_f32 = { .kind = TK_FLOAT, .name = "F32", .c = "float ", .cast = "(float)" };
static const Type ty_f64 = { .kind = TK_FLOAT, .name = "F64", .c = "double ", .cast = "(double)" };
static const Type ty_u8 = STORED(U8, uint8_t, ty_int, 0, UINT8_MAX, U8, 1);
static const Type ty_i16 = STORED(I16, int16_t, ty_int, INT16_MIN, INT16_MAX, I16, 2);
static const Type stored_types[] = { /* those of v0.8 */
    STORED(I8, int8_t, ty_int, INT8_MIN, INT8_MAX, I8, 1), STORED(U16, uint16_t, ty_int, 0, UINT16_MAX, U16, 2),
    STORED(U32, uint32_t, ty_int, 0, UINT32_MAX, U32, 4), STORED(I32, int32_t, ty_int, INT32_MIN, INT32_MAX, I32, 4),
    STORED(U64, uint64_t, ty_int, INT64_MIN, INT64_MAX, U64, 8), STORED(I64, int64_t, ty_int, INT64_MIN, INT64_MAX, I64, 8),
    STORED(F32, float, ty_f32, INT64_MIN, INT64_MAX, F32, 4), STORED(F64, double, ty_f64, INT64_MIN, INT64_MAX, F64, 8),
};
static const Type ty_size = { .kind = TK_STORED, .name = "Size", .c = "size_t ", .value = &ty_int, .cast = "(size_t)", .lo = 0, .hi = INT64_MAX,
                              .get = H_GET_SIZE, .put = H_PUT_SIZE, .bytes = 8, .align = 8, .bytes32 = 4, .align32 = 4 };
static const Type ty_char = { .kind = TK_STORED, .name = "Char", .c = "char ", .value = &ty_int, .cast = "(uint8_t)", .lo = 0, .hi = UINT8_MAX,
                              .get = H_GET_U8, .put = H_PUT_U8, .bytes = 1, .align = 1, .bytes32 = 1, .align32 = 1 };
static const Type ty_void = { .kind = TK_STORED, .name = "Void", .c = "void ", .bytes = 1, .align = 1, .bytes32 = 1, .align32 = 1 };
static const Type ty_bytes = { .kind = TK_BUFFER, .name = "Bytes", .c = "uint8_t *", .elem = &ty_u8, .writable = true };
static const Type ty_samples = { .kind = TK_BUFFER, .name = "Samples", .c = "int16_t *", .elem = &ty_i16, .writable = true };
static const Type ty_octets = { .kind = TK_BUFFER, .name = "U8[]", .c = "const uint8_t *", .elem = &ty_u8, .bytes = 8, .align = 8, .bytes32 = 4, .align32 = 4 };
static const Type ty_file = { .kind = TK_FILE, .name = "File", .c = "int " };
static const Type ty_host = { .kind = TK_HOST, .name = "Host", .c = "ok_host *" };
static const Type ty_none = { .kind = TK_NONE, .name = "" };
static const Type ty_open = { .kind = TK_FLOAT, .name = "F64", .c = "double " };

/* In the table of built-in functions: what an argument can be, and "the type of the first argument" for a result. */
static const Type ty_any_float = { .kind = TK_FLOAT, .name = "F32 or F64" };
static const Type ty_any_number = { .kind = TK_FLOAT, .name = "Int, F32 or F64" };

static Table types = TABLE(Type);

static bool is_buffer(const Type *t) { return t->kind == TK_BUFFER; }
static bool is_array(const Type *t) { return is_buffer(t) && t->size > 0; }
static bool is_pointer(const Type *t) { return is_buffer(t) && t->size == 0; }
static bool is_record(const Type *t) { return t->kind == TK_RECORD; }
static bool is_state(const Type *t) { return t->kind == TK_STATE; }
static bool is_handle(const Type *t) { return t->kind == TK_HANDLE; }
static bool is_float(const Type *t) { return t->kind == TK_FLOAT; }
static bool is_borrowed(const Type *t) { return is_buffer(t) || t->kind == TK_FILE || t->kind == TK_HOST; }
static bool is_number(const Type *elem) { return elem->kind == TK_STORED && elem->value && (elem->value == &ty_int || is_float(elem->value)); }
static bool is_wide(const Type *stored) { return stored->lo < INT32_MIN || stored->hi > INT32_MAX; } /* an Int that need not fit in int32_t */
static bool is_u64(const Type *stored) { return stored->get == H_GET_U64; }
static bool is_byte(const Type *elem) { return elem == &ty_char || elem == &ty_void; } /* of C; a U8 has its own pointers */

static bool typed_buffers; /* whether the program has any with a type of v0.8, or a state */
static bool bit_operators; /* or an operator on bits */
static int nstates;        /* how many states are declared so far, also in other files */
static int npointers;      /* and buffer fields in them */
static int nhandles;       /* and how many handles; and functions of C */
static int nexternal;
static bool c_types;       /* whether there is an 'include', an 'extern' or an 'as' so far: the names Size, Char and Void are only known then */

/* What an array has as elements, and those as elements, down to something that is no array. */
static const Type *innermost(const Type *t) {
    while (is_array(t)) t = t->elem;
    return t;
}

/* The type T[] or mut T[], or T[size] of an array or a table. */
static const Type *buffer_type(const Type *elem, bool writable, int64_t size) {
    static Type *lists[1024]; /* the ones that exist, by elements and size */
    Type **const list = &lists[((uintptr_t)elem / sizeof *elem + (uint64_t)size) % 1024];
    typed_buffers = true;
    if (elem == &ty_u8 && !writable && size == 0) return &ty_octets;
    for (const Type *t = *list; t; t = t->next)
        if (t->elem == elem && t->writable == writable && t->size == size) return t;
    Buf name = { 0 }, c = { 0 };
    const Type *base = innermost(elem), *const pointer = is_pointer(base) ? base : NULL;
    if (pointer) base = pointer->elem;
    if (size > 0) add(&name, "%s%s[%" PRId64 "]", pointer && pointer->writable ? "mut " : "", base->name, size);
    else add(&name, "%s%s[]", writable ? "mut " : "", elem->name);
    for (const Type *t = elem; is_array(t); t = t->elem) add(&name, "[%" PRId64 "]", t->size);
    if (pointer) add(&name, "[]");
    add(&c, "%s%s*", writable ? "" : "const ", elem->c);
    Type *t = new_entry(&types);
    *t = (Type){ .kind = TK_BUFFER, .name = name.s, .c = c.s, .elem = elem, .writable = writable, .size = size,
                 .bytes = size > 0 ? (int)(size * elem->bytes) : 8, .align = size > 0 ? elem->align : 8,
                 .bytes32 = size > 0 ? (int)(size * elem->bytes32) : 4, .align32 = size > 0 ? elem->align32 : 4, .next = *list };
    types.count++;
    return *list = t;
}

/* A file of the program. The given one is the first. */
typedef struct {
    const char *name;   /* NAME, for the file NAME.ok */
    const char *path;
    Table uses;         /* of const Module *: those that it names, and no others, are visible in it */
    int nfns, nrecords, nconsts;
    int nexternal;      /* of its functions: those of C */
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
    bool fixed;         /* in a state: it is the length of a buffer field, or a state with that in it, or 'constant'. Only the C program changes it */
    bool constant;      /* in a view: it is const in C */
    Table path;         /* the rest is for a buffer field, or an array of them. Of Token: the field that is the length, if it is one */
    const char *length; /* the length as it is in the source; a constant as a number */
    const char *c_length; /* and in C: a constant, or f_NAME.f_NAME in the struct with the buffer field */
    const Type *length_type; /* that of the field; NULL for a constant */
    int64_t longest;    /* which it cannot exceed */
    int64_t least;      /* the rest is for a parameter of a C function. A buffer: how many elements the function needs; 0 if its length is a parameter, */
    int count;          /* this one */
    bool counted;       /* it is the length of buffers, so a call does not write it */
} Member;

static Member *member(const Table *t, int i) { return entry(t, i); }
static void add_member(Table *t, Token name, const Type *type) {
    *(Member *)new_entry(t) = (Member){ .name = name, .type = type };
    t->count++;
}

/* A record is a flat value that never changes. A state is declared in the same way, and the names of both are unique
 * together, so it is one of these too; but its fields have types of memory. It is laid out like the C struct. So is a handle, which has no fields. */
typedef struct Record {
    Token name;
    Table fields;          /* of Member: Int, Bool, F32 or F64; in a state TK_STORED, Bool, a state, a buffer field, or an array of these */
    const Type *type;
    const char *usage;     /* NAME { FIELD: TYPE, ... } */
    uint64_t shape;        /* hash of the usage */
    const Module *module;  /* where it is declared */
    bool handle;           /* 'extern handle': the name is that of a type in C */
    const Type *nullable;  /* nullable NAME */
    bool constant;         /* the pointer is a const NAME * */
    bool state;            /* the rest is for a state */
    const Type *changing;  /* mut NAME */
    bool plain;            /* all in it is numbers, Bool, and arrays and states of these. Only such a state can be copied,
                            * cleared, or be a 'var'. Not plain are a buffer field, a handle and a view, and what is around them. */
    bool cleared;          /* the C has a function that clears it */
    const char *tag;       /* the name of its struct in C, if the program gives it one: then the fields have their own names in C, too. Else NULL */
    bool view;             /* 'extern state': C defines the struct, and it can have more fields */
    bool open;             /* only C knows its size: it is a view, or there is one in it. Then Type.bytes and .align are 1, or less than the real ones */
    int number;            /* its place in 'records' */
} Record;

static Table records = TABLE(Record);
static Record *record_at(int i) { return entry(&records, i); }

/* A program can have functions with the names of those from B_NEW on. They came with v0.8, and
 * where such a function is visible, the name means it and not the built-in one. */
typedef enum {
    B_LEN, B_READ_AT, B_WRITE_AT, B_SYNC, B_ADD_FITS, B_MIN, B_CLAMP, B_WRAP_ADD, B_WRAP_MUL, B_ABS, B_MAX,
    B_F32, B_F64, B_TRUNC, B_ROUND_EVEN, B_ROUND_SAT, B_F32_BITS, B_F32_FROM_BITS, B_IS_NAN, B_IS_FINITE,
    B_SQRT, B_FLOOR, B_CEIL, B_ROUND, B_SIN, B_COS, B_TAN, B_EXP, B_EXP2, B_EXPM1, B_LOG, B_LOG1P, B_LOG2, B_LOG10, B_TANH,
    B_POW, B_COPYSIGN, /* B_SQRT..B_COPYSIGN have the name of their C function */
    B_BYTES, B_TEXT_LEN, B_TEXT_IS, B_COPY, B_FILL, B_CLEAR, B_IS_NULL,
    NBUILTINS
} Builtin;
#define B_NEW B_WRAP_ADD
#define MATH(name) { name, name "(x)", &ty_any_float, 1, { &ty_any_float } }
static const struct {
    const char *name, *usage;
    const Type *result;
    int nargs;
    const Type *args[MAX_ARGS]; /* len takes any buffer; copy, fill, clear and is_null have rules of their own */
} builtins[NBUILTINS] = {
    { "len", "len(buffer)", &ty_int, 1, { &ty_bytes } },
    { "read_at", "read_at(file, bytes, offset, count)", &ty_int, 4, { &ty_file, &ty_bytes, &ty_int, &ty_int } },
    { "write_at", "write_at(file, bytes, offset, count)", &ty_int, 4, { &ty_file, &ty_bytes, &ty_int, &ty_int } },
    { "sync", "sync(file)", &ty_int, 1, { &ty_file } },
    { "add_fits", "add_fits(x, y)", &ty_bool, 2, { &ty_int, &ty_int } },
    { "min", "min(a, b)", &ty_any_number, 2, { &ty_any_number, &ty_any_number } },
    { "clamp", "clamp(x, lo, hi)", &ty_int, 3, { &ty_int, &ty_int, &ty_int } },
    { "wrap_add", "wrap_add(a, b)", &ty_int, 2, { &ty_int, &ty_int } },
    { "wrap_mul", "wrap_mul(a, b)", &ty_int, 2, { &ty_int, &ty_int } },
    { "abs", "abs(x)", &ty_any_number, 1, { &ty_any_number } },
    { "max", "max(a, b)", &ty_any_number, 2, { &ty_any_number, &ty_any_number } },
    { "f32", "f32(x)", &ty_f32, 1, { &ty_any_number } },
    { "f64", "f64(x)", &ty_f64, 1, { &ty_any_number } },
    { "trunc", "trunc(x)", &ty_int, 1, { &ty_any_float } },
    { "round_even", "round_even(x)", &ty_int, 1, { &ty_any_float } },
    { "round_sat", "round_sat(x, lo, hi)", &ty_int, 3, { &ty_any_float, &ty_int, &ty_int } },
    { "f32_bits", "f32_bits(x)", &ty_int, 1, { &ty_f32 } },
    { "f32_from_bits", "f32_from_bits(i)", &ty_f32, 1, { &ty_int } },
    { "is_nan", "is_nan(x)", &ty_bool, 1, { &ty_any_float } },
    { "is_finite", "is_finite(x)", &ty_bool, 1, { &ty_any_float } },
    MATH("sqrt"), MATH("floor"), MATH("ceil"), MATH("round"), MATH("sin"), MATH("cos"), MATH("tan"), MATH("exp"), MATH("exp2"),
    MATH("expm1"), MATH("log"), MATH("log1p"), MATH("log2"), MATH("log10"), MATH("tanh"),
    { "pow", "pow(x, y)", &ty_any_float, 2, { &ty_any_float, &ty_any_float } },
    { "copysign", "copysign(x, y)", &ty_any_float, 2, { &ty_any_float, &ty_any_float } },
    { "bytes", "bytes(text)", &ty_octets, 1, { &ty_text } },
    { "text_len", "text_len(buffer)", &ty_int, 1, { &ty_octets } },
    { "text_is", "text_is(buffer, text)", &ty_bool, 2, { &ty_octets, &ty_text } },
    { "copy", "copy(to, from)", &ty_none, 2, { NULL } },
    { "fill", "fill(buffer, value)", &ty_none, 2, { NULL } },
    { "clear", "clear(state)", &ty_none, 1, { NULL } },
    { "is_null", "is_null(field)", &ty_bool, 1, { NULL } },
};

/* What a loop preflight knows about an Int; see "loop preflight". */
typedef struct {
    bool ok;             /* the range is known */
    bool fixed;          /* and is the constants min..max */
    int64_t min, max;
    const char *lo, *hi; /* C operands */
    bool outer;          /* they are computed before the loop around, or are names from there; see "tests in a loop" */
    const char *base;    /* if not NULL, the range is base + lo..base + hi, and these two are such operands */
} Range;

/* A name in a function. It is never moved and never used again for another name. */
typedef enum { K_PARAM, K_LET, K_VAR, K_INDEX, K_TABLE, K_REF } SymKind; /* K_VAR: also a declared array or state */

typedef struct Sym {
    Token name;
    const Type *type;
    SymKind kind;
    int64_t lo, hi;     /* Int: range of its values */
    int64_t low, high;  /* and the closer one of Expr */
    struct Stmt *let;   /* K_LET */
    struct Sym *outer;  /* the one before it that is still visible */
    int visible;        /* how many are visible, this one included */
    int loop;           /* the last preflight of a loop that contains the definition */
    Range range;        /* what that preflight knows about its value */
    bool small;         /* K_LET: it is an int32_t in the C that is being written; all other Ints with a name are int64_t */
    int narrow;         /* K_INDEX: the last preflight of a loop whose narrow copy computes with it in int32_t */
    const char *counter; /* and the int32_t with its value, while that copy is written; else NULL */
    const char *c;      /* K_TABLE: its name in C */
    bool used;          /* K_TABLE: whether the C mentions it */
    const struct Expr *place; /* K_REF: the state that it names */
} Sym;

/* E_CALL calls a built-in function, E_FN_CALL a function of the file. E_RECORD is a
 * record literal.
 *
 * A place is a name (E_VAR), PLACE[index] (E_INDEX) or PLACE.FIELD (E_FIELD). It can
 * be read; the target of an assignment is one too. A place in a state can have many steps; see
 * "paths". Without states, there is only a name before the '[' or the '.'.
 *
 * PLACE[from..to] (E_SLICE) is a view of a part of a buffer, and bytes(t) one of a Text. They
 * and the names of buffers can only be arguments; see "views". */
typedef enum {
    E_INT, E_TEXT, E_BOOL, E_VAR, E_NEG, E_FLIP, E_NOT, E_BIN, E_IF, E_INDEX, E_CALL, E_FN_CALL, E_FIELD, E_RECORD, E_FLOAT, E_SLICE
} EKind; /* E_FLIP is ~a */

typedef struct Expr {
    EKind kind;
    Tok op;             /* E_NEG, E_FLIP, E_NOT, E_BIN */
    bool parens;        /* it has parentheses around it */
    const Type *type;   /* set by the checker */
    int line, col;      /* where the expression starts */
    int oline, ocol;    /* where its operator is */
    int depth;          /* height of the tree below this node; the steps of a place do not count, but what is in them does */
    int64_t ival;       /* E_INT value, E_BOOL 0/1, E_FLOAT 1 after a '-' */
    const char *s;      /* E_TEXT bytes; E_FLOAT the literal in the source, and its C text once the type is known */
    size_t len;
    Token name;         /* E_VAR; E_FIELD: that of the field */
    Sym *sym;           /* E_VAR: what the name means, set by the checker */
    const Type *stored; /* E_INDEX and a field of a state: the type in memory; 'type' is what it is read as */
    const Member *member; /* a field of a state, and an element of an array in one: that field */
    struct Expr *a, *b, *c; /* E_IF: condition, then, else; E_INDEX: a[b]; E_FIELD: a.name; E_SLICE: a[b..c] */
    Builtin fn;         /* E_CALL */
    const struct Fn *callee; /* E_FN_CALL */
    const Record *record; /* E_RECORD */
    struct Expr **args; /* E_CALL, E_FN_CALL; E_RECORD: one per field */
    int nargs;
    int64_t lo, hi;     /* Int: every value this expression can give is in lo..hi */
    bool safe;          /* Int: the ranges of the operands prove that the operation itself cannot trap;
                         * E_INDEX: that the index of an array or a table is valid */
    int proven;         /* the last loop preflight whose success proves the same; E_INDEX: that the index is valid;
                         * f32 and f64 of an Int: that it fits in int32_t */
    int narrow;         /* + - *: the last loop preflight that says whether both operands and the result fit in int32_t */
    int64_t low, high;  /* Int: lo..hi, or less of it, and 'safe' by these ranges; only loops with a fast copy use */
    bool sure;          /* them: see "closer ranges" */
    bool masked;        /* >>: nobody looks at the bits that come from the sign */
    int grouped;        /* E_INDEX: the last loop preflight that has put it into this group; see "neighbours" */
    struct Group *group;
    struct Expr *rest;  /* and its index is rest + offset */
    int64_t offset;
} Expr;

/* The name that a place starts with. */
static const Expr *root(const Expr *place) {
    while (place->kind != E_VAR) place = place->a;
    return place;
}

/* Whether a place is a buffer field, or one of an array of them: a pointer in a state. */
static bool is_buffer_field(const Expr *place) { return place->member && is_pointer(place->type); }

/* A place as it is called in messages: its names, and [] for each index. */
static const char *place_name(const Expr *e) {
    static Buf b;
    if (e->kind == E_VAR) b.len = 0;
    else place_name(e->a);
    if (e->kind == E_INDEX || e->kind == E_SLICE) add(&b, "[]");
    else add(&b, "%s%.*s", e->kind == E_FIELD ? "." : "", (int)e->name.len, e->name.s);
    return b.s;
}

/* S_CALL calls a function without a result, S_DROP one with a result that nobody wants. */
typedef enum { S_LET, S_IF, S_RETURN, S_VAR, S_ASSIGN, S_FOR, S_WHILE, S_BREAK, S_CONTINUE, S_CALL, S_DROP, S_REF } SKind;

typedef struct Stmt {
    SKind kind;
    int line, col;
    Token name;         /* S_LET, S_VAR, S_FOR, S_REF: the defined name */
    Sym *sym;           /* and what the checker makes of it */
    const Type *type;   /* S_LET, S_VAR: the annotation, or NULL; without a value, the type of an array */
    Expr *target;       /* S_ASSIGN: a place */
    Expr *e;            /* value, condition, result or call; S_FOR start; S_REF: a place; NULL in 'return;', 'break;' and 'continue;' */
    Expr *e2;           /* S_FOR end */
    Expr *e3;           /* S_FOR step, or NULL */
    int64_t lo, hi;     /* S_FOR: range of the loop index */
    bool never;         /* S_FOR: the ranges prove that the body never runs */
    int counted;        /* S_FOR: the last loop preflight that says whether start and end fit in int32_t */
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
    const char *call;   /* the same with what a call writes; only for an 'extern fn' is it less */
    int nargs;          /* and how many that are */
    const Type *ret;    /* ty_none if it has no result; TK_STORED for an 'extern fn', as for its parameters */
    int64_t lo, hi;     /* Int: every result is in lo..hi; set by the checker */
    Stmt *body;
    bool reaches_end;   /* the end of the body returns, which only a function without a result can do */
    int end_line, end_col; /* the closing brace */
    int64_t arrays;     /* bytes of the arrays and states that it declares */
    size_t code, code_len; /* where the emitter has put the C of the body */
    bool host;          /* defined by the C program: there is no body */
    bool external;      /* 'extern fn': a function of C with a signature of its own. No body, too */
    Module *module;     /* where it is */
} Fn;

static Table fns = TABLE(Fn); /* the complete ones, in source order, modules first; only these can be called */
static Fn *fn_at(int i) { return entry(&fns, i); }
static Fn *fn;          /* the current one, NULL in a constant; after the checker, the last one of the given file */

static bool has_result(const Fn *f) { return f->ret != &ty_none; }

/* A constant of a file. It has no name in C, so another file can have one with the same name.
 * A table of constants has a name with a number in C, for the same reason. */
typedef struct {
    Token name;
    const Expr *value;    /* E_INT, E_TEXT, or E_FLOAT without a type: each use gets its own; NULL for a table */
    Sym *table;           /* what the name of a table means */
    const char **items;   /* the elements of a table, in C */
    const Module *module; /* where it is declared */
    bool external;        /* 'extern const': C has it too, with this name */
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

static const char *record_kind(const Record *r) { return r->state ? "state" : r->handle ? "handle" : "record"; }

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
        fail(t.line, t.col, "'%.*s' is a %s; parameters, variables and loop indexes need other names", (int)t.len, t.s, record_kind(find_record(&t)));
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

/* F32 or F64, or NULL. A visible record of that name comes first. */
static const Type *find_float(const Token *name) {
    if (v1 || find_record(name)) return NULL;
    return is_name(name, ty_f32.name) ? &ty_f32 : is_name(name, ty_f64.name) ? &ty_f64 : NULL;
}

/* The type of elements with that name, or NULL. Again, a visible record of that name comes first. */
static const Type *find_stored(const Token *name) {
    if (v1 || name->kind != T_NAME || find_record(name)) return NULL;
    if (is_name(name, ty_u8.name)) return &ty_u8;
    if (is_name(name, ty_i16.name)) return &ty_i16;
    for (size_t i = 0; i < sizeof stored_types / sizeof *stored_types; i++)
        if (is_name(name, stored_types[i].name)) return &stored_types[i];
    if (!c_types) return NULL;
    return is_name(name, ty_size.name) ? &ty_size : is_name(name, ty_char.name) ? &ty_char : is_name(name, ty_void.name) ? &ty_void : NULL;
}

/* Memory of the program itself, an array or a table, does not have the types that are only there for C. */
static void refuse_c_type(const Type *elem) {
    if (elem == &ty_size || is_byte(elem))
        fail(tok.line, tok.col, "%s is only for parameters and for fields of states, which C declares too; use %s here", elem->name, elem == &ty_size ? "I64" : "U8");
}

/* A visible state, or a type of numbers in memory: what buffers and arrays can have as elements everywhere. */
static const Type *find_element(const Token *name) {
    const Record *r = v1 || name->kind != T_NAME ? NULL : find_record(name);
    return r && r->state ? r->type : find_stored(name);
}

static Expr *parse_expr(void);
static bool is_next(char c);
static int64_t check_size(Expr *e);

/* One size of an array, and the "]". The current token is the one after the "[". */
static int64_t parse_dimension(int64_t most, const char *too_large) {
    const Token start = tok;
    if (tok.kind == T_RBRACKET) fail(tok.line, tok.col, "expected the size, which is an Int constant");
    const int64_t size = check_size(parse_expr());
    if (size < 1) fail(start.line, start.col, "a size must be 1 or more, but this one is %" PRId64, size);
    if (size > most) fail(start.line, start.col, "%s", too_large);
    expect(T_RBRACKET, "']'");
    return size;
}

/* The size of an array that is not in a state, or of a table. */
static int64_t parse_size(int64_t most, const char *too_large) {
    const int64_t size = parse_dimension(most, too_large);
    if (tok.kind == T_LBRACKET) fail(tok.line, tok.col, "an array has only one dimension");
    return size;
}

/* Whether the current token is this word and belongs to the type after it, and is not a record of that name. */
static bool at_modifier(const char *word) {
    if (v1 || !is_name(&tok, word)) return false;
    const Token t = tok;
    const size_t p = pos;
    const int l = line, c = col;
    next();
    const bool found = tok.kind == T_NAME || (tok.kind >= T_KINT && tok.kind <= T_KBOOL);
    tok = t;
    pos = p;
    line = l;
    col = c;
    return found;
}

static bool at_mut(void) { return at_modifier("mut"); }

/* [ "mut" ] T "[" "]", or "mut" and a state */
static const Type *parse_buffer_type(void) {
    const Token start = tok;
    const bool writable = is_name(&tok, "mut");
    if (writable) next();
    const Type *elem = find_element(&tok);
    const Record *r = tok.kind == T_NAME ? find_any_record(&tok) : NULL;
    if (r && r->state) fail_if_hidden("state", &tok, r->module);
    if (elem && is_state(elem) && !is_next('[')) return elem->record->changing;
    if (!elem || !is_next('['))
        fail(start.line, start.col, "'mut' belongs to a buffer type, such as mut F32[]%s", is_name(&tok, "Bytes") || is_name(&tok, "Samples")
             ? "; Bytes and Samples can be changed without it" : nstates ? ", or to a state" : "; nothing else that is passed can be changed");
    next();
    next();
    if (tok.kind != T_RBRACKET) fail(tok.line, tok.col, "a parameter is a buffer of any length; write %s%s[]", writable ? "mut " : "", elem->name);
    return buffer_type(elem, writable, 0); /* the "]" is the current token */
}

/* [ "nullable" ] and the name of a handle, which is the current token then. NULL if there is no such type here. */
static const Type *parse_handle_type(void) {
    const Token start = tok;
    const bool nullable = c_types && at_modifier("nullable");
    if (nullable) next();
    const Record *r = nhandles > 0 && tok.kind == T_NAME ? find_any_record(&tok) : NULL;
    if (r && r->handle) {
        fail_if_hidden("handle", &tok, r->module);
        if (is_next('[')) fail(start.line, start.col, "there are no buffers and no arrays of handles");
        return nullable ? r->nullable : r->type;
    }
    if (nullable) fail(start.line, start.col, "'nullable' belongs to a handle, which 'extern handle' declares; nothing else has it");
    return NULL;
}

static const Type *parse_type(bool param) {
    const Type *const handle = parse_handle_type();
    if (handle) {
        next();
        return handle;
    }
    const Type *t = &ty_int, *elem = find_element(&tok);
    const bool buffer = elem && is_next('[');
    if (tok.kind == T_KTEXT) t = &ty_text;
    else if (tok.kind == T_KBOOL) t = &ty_bool;
    else if (param && (buffer || at_mut())) t = parse_buffer_type();
    else if (buffer)
        fail(tok.line, tok.col, "only a parameter can have type %s[], and only 'var NAME: %s[8];' declares an array", elem->name, elem->name);
    else if (find_float(&tok)) t = find_float(&tok);
    else if (elem && !is_state(elem) && !find_any_record(&tok))
        fail(tok.line, tok.col, elem == &ty_void ? "%s is only the type of what is behind a pointer, as in %s[]" : "%s is only the type of an element, as in %s[]; a value of it is an Int", elem->name, elem->name);
    else if (tok.kind != T_KINT) {
        const Record *r = tok.kind == T_NAME ? find_any_record(&tok) : NULL; /* also one named Host, as in v0.6 */
        t = find_borrowed(&tok);
        if (r) fail_if_hidden(record_kind(r), &tok, r->module);
        if (r && r->state && !param)
            fail(tok.line, tok.col, "%s is a state, and a state is no value: it can be a parameter, a field of a state, or 'var NAME: %s;'",
                 r->type->name, r->type->name);
        if (r) t = r->type;
        else if (v1 || !t)
            fail(tok.line, tok.col, "expected a type (%s) but found %s%s%s",
                 v1 ? "Int, Text or Bool" : param ? "Int, Text, Bool, Bytes, Samples, File or a record declared above"
                                                  : "Int, Text, Bool or a record declared above", describe(),
                 !v1 && param ? "; a context of the C program is a Host" : "",
                 v1 ? "" : param ? "; F32 and F64 are types too, and F32[] or mut U8[] are buffers" : "; F32 and F64 are types too");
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
    bit_operators |= is_bits(op->kind);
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

/* 'clear' is there in a program with a state, and is_null in one with something that can be NULL. */
static int known_builtins(void) { return npointers > 0 || nhandles > 0 ? NBUILTINS : nstates > 0 ? B_IS_NULL : B_CLEAR; }

static int find_builtin(const Token *name) {
    int f = 0;
    const int n = known_builtins();
    while (f < n && !is_name(name, builtins[f].name)) f++;
    return f < n ? f : NBUILTINS;
}

/* A function of any module: their names are unique in a program. */
static const Fn *find_fn(const Token *name) {
    for (int i = 0; i < fns.count; i++)
        if (same_name(&fn_at(i)->name, name)) return fn_at(i);
    return NULL;
}

/* The names of the built-in functions that came with v0.8. */
static const char *new_builtins(void) {
    Buf b = { 0 };
    for (int f = B_NEW; f < known_builtins(); f++) add(&b, "%s%s", f > B_NEW ? ", " : "", builtins[f].name);
    return b.s;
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
                                "and functions defined earlier in this file can be called%s (and %s)", len, name.s,
             module->uses.count ? ", or in a module that it uses" : "", new_builtins());
    if (callee) fail_if_hidden("function", &name, callee->module);
    const int nargs = callee ? callee->nargs : builtins[f].nargs;
    const char *usage = callee ? callee->call : builtins[f].usage;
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

/* place "[" expr "]" or place "[" expr ".." expr "]"; the current token is the "[" */
static Expr *parse_element(Expr *place) {
    Expr *e = new_expr(E_INDEX, place->line, place->col);
    e->a = place;
    enter();
    next();
    e->b = parse_expr();
    e->depth = e->b->depth >= place->depth ? e->b->depth + 1 : place->depth;
    if (tok.kind == T_DOTDOT) {
        next();
        e->kind = E_SLICE;
        e->c = parse_expr();
        if (e->c->depth >= e->depth) e->depth = e->c->depth + 1;
    }
    expect(T_RBRACKET, "']'");
    depth--;
    return e;
}

/* A use of a constant is a literal with its value. That of a table is a place, whose name is known already. */
static Expr *new_constant(const Const *k, const Token *name) {
    if (tok.kind == T_DOT || (tok.kind == T_LBRACKET && !k->table))
        fail(name->line, name->col, "'%.*s' is %s; it has no %s", (int)name->len, name->s, k->table ? "a table of constants" : "a constant with one value",
             tok.kind == T_DOT ? "fields" : "elements");
    if (k->table) {
        Expr *table = new_name(*name);
        table->sym = k->table;
        return tok.kind == T_LBRACKET ? parse_element(table) : table;
    }
    Expr *e = new_expr(k->value->kind, name->line, name->col);
    e->ival = k->value->ival;
    e->s = k->value->s;
    e->len = k->value->len;
    return e;
}

/* place "." NAME; the current token is the "." */
static Expr *parse_field(Expr *place) {
    Expr *e = new_expr(E_FIELD, place->line, place->col);
    next();
    e->a = place;
    e->depth = place->depth;
    e->name = expect_name("a field name after '.'");
    return e;
}

/* NAME { "[" expr "]" | "." NAME }; the name is parsed already. A slice is always the last step. Without a state in the
 * program there is one step at most, and what comes after it has the errors that it always had. */
static Expr *parse_path(Expr *e) {
    for (int steps = 0; (tok.kind == T_LBRACKET || tok.kind == T_DOT) && e->kind != E_SLICE && (steps == 0 || nstates > 0); steps++) {
        if (steps == MAX_STEPS) fail(tok.line, tok.col, "a path has at most %d steps", MAX_STEPS);
        e = tok.kind == T_LBRACKET ? parse_element(e) : parse_field(e);
    }
    return e;
}

/* The current token is a float literal; start is that token or the '-' before it. */
static Expr *new_float(const Token *start) {
    Expr *e = new_expr(E_FLOAT, start->line, start->col);
    e->ival = start->kind == T_MINUS;
    e->s = tok.s;
    e->len = tok.len;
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
    case T_FLOAT:
        e = new_float(&tok);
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
            if (r && r->state) fail(l, c, "'%.*s' is a state, and there are no literals of states; declare one with 'var' and assign its fields", (int)name.len, name.s);
            if (r && r->handle) fail(l, c, "'%.*s' is a handle, and only C makes one", (int)name.len, name.s);
            if (r) return parse_literal(name, r);
            const bool literal = at_literal();
            r = find_any_record(&name);
            if (literal && r) fail_if_hidden(record_kind(r), &name, r->module);
            if (literal) fail(l, c, "unknown record '%.*s'; it must be declared above", (int)name.len, name.s);
        }
        if (find_const(&name)) return new_constant(find_const(&name), &name);
        return parse_path(new_name(name));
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
        fail(tok.line, tok.col, e->kind == E_FIELD ? "a field is a number or a Bool; it has no fields of its own"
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
    if (op.kind == T_MINUS && tok.kind == T_FLOAT) { /* so that it is one literal, for a constant */
        Expr *e = new_float(&op);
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

/* A state can only be a 'var', be copied or be cleared if C would have nothing to say about it. */
static void need_plain(const Type *t, int l, int c, const char *what) {
    if (t->record->view) fail(l, c, "a state %s cannot be %s: it is a view, and its struct in C can have more in it", t->record->type->name, what);
    if (!t->record->plain)
        fail(l, c, "a state %s cannot be %s: only one of numbers, Bools, and arrays and states of these can", t->record->type->name, what);
}

/* The rest of "var" NAME ":" STATE ";". The current token is the name of the state. */
static Stmt *parse_state_var(Stmt *s, const Type *state) {
    need_plain(state, tok.line, tok.col, "a 'var'");
    if (state->bytes > MAX_ARRAYS - fn->arrays)
        fail(tok.line, tok.col, "the arrays and states of a function can have %d bytes, and with this one it would be more", MAX_ARRAYS);
    next();
    if (tok.kind == T_ASSIGN) fail(tok.line, tok.col, "a state has no value here: all its fields start as 0 or false; an assignment copies another one");
    expect(T_SEMI, "';'");
    fn->arrays += state->bytes;
    s->type = state->record->changing;
    return s;
}

/* The rest of "var" NAME ":" T "[" size "]" ";". The current token is the name of T. */
static Stmt *parse_array(Stmt *s, const Type *elem) {
    Buf limit = { 0 };
    add(&limit, "the arrays of a function can have %d bytes, and with this one it would be more", MAX_ARRAYS);
    if (is_state(elem)) need_plain(elem, tok.line, tok.col, "a 'var'");
    refuse_c_type(elem);
    next();
    next();
    const int64_t size = parse_size((MAX_ARRAYS - fn->arrays) / elem->bytes, limit.s);
    if (tok.kind == T_ASSIGN) fail(tok.line, tok.col, "an array has no value here: its elements start as 0; copy(...) and fill(...) change them");
    expect(T_SEMI, "';'");
    fn->arrays += size * elem->bytes;
    s->type = buffer_type(elem, true, size);
    return s;
}

/* The rest of a let or var statement, from the name on. */
static Stmt *parse_binding(Stmt *s, const char *what) {
    s->name = expect_new_name(what);
    if (tok.kind == T_COLON) {
        next();
        const Type *elem = find_element(&tok);
        if (s->kind == S_VAR && elem && is_next('[')) return parse_array(s, elem);
        if (s->kind == S_VAR && elem && is_state(elem)) return parse_state_var(s, elem);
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

/* Statements that start with a name: var, for, while, break, continue, drop, ref, calls and both kinds of assignment. */
static Stmt *parse_name_stmt(void) {
    Token name = tok;
    Stmt *s;
    next();
    if (tok.kind == T_ASSIGN || tok.kind == T_LBRACKET || (tok.kind == T_DOT && nstates > 0)) {
        if (find_const(&name)) fail(name.line, name.col, "'%.*s' is a constant and cannot be assigned", (int)name.len, name.s);
        s = stmt_at(S_ASSIGN, name);
        s->target = parse_path(new_name(name));
        if (s->target->kind == E_SLICE) fail(name.line, name.col, "a slice cannot be assigned; copy(...) and fill(...) change several elements");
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
    if (is_name(&name, "ref") && tok.kind == T_NAME && nstates > 0 && is_next('=') && src[skip_space(pos) + 1] != '=') { /* not == */
        s = stmt_at(S_REF, name);
        s->name = expect_new_name("a name after 'ref'");
        next();
        s->e = parse_expr();
        expect(T_SEMI, "';'");
        return s;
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

/* what is "function", "record" or "state"; how is what the old one is. */
static _Noreturn void fail_duplicate(const char *what, const char *how, const Token *name, const Token *old, const Module *m) {
    if (m == module)
        fail(name->line, name->col, "%s '%.*s' is already %s at line %d, column %d", what, (int)name->len, name->s, how,
             old->line, old->col);
    fail(name->line, name->col, "%s '%.*s' is already %s in module '%s' (%s:%d:%d); the names of %ss are unique in a program",
         what, (int)name->len, name->s, how, m->name, m->path, old->line, old->col, what);
}

/* start, then "NAME: TYPE" for each member, then end. With 'call', only what a call of the function writes. */
static const char *make_usage(const char *start, const Table *members, const char *end, bool call) {
    Buf b = { 0 };
    const char *comma = "";
    add(&b, "%s", start);
    for (int i = 0; i < members->count; i++) {
        const Member *m = member(members, i);
        if (call && m->counted) continue;
        add(&b, "%s%.*s: %s%.*s", comma, (int)m->name.len, m->name.s, m->constant ? "const " : "", (int)strlen(m->type->name) - (m->least > 0), m->type->name);
        if (m->least > 0) add(&b, "%" PRId64 "]", m->least);
        if (m->length && !call) add(&b, " len %s", m->length);
        comma = ", ";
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

/* A type of the program. */
static const Type *new_type(Type type) {
    Type *t = new_entry(&types);
    *t = type;
    types.count++;
    return t;
}

/* Names the record or the state and its type t, once the fields are known. For a state, t has its size already. */
static void name_record(Record *r, Type t) {
    Buf name = { 0 }, c = { 0 }, start = { 0 }, changing = { 0 };
    add(&name, "%.*s", (int)r->name.len, r->name.s);
    add(&c, r->tag ? "struct %s " : r->state ? "ok_st_%s " : "ok_rec_%s ", r->tag ? r->tag : name.s);
    add(&start, "%s%s%s { ", name.s, r->tag && !r->view ? " as " : "", r->tag && !r->view ? r->tag : "");
    add(&changing, "mut %s", name.s);
    t.kind = r->state ? TK_STATE : TK_RECORD;
    t.name = name.s;
    t.c = c.s;
    t.record = r;
    r->type = new_type(t);
    t.name = changing.s;
    t.writable = true;
    if (r->state) r->changing = new_type(t);
    r->usage = make_usage(start.s, &r->fields, " }", false);
    r->shape = hash(HASH_START, r->usage);
}

static bool at_record(void) { return !v1 && is_name(&tok, "record"); }
static bool at_state(void) { return !v1 && is_name(&tok, "state"); }
static bool at_host(void) { return !v1 && is_name(&tok, "host"); }
static bool at_use(void) { return !v1 && is_name(&tok, "use"); }
static bool at_const(void) { return !v1 && is_name(&tok, "const"); }
static bool at_extern(void) { return !v1 && is_name(&tok, "extern"); }
static bool at_include(void) { return !v1 && is_name(&tok, "include"); }

/* A constant and a record of one name cannot both be visible: NAME { would be unclear. */
static _Noreturn void fail_const_record(const Token *name, const Record *r) {
    fail(name->line, name->col, "'%.*s' cannot be the name of a constant and of a %s", (int)name->len, name->s, record_kind(r));
}

/* ---- what C declares
 *
 * A program can use constants and structs of C headers, whose paths it names with 'include'. It says again what they are, with
 * 'extern', because ok does not read C; and the emitted C, like the header, has a _Static_assert for all of that. So a wrong view stops the C compiler:
 * print_view says what is compared. 'state NAME as TAG' is the other way round: the program defines 'struct TAG', which C only declares.
 * Only here names of the program are names in C as they are. */

static Table includes = TABLE(Token); /* the paths, in the order of the program */

static void refuse_c_word(const Token *name) {
    static const char *const words[] = { "auto", "bool", "break", "case", "char", "const", "continue", "default", "do", "double", "enum", "extern", "float", "for", "goto",
                                         "inline", "int", "long", "register", "restrict", "short", "signed", "sizeof", "static", "struct", "switch", "typedef", "union",
                                         "unsigned", "void", "volatile", "while" }; /* and those that no name here can be; if a program has one with _ and a capital letter, C says so */
    for (size_t i = 0; i < sizeof words / sizeof *words; i++)
        if (is_name(name, words[i])) fail(name->line, name->col, "'%s' is a word of C, so nothing has this name there", words[i]);
}

/* A name that C gives to a constant or to a struct. What starts with ok_ is the C of a program: a view of that would get around the rules for it. */
static void check_c_name(const Token *name) {
    refuse_c_word(name);
    if (name->len > 2 && (memcmp(name->s, "ok_", 3) == 0 || memcmp(name->s, "OK_", 3) == 0))
        fail(name->line, name->col, "names that start with ok_ or OK_ belong to the C that ok writes");
}

static const Expr *check_const(Expr *e, bool literal);
static const char *check_item(Expr *e, const Type *elem, bool literal);

/* Whether the next expression starts as a number does, and not with a name, a call or a parenthesis. */
static bool at_number(void) { return tok.kind == T_FLOAT || tok.kind == T_MINUS; }

/* The rest of a table: ":" T "[" size "]" "=" "[" expr { "," expr } "]". The current token is the ":". */
static void parse_table(Const *k) {
    const Token colon = tok;
    next();
    const Type *elem = find_stored(&tok);
    if (!elem || !is_next('['))
        fail(colon.line, colon.col, "expected '=' but found ':' (only a table has a type: const NAME: F32[2] = [0.5, 1.0];)");
    refuse_c_type(elem);
    next();
    next();
    Buf limit = { 0 }, c = { 0 };
    add(&limit, "a table has at most %d elements", MAX_TABLE);
    const int64_t size = parse_size(MAX_TABLE, limit.s);
    k->items = alloc((size_t)size * sizeof *k->items);
    expect(T_ASSIGN, "'='");
    expect(T_LBRACKET, "'[' and the elements of the table");
    int64_t n = 0;
    while (tok.kind != T_RBRACKET || n == 0) {
        if (n > 0) expect(T_COMMA, "',' or ']'");
        if (n == size) fail(tok.line, tok.col, "there are more elements than the %" PRId64 " of the type", size);
        const bool literal = at_number();
        k->items[n++] = check_item(parse_expr(), elem, literal);
    }
    if (n < size) fail(tok.line, tok.col, "there are %" PRId64 " elements, but the type says %" PRId64, n, size);
    next();
    add(&c, "ok_c%d_%.*s", consts.count + 1, (int)k->name.len, k->name.s);
    k->table = alloc(sizeof *k->table);
    *k->table = (Sym){ .name = k->name, .type = buffer_type(elem, false, size), .kind = K_TABLE, .lo = INT64_MIN, .hi = INT64_MAX, .c = c.s };
}

/* "const" NAME "=" expr ";", or a table. After "extern": an Int constant that C has too. */
static void parse_const(bool external) {
    if (module->nconsts++ == MAX_CONSTS) fail(tok.line, tok.col, "more than %d constants", MAX_CONSTS);
    if (consts.count == MAX_ALL_CONSTS) fail(tok.line, tok.col, "more than %d constants in the program", MAX_ALL_CONSTS);
    Const *k = new_entry(&consts);
    next();
    k->module = module;
    k->external = external;
    k->name = expect_name("a constant name");
    if (external) check_c_name(&k->name);
    const Const *old = find_const(&k->name);
    if (old && old->module == module) fail_duplicate("constant", "declared", &k->name, &old->name, module);
    if (old)
        fail(k->name.line, k->name.col, "constant '%.*s' is already declared in module '%s' (%s:%d:%d), which this file uses",
             (int)k->name.len, k->name.s, old->module->name, old->module->path, old->name.line, old->name.col);
    if (find_record(&k->name)) fail_const_record(&k->name, find_record(&k->name));
    fn = NULL; /* a call is not in a function */
    if (tok.kind == T_COLON && !external) {
        parse_table(k);
    } else {
        expect(T_ASSIGN, "'='");
        const bool literal = at_number();
        k->value = tok.kind == T_TEXT ? parse_operand() : check_const(parse_expr(), literal);
        if (external && k->value->kind != E_INT) fail(k->value->line, k->value->col, "an 'extern const' is an Int; the C compiler compares it with the constant in C");
    }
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
    if (find_const(&r->name)) fail_const_record(&r->name, r);
    expect(T_LBRACE, "'{'");
    while (tok.kind != T_RBRACE || r->fields.count == 0) {
        if (r->fields.count > 0) expect(T_COMMA, "',' or '}'");
        if (r->fields.count == MAX_FIELDS) fail(tok.line, tok.col, "more than %d fields", MAX_FIELDS);
        const Token name = expect_name("a field name");
        if (find_field(r, &name) < r->fields.count)
            fail(name.line, name.col, "field '%.*s' is already declared", (int)name.len, name.s);
        expect(T_COLON, "':' and a type after the field name");
        const Type *type = tok.kind == T_KINT ? &ty_int : tok.kind == T_KBOOL ? &ty_bool : find_float(&tok);
        if (!type) fail(tok.line, tok.col, "a field must be Int, Bool, F32 or F64, but found %s", describe());
        add_member(&r->fields, name, type);
        next();
    }
    next();
    name_record(r, (Type){ .kind = TK_RECORD });
    records.count++; /* from here on it can be used */
}

/* The length of a buffer field with these elements, after "len": an Int constant, or a field of the state, which can be in a state
 * in it. That field may be declared further down, so find_length looks for it later. */
static void parse_length(Member *m, const Type *elem) {
    Buf source = { 0 }, c = { 0 };
    const Token first = tok;
    const bool constant = tok.kind != T_NAME || (find_const(&tok) && !is_next('.')) || is_next('('), alone = is_next(',') || is_next('}');
    m->path = (Table)TABLE(Token);
    if (tok.kind == T_COMMA || tok.kind == T_RBRACE)
        fail(tok.line, tok.col, "expected the length of the buffer field, which is an Int constant or a field of this state, but found %s", describe());
    if (constant) {
        m->longest = check_size(parse_expr());
        if (m->longest < 1) fail(first.line, first.col, "the length of a buffer field must be 1 or more, but this one is %" PRId64, m->longest);
        if (m->longest > INT64_MAX / elem->bytes) fail(first.line, first.col, "a buffer cannot have %" PRId64 " elements of type %s", m->longest, elem->name);
        add(&source, "%" PRId64, m->longest);
        add(&c, "INT64_C(%" PRId64 ")", m->longest);
        m->length = source.s;
        m->c_length = c.s;
        if (first.kind != T_NAME || !alone) return;
        *(Token *)new_entry(&m->path) = first; /* for find_length */
        m->path.count++;
        return;
    }
    for (bool more = true; more; ) {
        if (m->path.count == MAX_STEPS) fail(tok.line, tok.col, "a path has at most %d steps", MAX_STEPS);
        *(Token *)new_entry(&m->path) = expect_name("a field name");
        m->path.count++;
        more = tok.kind == T_DOT;
        if (more) next();
    }
}

/* Finds the field that is the length of the buffer field m, once r has all its fields, and protects it. The one in r is enough:
 * what is in a field that only the C program can change cannot be changed either. */
static void find_length(const Record *r, Member *m) {
    Buf source = { 0 }, c = { 0 };
    const Record *in = r;
    const Token *name = NULL;
    const Type *t = NULL;
    if (m->length) { /* a constant */
        name = m->path.count ? entry(&m->path, 0) : NULL;
        if (name && find_field(r, name) < r->fields.count)
            fail(name->line, name->col, "'%.*s' is a constant and a field of this state; the length of a buffer field cannot be both", (int)name->len, name->s);
        return;
    }
    for (int i = 0; i < m->path.count; i++) {
        if (i > 0 && !is_state(t)) fail(name->line, name->col, "'%s' is %s; the length of a buffer field is a field of this state, or of a state in it", source.s, t->name);
        if (i > 0) in = t->record;
        name = entry(&m->path, i);
        const int k = find_field(in, name);
        if (k == in->fields.count)
            fail(name->line, name->col, "there is no field '%.*s' in state %.*s, and no such constant above; the length of a buffer field is one of these", (int)name->len, name->s,
                 (int)in->name.len, in->name.s);
        Member *const field = member(&in->fields, k);
        if (i == 0) field->fixed = true;
        t = field->type;
        add(&source, "%s%.*s", i ? "." : "", (int)name->len, name->s);
        add(&c, "%s%s%.*s", i ? "." : "", in->tag ? "" : "f_", (int)name->len, name->s);
    }
    if (t->kind != TK_STORED || t->value != &ty_int || is_u64(t) || t == &ty_char)
        fail(name->line, name->col, "'%s' is %s; the length of a buffer field is a number of type U8, I8, U16, I16, U32, I32%s", source.s, t->name, c_types ? ", I64 or Size" : " or I64");
    m->length = source.s;
    m->c_length = c.s;
    m->length_type = t;
    m->longest = t->hi;
}

/* The type of a field m of a state r: a type of numbers in memory, Bool, a state declared above, or an array of one of these; a handle; or a
 * buffer field, [ "mut" ] T { "[" size "]" } "[" "]" "len" LENGTH. In a view, "const" can come before it: the member is const in C. */
static const Type *parse_field_type(const Record *r, Member *m) {
    static const char too_large[] = "a state can have at most 2147483647 bytes, and with this field it would be more";
    if (c_types && at_modifier("const")) {
        if (!r->view) fail(tok.line, tok.col, "'const' is for a field of an 'extern state', where the member of the struct in C is const");
        m->constant = m->fixed = true;
        next();
    }
    const Token start = tok;
    const bool writable = at_mut();
    if (writable) next();
    const Type *t = tok.kind == T_KBOOL ? &ty_bool : find_element(&tok), *const handle = parse_handle_type();
    if (handle && writable) fail(start.line, start.col, "'mut' belongs to a buffer field; a handle in a state is set by the C program only");
    if (handle) {
        next();
        return handle;
    }
    int64_t size[MAX_DIMENSIONS];
    int n = 0;
    bool pointer = false;
    if (tok.kind == T_KINT) fail(tok.line, tok.col, "a field of a state has the type of a number in memory: I64 for every Int, or a smaller one such as U8 or I32");
    if (!t && same_name(&tok, &r->name) && tok.kind == T_NAME) fail(tok.line, tok.col, "a state cannot contain itself");
    const Record *other = tok.kind == T_NAME && !t ? find_any_record(&tok) : NULL;
    if (other && other->state) fail_if_hidden("state", &tok, other->module);
    if (!t)
        fail(tok.line, tok.col, "a field of a state must be Bool, F32, F64, U8, I8, U16, I16, U32, I32, U64, I64, %sa state declared above, or an array of one of these, "
             "%sbut found %s", c_types ? "Size, Char, " : "", nhandles > 0 ? "or a handle, " : "", describe());
    for (next(); tok.kind == T_LBRACKET; ) {
        pointer = is_next(']');
        if (n == MAX_DIMENSIONS && !pointer) fail(tok.line, tok.col, "an array has at most %d dimensions", MAX_DIMENSIONS);
        next();
        if (!pointer) size[n++] = parse_dimension(MAX_STATE, too_large); /* else the "]" ends the loop */
    }
    if (pointer) {
        const Token end = tok; /* the "]" */
        next();
        if (!is_name(&tok, "len"))
            fail(end.line, end.col, "an array in a state has a size, as in %s[8]; and a buffer field, which comes from the C program, has [] at the end and then says its length: "
                 "%s[] len 64, or len and the name of a field", t->name, t->name);
        if (t == &ty_bool) fail(start.line, start.col, "a buffer has numbers or states as elements, and no Bool");
        next();
        parse_length(m, t);
        t = buffer_type(t, writable, 0);
        npointers++;
    } else if (t == &ty_void) {
        fail(start.line, start.col, "Void is only the type of what is behind a pointer: Void[] len 64, or len and the name of a field");
    } else if (writable) {
        fail(start.line, start.col, "'mut' belongs to a buffer field, such as mut F32[] len 64; everything else in a state can be changed where the state can");
    }
    while (n-- > 0) { /* the last one is the innermost */
        if (size[n] > MAX_STATE / t->bytes) fail(start.line, start.col, "%s", too_large);
        t = buffer_type(t, false, size[n]);
    }
    return t;
}

/* n, or the next number after it that is a multiple of align. */
static int64_t aligned(int64_t n, int align) { return (n + align - 1) / align * align; }

/* A type of C is either something that the program looks into, or a handle, which it does not. */
static _Noreturn void fail_two_kinds(const Token *name, const char *kind, const Record *old) {
    fail(name->line, name->col, "'%.*s' of C is the %s '%s' already; a program has one declaration of a type of C", (int)name->len, name->s, kind, old->type->name);
}

/* The struct that a state is in C. Nothing else in the program can be the same one. */
static void parse_tag(Record *r, const Token *name) {
    Buf tag = { 0 };
    check_c_name(name);
    add(&tag, "%.*s", (int)name->len, name->s);
    for (int i = 0; i < records.count; i++) {
        const Record *old = record_at(i);
        if (old->tag && strcmp(old->tag, tag.s) == 0)
            fail(name->line, name->col, "'struct %s' of C belongs to state '%s' already; there is one state for it in a program", tag.s, old->type->name);
        if (old->handle && same_name(&old->name, name)) fail_two_kinds(name, "handle", old);
    }
    r->tag = tag.s;
}

/* "state" NAME [ "as" NAME ] "{" NAME ":" TYPE { "," NAME ":" TYPE } "}". After "extern", it is a view of 'struct NAME' of C. */
static void parse_state(bool view) {
    if (module->nrecords++ == MAX_RECORDS) fail(tok.line, tok.col, "more than %d records and states", MAX_RECORDS);
    if (records.count == MAX_ALL_RECORDS) fail(tok.line, tok.col, "more than %d records and states in the program", MAX_ALL_RECORDS);
    Record *r = new_entry(&records);
    int64_t bytes = 0, bytes32 = 0;
    int align = 1, align32 = 1;
    next();
    typed_buffers = true;
    fn = NULL; /* a size is not in a function */
    r->module = module;
    r->number = records.count;
    r->state = true;
    r->fields = (Table)TABLE(Member);
    r->view = r->open = view;
    r->name = expect_name("a state name");
    r->plain = strlen(OKLANG_NOT_PLAIN) == 0 || strncmp(r->name.s, OKLANG_NOT_PLAIN, strlen(OKLANG_NOT_PLAIN)) != 0;
    const Record *old = find_any_record(&r->name);
    if (old) fail_duplicate("state", "declared", &r->name, &old->name, old->module);
    if (find_borrowed(&r->name)) fail(r->name.line, r->name.col, "'%s' is a built-in type", find_borrowed(&r->name)->name);
    if (find_const(&r->name)) fail_const_record(&r->name, r);
    r->plain &= !view;
    if (view) {
        parse_tag(r, &r->name);
    } else if (is_name(&tok, "as")) {
        next();
        const Token tag = expect_name("the name of a struct in C");
        parse_tag(r, &tag);
        c_types = true;
    }
    expect(T_LBRACE, "'{'");
    while (tok.kind != T_RBRACE || r->fields.count == 0) {
        if (r->fields.count > 0) expect(T_COMMA, "',' or '}'");
        if (r->fields.count == MAX_STATE_FIELDS) fail(tok.line, tok.col, "more than %d fields", MAX_STATE_FIELDS);
        const Token name = expect_name("a field name");
        if (find_field(r, &name) < r->fields.count)
            fail(name.line, name.col, "field '%.*s' is already declared", (int)name.len, name.s);
        if (r->tag) refuse_c_word(&name);
        expect(T_COLON, "':' and a type after the field name");
        const Token start = tok;
        Member m = { .name = name };
        const Type *t = m.type = parse_field_type(r, &m), *const base = innermost(t);
        r->plain &= !is_pointer(base) && !is_handle(base) && !(is_state(base) && !base->record->plain);
        r->open |= is_state(base) && base->record->open;
        *(Member *)new_entry(&r->fields) = m;
        r->fields.count++;
        bytes = aligned(bytes, t->align) + t->bytes;
        bytes32 = aligned(bytes32, t->align32) + t->bytes32;
        if (t->align > align) align = t->align;
        if (t->align32 > align32) align32 = t->align32;
        if (aligned(bytes, align) > MAX_STATE) fail(start.line, start.col, "a state can have at most %d bytes, and with this field it would be more", MAX_STATE);
    }
    next();
    for (int i = 0; i < r->fields.count; i++)
        if (is_pointer(innermost(member(&r->fields, i)->type))) find_length(r, member(&r->fields, i));
    if (view) bytes = align = bytes32 = align32 = 1;
    name_record(r, (Type){ .bytes = (int)aligned(bytes, align), .align = align, .bytes32 = (int)aligned(bytes32, align32), .align32 = align32 });
    records.count++; /* from here on it can be used */
    nstates++;
}

/* "include" TEXT ";". The path stands in an #include of the C, so it is only what the path of a header needs to be: names with letters,
 * digits, '_', '-' and '.', with a '/' between them, and none that starts with a '.'. */
static void parse_include(void) {
    next();
    const Token path = tok;
    if (tok.kind != T_TEXT) fail(tok.line, tok.col, "expected the path of a C header, such as \"lib/mixer.h\", but found %s", describe());
    bool good = path.len > 0 && path.s[path.len - 1] != '/';
    for (size_t i = 0; i < path.len && good; i++) {
        const unsigned char c = (unsigned char)path.s[i];
        const bool first = i == 0 || path.s[i - 1] == '/';
        good = is_word(c) || (!first && (c == '.' || c == '/')) || c == '-';
    }
    if (!good) fail(path.line, path.col, "the path of a C header is relative, with letters, digits, '_', '-', '.' and '/', and no part of it is empty or starts with '.'");
    next();
    expect(T_SEMI, "';'");
    c_types = true;
    for (int i = 0; i < includes.count; i++)
        if (same_name(entry(&includes, i), &path)) return; /* once is enough */
    if (includes.count == MAX_INCLUDES) fail(path.line, path.col, "more than %d C headers in the program", MAX_INCLUDES);
    *(Token *)new_entry(&includes) = path;
    includes.count++;
}

/* "handle" [ "const" ] NAME ";", after "extern". In C it is a NAME *, or a const NAME *, wherever it stands. */
static void parse_handle(void) {
    if (module->nrecords++ == MAX_RECORDS) fail(tok.line, tok.col, "more than %d records, states and handles", MAX_RECORDS);
    if (records.count == MAX_ALL_RECORDS) fail(tok.line, tok.col, "more than %d records, states and handles in the program", MAX_ALL_RECORDS);
    Record *r = new_entry(&records);
    next();
    r->constant = is_name(&tok, "const");
    if (r->constant) next();
    r->module = module;
    r->handle = true;
    r->fields = (Table)TABLE(Member);
    r->name = expect_name("the name of a type in C");
    check_c_name(&r->name);
    const Record *old = find_any_record(&r->name);
    if (old) fail_duplicate("handle", "declared", &r->name, &old->name, old->module);
    for (int i = 0; i < records.count; i++) {
        const size_t len = record_at(i)->tag ? strlen(record_at(i)->tag) : 0;
        if (len == r->name.len && memcmp(record_at(i)->tag, r->name.s, len) == 0) fail_two_kinds(&r->name, "state", record_at(i));
    }
    if (find_borrowed(&r->name)) fail(r->name.line, r->name.col, "'%s' is a built-in type", find_borrowed(&r->name)->name);
    if (find_const(&r->name)) fail_const_record(&r->name, r);
    expect(T_SEMI, "';'");
    Buf name = { 0 }, nullable = { 0 }, c = { 0 }, usage = { 0 };
    add(&name, "%.*s", (int)r->name.len, r->name.s);
    add(&nullable, "nullable %s", name.s);
    add(&c, "%s%s *", r->constant ? "const " : "", name.s);
    add(&usage, "extern handle %s%s", r->constant ? "const " : "", name.s);
    Type t = { .kind = TK_HANDLE, .name = name.s, .c = c.s, .record = r, .bytes = 8, .align = 8, .bytes32 = 4, .align32 = 4 };
    r->type = new_type(t);
    t.name = nullable.s;
    t.nullable = true;
    r->nullable = new_type(t);
    r->usage = usage.s;
    records.count++; /* from here on it can be used */
    nhandles++;
}

static void parse_function(bool external);

/* What C declares: "extern" and a constant, a state, a handle or a function */
static void parse_extern(void) {
    next();
    c_types = true;
    if (at_const()) parse_const(true);
    else if (at_state()) parse_state(true);
    else if (is_name(&tok, "handle")) parse_handle();
    else if (tok.kind == T_FN) parse_function(true);
    else fail(tok.line, tok.col, "expected 'const', 'state', 'handle' or 'fn' after 'extern' but found %s", describe());
}

/* ---- functions of C
 *
 * An 'extern fn' says again what the prototype of a function in a C header is, and the C compiler compares the two: see print_bindings. The types are
 * those of C, so there is no Int, and a value is tested when it does not surely fit. A pointer to elements always has a length: either
 * a number of them that the function needs, or another parameter, which the call then does not write, because ok fills it in from
 * the buffer. Handles, states and buffers are the only pointers. Everything is tested before the call, or there is none; see gen_extern_call.
 * What the function does with all that is up to whoever writes the 'extern fn': "What a binding promises" in the guide. */

/* The rest of a buffer: "[" "]" "len" NAME, or "[" size "]". The current token is the type of the elements. */
static const Type *parse_c_buffer(Member *m, const Type *elem, bool writable) {
    next();
    next();
    if (tok.kind == T_RBRACKET) {
        const Token end = tok;
        next();
        if (!is_name(&tok, "len") || is_next(',') || is_next(')'))
            fail(end.line, end.col, "a buffer does not go to C without its length: %s[] len n, where the parameter n is the number of elements, or %s[16] if the function needs 16", elem->name, elem->name);
        next();
        Buf length = { 0 };
        const Token name = expect_name("the parameter with the number of elements");
        add(&length, "%.*s", (int)name.len, name.s);
        m->length = length.s;
        m->path = (Table)TABLE(Token);
        *(Token *)new_entry(&m->path) = name; /* for link_lengths */
        m->path.count++;
    } else {
        m->least = parse_dimension(INT64_MAX / elem->bytes, "a buffer cannot have so many elements");
        if (tok.kind == T_LBRACKET) fail(tok.line, tok.col, "a buffer has only one dimension; a row of an array can be one");
    }
    return buffer_type(elem, writable, 0);
}

/* The type of a parameter m of a C function, or with NULL that of its result. */
static const Type *parse_c_type(Member *m) {
    const Token start = tok;
    const Type *t = tok.kind == T_KTEXT ? &ty_text : tok.kind == T_KBOOL ? &ty_bool : parse_handle_type();
    if (t) {
        next();
        return t;
    }
    if (tok.kind == T_KINT) fail(tok.line, tok.col, "C has no Int; write I64 for an int64_t, or the type that the function has, such as I32 or Size");
    const bool writable = at_mut();
    if (writable) next();
    const Record *const r = tok.kind == T_NAME ? find_any_record(&tok) : NULL;
    if (r) fail_if_hidden(record_kind(r), &tok, r->module);
    if (r && r->handle) fail(start.line, start.col, "'mut' belongs to a buffer or a state; 'extern handle' says whether a handle is a pointer to const");
    if (r && !r->state) fail(tok.line, tok.col, "a function of C does not know the record '%s'; pass its fields, or a state", r->type->name);
    t = find_element(&tok);
    if (!t)
        fail(start.line, start.col, "%s of a function of C is a number of type U8, I8, U16, I16, U32, I32, U64, I64, F32, F64, Size or Char, a Bool, a Text%s, but found %s%s",
             m ? "a parameter" : "the result", m ? ", a handle, a state, or a buffer with its length" : " or a handle", describe(), is_name(&tok, "Bytes") || is_name(&tok, "Samples") ? "; a buffer is like mut U8[] len n" : "");
    const bool buffer = is_next('[');
    if (!m && (buffer || is_state(t) || writable))
        fail(start.line, start.col, "a function of C gives a number, a Bool, a Text or a handle; for more it needs an adapter in C, which stores it in a buffer or a state of the caller");
    if (buffer) return parse_c_buffer(m, t, writable);
    if (writable && !is_state(t)) fail(start.line, start.col, "'mut' belongs to a buffer or a state; a number is passed by value");
    if (t == &ty_void) fail(start.line, start.col, m ? "Void is only the type of what is behind a pointer: Void[] len n" : "a function without a result has no '->'");
    next();
    return writable ? t->record->changing : t;
}

/* Finds the parameters that are the lengths of buffers, once all are known. */
static void link_lengths(void) {
    for (int i = 0; i < fn->params.count; i++) {
        Member *const m = member(&fn->params, i);
        if (!m->length) continue;
        const Token *const name = entry(&m->path, 0);
        int k = 0;
        while (k < fn->params.count && !same_name(&member(&fn->params, k)->name, name)) k++;
        if (k == fn->params.count) fail(name->line, name->col, "there is no parameter '%s'; the length of a buffer is a parameter of the same function", m->length);
        const Type *const t = member(&fn->params, k)->type;
        if (t->kind != TK_STORED || t->value != &ty_int || t == &ty_char)
            fail(name->line, name->col, "'%s' is %s; the length of a buffer is a number of type U8, I8, U16, I16, U32, I32, U64, I64 or Size", m->length, t->name);
        m->count = k;
        member(&fn->params, k)->counted = true;
    }
}

/* NAME "(" [ NAME ":" TYPE { "," NAME ":" TYPE } ] ")" [ "->" TYPE ], after "fn" */
static void parse_signature(void) {
    fn->module = module;
    fn->name = expect_name("a function name");
    if (fn->external) check_c_name(&fn->name);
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
        Member m = { .name = name };
        m.type = fn->external ? parse_c_type(&m) : parse_type(true);
        *(Member *)new_entry(&fn->params) = m;
        fn->params.count++;
        if (fn->host && member(&fn->params, 0)->type != &ty_host)
            fail(name.line, name.col, "the first parameter of a host function must be a Host");
    }
    if (fn->host && fn->params.count == 0) fail(tok.line, tok.col, "the first parameter of a host function must be a Host");
    next();
    if (!v1 && tok.kind == (fn->host || fn->external ? T_SEMI : T_LBRACE)) {
        fn->ret = &ty_none;
    } else {
        expect(T_ARROW, "'->' and a return type");
        const Token result = tok;
        if (fn->host && tok.kind == T_KTEXT) fail(tok.line, tok.col, "a host function returns an Int, a Bool or a record, not Text");
        fn->ret = fn->external ? parse_c_type(NULL) : parse_type(false);
        if (is_handle(fn->ret) && !fn->external) fail(result.line, result.col, "only an 'extern fn' gives a handle; it is borrowed from C, and no function here returns one");
    }
    link_lengths();
    Buf start = { 0 };
    add(&start, "%.*s(", (int)fn->name.len, fn->name.s);
    fn->usage = fn->call = make_usage(start.s, &fn->params, ")", false);
    if (fn->external) fn->call = make_usage(start.s, &fn->params, ")", true);
    for (int i = 0; i < fn->params.count; i++) fn->nargs += !member(&fn->params, i)->counted;
}

static void parse_function(bool external) {
    if (module->nfns++ == MAX_FNS) fail(tok.line, tok.col, "more than %d functions", MAX_FNS);
    if (fns.count == MAX_ALL_FNS) fail(tok.line, tok.col, "more than %d functions in the program", MAX_ALL_FNS);
    fn = new_entry(&fns);
    fn->external = external;
    fn->host = !external && at_host();
    if (fn->host) next();
    expect(T_FN, fn->host ? "'fn' after 'host'" : "'fn'");
    parse_signature();
    if (!fn->host && !external) {
        fn->body = parse_block();
    } else {
        if (tok.kind == T_LBRACE) fail(tok.line, tok.col, external ? "an 'extern fn' has no body: C defines it; end it with ';'" : "a host function has no body: the C program defines it; end it with ';'");
        expect(T_SEMI, "';'");
    }
    module->nexternal += external;
    nexternal += external;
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
            fail(name->line, name->col, "'%.*s' is a %s in module '%s' and a constant in module '%s'; one file cannot use both",
                 (int)k->name.len, k->name.s, record_kind(r), r->module->name, m->name);
    }
    for (int i = 0; i < records.count; i++) {
        const Record *r = record_at(i);
        const Const *k = r->module == m ? find_const(&r->name) : NULL;
        if (k)
            fail(name->line, name->col, "'%.*s' is a constant in module '%s' and a %s in module '%s'; one file cannot use both",
                 (int)r->name.len, r->name.s, k->module->name, record_kind(r), m->name);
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
        else if (at_state()) parse_state(false);
        else if (at_const()) parse_const(false);
        else if (at_extern()) parse_extern();
        else if (at_include()) parse_include();
        else parse_function(false);
        if (v1 && tok.kind == T_FN) fail(tok.line, tok.col, "only one function per file");
    } while (tok.kind == T_FN || at_record() || at_state() || at_const() || at_extern() || at_include() || at_host());
    if (at_use()) fail(tok.line, tok.col, "'use' must come first in the file, before every function and record");
    if (tok.kind != T_EOF)
        fail(tok.line, tok.col, "expected %s but found %s",
             v1 ? "end of file after the function" : "'fn', 'record' or end of file", describe());
    if (module == module_at(0) && module->nfns == module->nexternal)
        fail(tok.line, tok.col, "expected 'fn' but found end of file; a file needs at least one function%s", module->nexternal ? ", and those of C are not its own; one with only declarations is there for 'use'" : "");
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

/* The same Int in two's complement, without a cast of what does not fit. */
static int64_t to_signed(uint64_t v) { return v <= INT64_MAX ? (int64_t)v : -(int64_t)(UINT64_MAX - v) - 1; }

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

/* -v, or the largest Int if that does not fit: then abs has no result for v. */
static int64_t negated(int64_t v) { return v == INT64_MIN ? INT64_MAX : -v; }

/* A float has no range: lo..hi of such an expression is that of Int, and says nothing. */
static void range_call(Expr *e) {
    Expr *const *x = e->args;
    if (e->fn == B_LEN && x[0]->type->size > 0) {
        e->lo = e->hi = x[0]->type->size;
    } else if ((e->fn == B_LEN && x[0]->kind != E_VAR) || e->fn == B_TEXT_LEN) { /* what C passes as a length can be anything */
        e->lo = 0;
        if (e->fn == B_LEN && is_buffer_field(x[0])) e->hi = x[0]->member->longest;
    } else if (e->fn == B_MIN) {
        e->lo = min64(x[0]->lo, x[1]->lo);
        e->hi = min64(x[0]->hi, x[1]->hi);
    } else if (e->fn == B_MAX) {
        e->lo = max64(x[0]->lo, x[1]->lo);
        e->hi = max64(x[0]->hi, x[1]->hi);
    } else if (e->fn == B_ABS && x[0]->type == &ty_int) {
        const int64_t a = negated(x[0]->lo), b = negated(x[0]->hi);
        e->safe = x[0]->lo > INT64_MIN;
        e->lo = x[0]->lo > 0 ? x[0]->lo : x[0]->hi < 0 ? b : 0;
        e->hi = max64(a, x[0]->hi);
    } else if (e->fn == B_ROUND_SAT) {
        e->lo = x[1]->ival;
        e->hi = x[2]->ival;
    } else if (e->fn == B_F32_BITS) {
        e->lo = INT32_MIN;
        e->hi = INT32_MAX;
    } else if (e->fn == B_F32_FROM_BITS) {
        e->safe = x[0]->lo >= INT32_MIN && x[0]->hi <= UINT32_MAX;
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
    if (e->kind == E_FIELD) return; /* a preflight does not look into the 'let' of a record, and a field of a state can change */
    if (e->kind == E_FN_CALL) return; /* the range of its result does not depend on the arguments */
    if (e->kind == E_FLIP || (e->kind == E_BIN && is_bits(e->op))) return; /* nor of these */
    if (e->kind == E_CALL && e->fn >= B_NEW && e->fn != B_MAX && e->fn != B_ABS) return;
    if (e->kind == E_VAR && e->sym->let) e->sym->let->indexes = true;
    mark_lets(e->a);
    mark_lets(e->b);
    mark_lets(e->c);
    for (int i = 0; i < e->nargs; i++) mark_lets(e->args[i]);
}

/* ---------- closer ranges ---------- */

/* The checker says little about the result of a bit operator: nothing about a shift, and nothing about an | or ^ of
 * shifts. What it says decides about all C, so it stays like that. Loops with a fast copy need more: bytes that
 * are put together with | and << must be known to fit in int32_t. So each Int has a second range, low..high. It
 * is computed by the same rules from the second ranges of the operands, and by better ones for & | ^ << >>. Without these
 * operators it is the first one. Only a preflight and the fast copies behind it use it: see low(). */

/* Shifts a, which is known to fit. */
static int64_t shifted(int64_t a, int64_t n) { return to_signed((uint64_t)a << n); }
static int64_t shifted_down(int64_t a, int64_t n) { return a < 0 ? -1 - (int64_t)((uint64_t)(-1 - a) >> n) : (int64_t)((uint64_t)a >> n); }

static void range_bits_closer(Expr *e, Tok op, const Expr *a, const Expr *b) {
    range_bits(e, op, a, b);
    if (op == T_AND_BITS && (a->lo >= 0 || b->lo >= 0)) { /* it has no bit that the operand does not have */
        e->lo = 0;
        e->hi = a->lo < 0 ? b->hi : b->lo < 0 ? a->hi : min64(a->hi, b->hi);
    } else if (op == T_SHL && e->safe) { /* more bits: further from 0 */
        e->lo = shifted(a->lo, a->lo < 0 ? b->hi : b->lo);
        e->hi = shifted(a->hi, a->hi < 0 ? b->lo : b->hi);
    } else if (op == T_SHR && e->safe) {
        e->lo = shifted_down(a->lo, a->lo < 0 ? b->lo : b->hi);
        e->hi = shifted_down(a->hi, a->hi < 0 ? b->hi : b->lo);
    }
}

/* Whether (a >> n) & m is the same with zeros instead of copies of the sign, in 32 bits: m has none of these bits. For
 * n > 0 the shifted number then fits in int32_t, too. */
static bool is_masked(const Expr *shift, const Expr *m) {
    if (shift->kind != E_BIN || shift->op != T_SHR || shift->a->low < INT32_MIN || shift->a->high > INT32_MAX) return false;
    const Expr *n = shift->b;
    return n->low > 0 && n->high < 32 && m->low >= 0 && m->high < INT64_C(1) << (32 - n->high);
}

/* e with its second range as the first one, for the functions above. */
static Expr closer(const Expr *e) {
    Expr r = *e;
    r.lo = e->low;
    r.hi = e->high;
    return r;
}

static void range_closer(Expr *e) {
    if (!e) return;
    Expr r = { .kind = e->kind, .fn = e->fn, .lo = INT64_MIN, .hi = INT64_MAX }, a, b, args[MAX_ARGS], *list[MAX_ARGS];
    range_closer(e->a);
    range_closer(e->b);
    range_closer(e->c);
    for (int i = 0; i < e->nargs; i++) range_closer(e->args[i]);
    e->low = e->lo;
    e->high = e->hi;
    e->sure = e->safe;
    if (e->type != &ty_int) return;
    if (e->kind == E_VAR) {
        e->low = e->sym->low;
        e->high = e->sym->high;
    }
    if (e->kind == E_BIN || e->kind == E_IF) {
        a = closer(e->kind == E_IF ? e->c : e->a);
        b = closer(e->b);
        if (e->kind == E_IF) r.lo = min64(a.lo, b.lo), r.hi = max64(a.hi, b.hi);
        else if (is_arith(e->op)) range_arith(&r, e->op, &a, &b);
        else range_bits_closer(&r, e->op, &a, &b);
        if (e->kind == E_BIN && e->op == T_AND_BITS) {
            e->a->masked = is_masked(e->a, e->b);
            e->b->masked = is_masked(e->b, e->a);
        }
    } else if (e->kind == E_NEG) {
        a = (Expr){ .kind = E_INT };
        b = closer(e->a);
        range_arith(&r, T_MINUS, &a, &b);
    } else if (e->kind == E_CALL) {
        for (int i = 0; i < e->nargs; i++) args[i] = closer(e->args[i]), list[i] = &args[i];
        r.args = list;
        range_call(&r);
    } else {
        return;
    }
    e->sure |= r.safe;
    if (max64(e->low, r.lo) > min64(e->high, r.hi)) return; /* in a loop that never runs */
    e->low = max64(e->low, r.lo);
    e->high = min64(e->high, r.hi);
}

/* A 'let' and the index of a loop have the second range of their values, too. */
static void ranges_closer(Stmt *s) {
    for (; s; s = s->next) {
        range_closer(s->target);
        range_closer(s->e);
        range_closer(s->e2);
        range_closer(s->e3);
        if (s->kind == S_LET) {
            s->sym->low = s->e->low;
            s->sym->high = s->e->high;
        } else if (s->kind == S_FOR) {
            Expr start = closer(s->e), end = closer(s->e2), step = s->e3 ? closer(s->e3) : start;
            Stmt loop = { .e = &start, .e2 = &end, .e3 = s->e3 ? &step : NULL };
            range_index(&loop);
            s->sym->low = s->never || loop.never ? s->lo : max64(s->lo, loop.lo);
            s->sym->high = s->never || loop.never ? s->hi : min64(s->hi, loop.hi);
        }
        ranges_closer(s->then_body);
        ranges_closer(s->else_body);
    }
}

/* ---------- float literals ---------- */

/* The digits of a literal are an integer n and a power of 10. They are rounded to F32 or F64 in one
 * step and with integers only, so neither the floats nor the locale of the machine that runs this
 * compiler matter: value = n / d with whole numbers n and d, and the bits of the result are those of
 * a long division. What is left of n then says how to round. */

#define BIG_WORDS 136 /* 32 bits each; the largest number here is about 10^1131 * 2^55 */
#define MAX_DIGITS 800 /* that count; a number in the middle between two of F64 has at most 768 */
typedef struct {
    uint32_t w[BIG_WORDS]; /* the lowest first */
    int n;                 /* the words above are 0 */
} Big;

/* b = b * by + plus */
static void big_multiply(Big *b, uint32_t by, uint32_t plus) {
    uint64_t v = plus;
    for (int i = 0; i < b->n || v > 0; i++) {
        if (i == BIG_WORDS) fail_file("a float literal needs too many digits");
        v += (uint64_t)b->w[i] * by;
        b->w[i] = (uint32_t)v;
        v >>= 32;
        if (i >= b->n) b->n = i + 1;
    }
}

static void big_power(Big *b, uint32_t base, int64_t exponent) {
    for (; exponent > 0; exponent--) big_multiply(b, base, 0);
}

/* b = b * 2^bits */
static void big_shift(Big *b, int bits) {
    big_power(b, UINT32_C(1) << 31, bits / 31);
    big_multiply(b, UINT32_C(1) << bits % 31, 0);
}

static int big_compare(const Big *a, const Big *b) {
    int i = BIG_WORDS - 1;
    while (i > 0 && a->w[i] == b->w[i]) i--;
    return (a->w[i] > b->w[i]) - (a->w[i] < b->w[i]);
}

/* a = a - b, for a >= b */
static void big_subtract(Big *a, const Big *b) {
    uint64_t borrow = 0;
    for (int i = 0; i < BIG_WORDS; i++) {
        const uint64_t v = (uint64_t)a->w[i] - b->w[i] - borrow;
        a->w[i] = (uint32_t)v;
        borrow = v >> 63;
    }
}

/* How many bits the number has, without zeros at the front. */
static int big_bits(const Big *b) {
    int n = 32 * b->n;
    while (n > 0 && !(b->w[(n - 1) / 32] >> (n - 1) % 32 & 1)) n--;
    return n;
}

static _Noreturn void fail_float(const Expr *e, const Type *type, bool large) {
    fail(e->line, e->col, "%.*s%s is too %s for %s%s", (int)(e->len > 40 ? 40 : e->len), e->s, e->len > 40 ? "..." : "",
         large ? "large" : "small", type->name, large ? "" : ": it would become 0");
}

/* The C text of a literal with this type, which is a hexadecimal one with exactly the bits of the value. */
static const char *float_text(const Expr *e, const Type *type) {
    const bool f32 = type == &ty_f32;
    const int bits = f32 ? 24 : 53, lowest = f32 ? -149 : -1074, highest = f32 ? 127 : 1023; /* of the smallest and the largest number */
    const char *const sign = e->ival ? "-" : "", *const suffix = f32 ? "f" : "", *p = e->s, *const end = p + e->len;
    Big n = { { 0 }, 0 }, d = { { 1 }, 1 };
    int64_t power = 0, exponent = 0; /* the value is n * 10^power */
    int digits = 0;
    Buf text = { 0 };
    bool point = false, more = false; /* whether a digit that is not in n is not 0 */
    for (; p < end && *p != 'e'; p++) {
        if (*p == '.') {
            point = true;
            continue;
        }
        const bool counts = digits > 0 || *p != '0';
        if (counts && digits < MAX_DIGITS) {
            big_multiply(&n, 10, (uint32_t)(*p - '0'));
            digits++;
        } else if (counts) {
            more |= *p != '0';
            power++;
        }
        if (point) power--;
    }
    if (digits == 0) {
        add(&text, "%s0x0p+0%s", sign, suffix);
        return text.s;
    }
    if (more) { /* any digit will do: it is the 801st, so it only says that the value is more than n */
        big_multiply(&n, 10, 1);
        digits++;
        power--;
    }
    if (p < end) {
        const bool negative = p[1] == '-';
        for (p += 1 + negative; p < end; p++)
            if (exponent < 2 * MAX_SRC) exponent = 10 * exponent + (*p - '0'); /* else it is too much for any number of digits */
        power += negative ? -exponent : exponent;
    }
    if (digits + power > 310) fail_float(e, type, true); /* the value is at least 10^(digits + power - 1) */
    if (digits + power < -330) fail_float(e, type, false);
    big_power(power < 0 ? &d : &n, 10, power < 0 ? -power : power);

    /* 2^top <= n / d < 2^(top + 1), and the last bit of the result stands for 2^last */
    int top = big_bits(&n) - big_bits(&d);
    Big a = n, b = d;
    big_shift(top < 0 ? &a : &b, top < 0 ? -top : top);
    if (big_compare(&a, &b) < 0) top--;
    int last = top - bits + 1 > lowest ? top - bits + 1 : lowest;
    big_shift(last < 0 ? &n : &d, last < 0 ? -last : last);
    big_shift(&d, bits - 1);
    uint64_t q = 0; /* n / d */
    for (int i = 0; i < bits; i++) {
        const bool one = big_compare(&n, &d) >= 0;
        q = 2 * q + one;
        if (one) big_subtract(&n, &d);
        big_multiply(&n, 2, 0);
    }
    const int half = big_compare(&n, &d); /* n / d is the part after the last bit now, times 2 */
    if (half > 0 || (half == 0 && q % 2 == 1)) q++;
    if (q == 0) fail_float(e, type, false);
    if (q >> bits) { /* it has been rounded up to the next power of 2 */
        q >>= 1;
        last++;
    }
    for (; !(q >> 52); last--) q <<= 1;
    if (last + 52 > highest) fail_float(e, type, true);
    char hex[14]; /* the 52 bits after the first one, without zeros at the end */
    int len = snprintf(hex, sizeof hex, "%013" PRIx64, q & ((UINT64_C(1) << 52) - 1));
    while (len > 0 && hex[len - 1] == '0') len--;
    add(&text, "%s0x1%s%.*sp%+d%s", sign, len ? "." : "", len, hex, last + 52, suffix);
    return text.s;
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
    *s = (Sym){ .name = *name, .type = type, .kind = kind, .lo = INT64_MIN, .hi = INT64_MAX, .low = INT64_MIN, .high = INT64_MAX, .outer = scope, .visible = visible + 1 };
    return scope = s;
}

/* ---- types of float literals
 *
 * A float literal has no type of its own. It is ty_open until something around it decides, and
 * so is an operation, a conditional expression or a mathematical function whose operands
 * are all open. check_open gives that type; adapt lets an operand with a type decide
 * for the other one; settle ends it, for all literals in the expression: with the type that
 * is expected there, or F64. Only expressions are open, never a name. */

static const Type *check_open(Expr *e);

static void settle(Expr *e, const Type *want) {
    if (!e || e->type != &ty_open) return;
    e->type = want == &ty_f32 ? &ty_f32 : &ty_f64;
    if (e->kind == E_FLOAT) e->s = float_text(e, e->type);
    settle(e->a, e->type);
    settle(e->b, e->type);
    settle(e->c, e->type);
    for (int i = 0; i < e->nargs; i++) settle(e->args[i], e->type);
}

static void adapt(Expr *a, Expr *b) {
    if (a->type == b->type) return;
    settle(a, b->type);
    settle(b, a->type);
}

/* The type of e, where want is expected. NULL if nothing is. */
static const Type *check_as(Expr *e, const Type *want) {
    check_open(e);
    settle(e, want);
    return e->type;
}

static const Type *check_expr(Expr *e) { return check_as(e, NULL); }

/* What to do if a number has another type than it needs. */
static const char *convert_hint(const Type *want, const Type *got) {
    if (is_float(want) && is_float(got)) return "; f32(...) and f64(...) convert";
    if (is_float(want) && got == &ty_int) return "; f32(...) and f64(...) convert, and a literal needs a point: 2.0";
    if (want == &ty_int && is_float(got)) return "; trunc(...) and round_even(...) give an Int";
    return "";
}

/* The same for two operands that must have one type. */
static const char *match_hint(const Type *a, const Type *b) { return is_float(a) ? convert_hint(a, b) : convert_hint(b, a); }

static int64_t constant_value(const Expr *e);
static const Type *check_slice(Expr *e);
static const Type *check_call(Expr *e);

static const Type *check_element(Expr *e);
static const Type *check_field(Expr *e);

/* ---- paths
 *
 * A place in a state is a path: a name, then fields and indexes, such as m.track[i].send[k][0].target. Its root is a
 * parameter that is a state or a buffer of states, a 'var', or a 'ref', and says whether what is behind it can be changed. The
 * path goes through states and arrays with a fixed size, all of them in the memory of the root, and through buffer fields.
 *
 * The type of each step is the one it can be used as: a number that is read, or a state, an array or a buffer as an argument, with
 * the authority of the root. Expr.stored is the type in memory. Nothing is known about a field but that: any store,
 * and any function that is called, can change it, because two names can stand for the same memory.
 *
 * ---- buffer fields
 *
 * A buffer field is a pointer to memory of the C program, and its length is a constant or another field. The C program sets both,
 * and promises that neither changes while a call runs. So there are two kinds of authority, which have nothing to do with each other:
 *   - The elements. Whether they can be changed says the 'mut' of the field, and nothing before it in the path: a state that can only be
 *     read has buffers that can be written to, and one that can be changed has some that cannot.
 *   - The pointer and the length. No program can change them, whatever the root is. There is no assignment for a pointer. The field with the
 *     length, or the one of the state in which it is, is 'fixed': it is read-only, with all that is in it. All ways to change
 *     something ask for the authority in the type of the place, and check_field takes it away there; an assignment to the length itself, whose
 *     type is Int, asks for the mark. And a state with a buffer field is not plain, nor is one around it, so none is ever copied over.
 *
 * Still, nothing is remembered about a pointer or a length: each access and each argument reads them again, tests the index
 * against what it has just read, and no preflight says anything about such an index. A function that gets the buffer as an argument has a
 * pointer and a length of its own, and fast copies of its loops like for every parameter. */

/* What a field or an element with this type in memory is used as. */
static const Type *type_in(const Type *stored, bool writable) {
    if (stored->kind == TK_STORED) return stored->value;
    if (is_state(stored)) return writable ? stored->record->changing : stored;
    return is_array(stored) ? buffer_type(stored->elem, writable, stored->size) : stored; /* Bool, and a buffer field, which has its own 'mut' */
}

/* The part of a place that decides whether it can be changed: the last buffer field in it that is not the end, or else the root. */
static const Expr *authority(const Expr *place) {
    while (place->kind != E_VAR && !(place->kind != E_FIELD && is_buffer_field(place->a))) place = place->a;
    return place->kind == E_VAR ? place : place->a;
}

/* For a message, after "cannot be changed": the field that says so if it is the length of a buffer field, or has it in it. */
static const char *fixed_note(const Expr *place) {
    if (place->kind != E_VAR && place->kind != E_FIELD && place->kind != E_INDEX && place->kind != E_SLICE) return ""; /* bytes(t) */
    if (is_buffer_field(place)) return ""; /* only its own 'mut' matters */
    Buf b = { 0 };
    const Expr *const end = authority(place), *found = NULL;
    for (const Expr *e = place; e != end; e = e->a)
        if (e->kind == E_FIELD && e->member && e->member->fixed) found = e;
    if (!found && end->kind == E_VAR && end->sym && end->sym->kind == K_REF && !is_buffer(end->type)) return fixed_note(end->sym->place);
    if (found && found->member->constant) add(&b, ": '%s' is const in C", place_name(found));
    else if (found) add(&b, ": '%s' is the length of a buffer field, or has it in it, and only the C program changes that", place_name(found));
    return found ? b.s : "";
}

/* e is a step to something with this type in memory. */
static const Type *check_step(Expr *e, const Type *stored, bool writable) {
    e->stored = stored;
    if (stored->kind == TK_STORED) {
        e->lo = stored->lo;
        e->hi = stored->hi;
    }
    return e->type = type_in(stored, writable);
}

/* The type of a place or an argument: it may also be a buffer, a state or another borrowed parameter, or open. */
static const Type *check_place(Expr *e) {
    if (e->kind == E_SLICE) return check_slice(e);
    if (e->kind == E_INDEX) return check_element(e);
    if (e->kind == E_FIELD) return check_field(e);
    if (e->kind == E_CALL && e->fn == B_BYTES) return check_call(e);
    if (e->kind != E_VAR) return check_open(e);
    if (!e->sym) e->sym = lookup(&e->name); /* the name of a table is known already */
    for (int i = 0; !e->sym && i < consts.count; i++)
        if (same_name(&const_at(i)->name, &e->name)) fail_if_hidden("constant", &e->name, const_at(i)->module);
    if (!e->sym) fail(e->line, e->col, "unknown name '%.*s'", (int)e->name.len, e->name.s);
    e->lo = e->sym->lo;
    e->hi = e->sym->hi;
    return e->type = e->sym->type;
}

/* The type that argument i of a call must have. For a number of a C function that is the type of its value: whether it fits is tested later. */
static const Type *parameter(const Expr *call, int i) {
    if (!call->callee) return builtins[call->fn].args[i];
    const Table *const params = &call->callee->params;
    int k = 0;
    while (member(params, k)->counted || i-- > 0) k++;
    const Type *const t = member(params, k)->type;
    return t->kind == TK_STORED ? t->value : t;
}

static bool is_any(const Type *t) { return t == &ty_any_float || t == &ty_any_number; }

/* A limit of round_sat, which is computed now. Between -2^51 and 2^51, ok_round_sat gets by with one addition. */
static void check_limit(Expr *e) {
    const int64_t v = constant_value(e), most = INT64_C(1) << 51;
    if (v < -most || v > most) fail(e->line, e->col, "a limit of round_sat must be -2^51 to 2^51, but this one is %" PRId64, v);
    *e = (Expr){ .kind = E_INT, .line = e->line, .col = e->col, .type = &ty_int, .ival = v, .lo = v, .hi = v };
}

/* Whether a parameter with elements 'want' can have a buffer with elements 'got'. A Char[] or a Void[] is a buffer of bytes, and so is what is in
 * numbers of any type, but not what is in a state, or a pointer. The other way round, bytes are a U8[] and nothing else. */
static bool holds(const Type *want, const Type *got) {
    return want == got || (is_byte(want) && (is_number(got) || is_byte(got))) || (want == &ty_u8 && is_byte(got));
}

/* Whether both are buffers with the same elements, or bytes, or the same state, or the same handle. If one of the two handles can be NULL and
 * the other one cannot, the value is tested. */
static bool is_alike(const Type *want, const Type *got) {
    if (is_handle(want)) return is_handle(got) && want->record == got->record;
    return is_buffer(want) ? is_buffer(got) && holds(want->elem, got->elem) : is_state(want) && is_state(got) && want->record == got->record;
}

/* Whether 'got' can be where 'want' is: a read-only buffer or state not as mut. */
static bool accepts(const Type *want, const Type *got) {
    return want == got || (is_alike(want, got) && (got->writable || !want->writable));
}

static const char *view_hint(const Type *want, const Type *got) { return is_alike(want, got) ? ", which cannot be changed" : convert_hint(want, got); }

/* copy(to, from) and fill(buffer, value). Their buffers have numbers as elements, of any type; copy also takes plain states. */
static const Type *check_move(Expr *e) {
    const char *const usage = builtins[e->fn].usage;
    Expr *to = e->args[0], *from = e->args[1];
    const Type *t = check_place(to);
    settle(to, NULL);
    if (e->fn == B_COPY && is_buffer(t) && is_state(t->elem)) need_plain(t->elem, to->line, to->col, "copied");
    else if (!is_buffer(t) || !is_number(t->elem))
        fail(to->line, to->col, "argument 1 of %s must be a buffer of numbers but is %s", usage, t->name);
    if (!t->writable) fail(to->line, to->col, "argument 1 of %s is %s, which cannot be changed%s", usage, t->name, fixed_note(to));
    if (e->fn == B_COPY) {
        const Type *got = check_place(from);
        settle(from, NULL);
        if (!is_buffer(got) || got->elem != t->elem)
            fail(from->line, from->col, "argument 2 of %s must be a buffer of %s, like argument 1, but is %s", usage, t->elem->name, got->name);
    } else {
        const Type *got = check_as(from, t->elem->value);
        if (got != t->elem->value)
            fail(from->line, from->col, "argument 2 of %s must be %s for elements of type %s but is %s%s", usage, t->elem->value->name, t->elem->name,
                 got->name, convert_hint(t->elem->value, got));
    }
    return e->type = &ty_none;
}

/* clear(state) */
static const Type *check_clear(Expr *e) {
    Expr *to = e->args[0];
    const Type *t = check_place(to);
    settle(to, NULL);
    if (!is_state(t))
        fail(to->line, to->col, "argument 1 of clear(state) must be a state but is %s%s", t->name,
             !is_buffer(t) || is_pointer(t->elem) ? "" : is_state(t->elem) || is_buffer(t->elem) ? "; clear its states one by one" : "; fill(...) stores a number in all elements");
    if (!t->writable) fail(to->line, to->col, "argument 1 of clear(state) is %s, which cannot be changed%s", t->name, fixed_note(to));
    need_plain(t, to->line, to->col, "cleared");
    return e->type = &ty_none;
}

/* is_null(field), also for a handle, from wherever it comes */
static const Type *check_is_null(Expr *e) {
    Expr *field = e->args[0];
    const Type *t = check_place(field);
    settle(field, NULL);
    if (is_handle(t) && !t->nullable) fail(field->line, field->col, "argument 1 of is_null(field) is %s, which is never NULL; one that can be is declared nullable %s", t->name, t->name);
    if (!is_buffer_field(field) && !is_handle(t))
        fail(field->line, field->col, "argument 1 of is_null(field) must be a buffer field of a state%s but is %s%s", nhandles > 0 ? " or a nullable handle," : "", t->name,
             is_pointer(t) ? field->kind == E_SLICE ? ", a slice" : ", a parameter" : "");
    return e->type = &ty_bool;
}

static const Type *check_call(Expr *e) {
    if (e->kind == E_CALL && (e->fn == B_COPY || e->fn == B_FILL)) return check_move(e);
    if (e->kind == E_CALL && e->fn == B_CLEAR) return check_clear(e);
    if (e->kind == E_CALL && e->fn == B_IS_NULL) return check_is_null(e);
    const Fn *f = e->callee;
    const char *const usage = f ? f->call : builtins[e->fn].usage;
    const bool any_buffer = !f && e->fn == B_LEN;
    for (int i = 0; i < e->nargs; i++) {
        Expr *arg = e->args[i];
        const Type *got = check_place(arg), *want = parameter(e, i);
        if (is_any(want) && i > 0) { /* the arguments have one type */
            adapt(e->args[0], arg);
            want = e->args[0]->type;
            if (arg->type == want) continue; /* maybe open */
        } else if (is_any(want) && (is_float(got) || (want == &ty_any_number && got == &ty_int))) {
            continue;
        }
        settle(arg, want);
        got = arg->type;
        if (any_buffer ? !is_buffer(got) : !accepts(want, got))
            fail(arg->line, arg->col, "argument %d of %s must be %s but is %s%s%s", i + 1, usage,
                 any_buffer ? "a Bytes or Samples parameter" : want == &ty_any_number && e->fn == B_MIN ? "Int" : want->name, got->name,
                 any_buffer ? "; other buffers, such as F32[], have a length too" : view_hint(want, got), !any_buffer && is_alike(want, got) ? fixed_note(arg) : "");
    }
    const Type *result = f ? f->ret : builtins[e->fn].result;
    const bool open = e->nargs > 0 && e->args[0]->type == &ty_open;
    if (is_any(result)) result = e->args[0]->type; /* maybe open */
    else if (e->nargs > 0) settle(e->args[0], NULL);
    if (!f && (e->fn == B_F32 || e->fn == B_F64) && e->args[0]->type == result && !open)
        fail(e->args[0]->line, e->args[0]->col, "argument 1 of %s is %s already", usage, result->name);
    if (!f && e->fn == B_ROUND_SAT) {
        check_limit(e->args[1]);
        check_limit(e->args[2]);
        if (e->args[1]->ival > e->args[2]->ival) fail(e->args[1]->line, e->args[1]->col, "round_sat with lo above hi");
    }
    if (!f && (e->fn == B_F32 || e->fn == B_F64) && e->args[0]->type == &ty_int) mark_lets(e->args[0]); /* see "conversions in a preflight" */
    if (!f) range_call(e);
    else if (OKLANG_OPTIMIZE && f->ret == &ty_int) e->lo = f->lo, e->hi = f->hi;
    if (result->kind == TK_STORED) { /* of a function of C: the conversion from its type says what the value can be */
        e->lo = result->lo;
        e->hi = result->hi;
        result = result->value;
    }
    return e->type = result;
}

/* PLACE.FIELD */
static const Type *check_field(Expr *e) {
    const Type *t = check_place(e->a);
    if (!is_record(t) && !is_state(t))
        fail(e->line, e->col, "'%s' is %s; only a record%s has fields", place_name(e->a), t->name, nstates ? " or a state" : "");
    const Record *r = t->record;
    const int i = find_field(r, &e->name);
    if (i == r->fields.count)
        fail(e->name.line, e->name.col, "there is no field '%.*s' in %s", (int)e->name.len, e->name.s, r->usage);
    const Member *m = member(&r->fields, i);
    if (is_record(t)) return e->type = m->type;
    e->member = m;
    return check_step(e, m->type, t->writable && !m->fixed);
}

static const Type *check_literal(Expr *e) {
    const Record *r = e->record;
    for (int i = 0; i < e->nargs; i++) {
        const Expr *value = e->args[i];
        const Member *m = member(&r->fields, i);
        const Type *t = check_as(e->args[i], m->type);
        if (t != m->type)
            fail(value->line, value->col, "field '%.*s' of %s is %s, but this value is %s%s", (int)m->name.len, m->name.s,
                 r->type->name, m->type->name, t->name, convert_hint(m->type, t));
    }
    return e->type = r->type;
}

/* The buffer before a "[". */
static const Type *check_buffer(Expr *e) {
    const Type *t = check_place(e->a);
    if (!is_buffer(t))
        fail(e->line, e->col, "'%s' is %s; only Bytes and Samples have elements, and buffers such as F32[]", place_name(e->a), t->name);
    return t;
}

/* PLACE[index], for a read or a write. */
static const Type *check_element(Expr *e) {
    const Type *t = check_buffer(e);
    if (t->elem == &ty_void) fail(e->line, e->col, "'%s' is %s, which has no elements here; pass it to a function as a U8[]", place_name(e->a), t->name);
    const Type *index = check_expr(e->b);
    if (index != &ty_int) fail(e->b->line, e->b->col, "an index must be Int but is %s", index->name);
    mark_lets(e->b);
    e->safe = e->b->lo >= 0 && e->b->hi < t->size;
    if (is_array(t)) e->member = e->a->member;
    return check_step(e, t->elem, t->writable);
}

/* PLACE[from..to] */
static const Type *check_slice(Expr *e) {
    const Type *t = check_buffer(e);
    if (is_buffer(t->elem)) fail(e->line, e->col, "'%s' has %s as elements, and there is no slice of those; a view stays in one of them", place_name(e->a), is_pointer(t->elem) ? "buffers" : "arrays");
    for (int i = 0; i < 2; i++) {
        Expr *end = i ? e->c : e->b;
        const Type *got = check_expr(end);
        if (got != &ty_int) fail(end->line, end->col, "the %s of a slice must be Int but is %s", i ? "end" : "start", got->name);
    }
    return e->type = t->size > 0 ? buffer_type(t->elem, t->writable, 0) : t;
}

static bool call_has_result(const Expr *e) { return (e->callee ? e->callee->ret : builtins[e->fn].result) != &ty_none; }

static const char *call_name(const Expr *e, int *len) {
    const char *name = e->callee ? e->callee->name.s : builtins[e->fn].name;
    *len = e->callee ? (int)e->callee->name.len : (int)strlen(name);
    return name;
}

#define STATE_VALUE "'%s' is a state; use a field of it, assign it to another state, or pass it to a function"

/* The type of e; ty_open if only float literals decide it. */
static const Type *check_open(Expr *e) {
    static const Expr zero = { .kind = E_INT };
    const Type *a, *b, *want;
    switch (e->kind) {
    case E_FLOAT: return e->type = &ty_open;
    case E_INT:
        e->lo = e->hi = e->ival;
        return e->type = &ty_int;
    case E_TEXT: return e->type = &ty_text;
    case E_BOOL: return e->type = &ty_bool;
    case E_VAR:
        a = check_place(e);
        if (is_state(a)) fail(e->line, e->col, STATE_VALUE, place_name(e));
        if (is_borrowed(a))
            fail(e->line, e->col, a->kind == TK_HOST ? "'%.*s' is a Host; it can only be passed to a function"
                                : a->kind == TK_FILE ? "'%.*s' is a File; it can only be passed to a function"
                                                     : "'%.*s' is a buffer; use an element of it, its len, or pass it to a function",
                 (int)e->name.len, e->name.s);
        return a;
    case E_INDEX: case E_FIELD:
        a = check_place(e);
        if (is_state(a)) fail(e->line, e->col, STATE_VALUE, place_name(e));
        if (is_buffer(a)) fail(e->line, e->col, "'%s' is %s; use an element of it, its len, or pass it to a function", place_name(e), is_pointer(a) ? "a buffer" : "an array");
        return a;
    case E_SLICE: fail(e->line, e->col, "a slice can only be passed to a function, for a buffer");
    case E_CALL: case E_FN_CALL:
        if (!call_has_result(e)) {
            int len;
            const char *name = call_name(e, &len);
            fail(e->line, e->col, "function '%.*s' has no result; its call is a statement: %.*s(...);", len, name, len, name);
        }
        if (e->kind == E_CALL && e->fn == B_BYTES) fail(e->line, e->col, "bytes(...) can only be passed to a function, for a U8[]");
        return check_call(e);
    case E_RECORD: return check_literal(e);
    case E_NEG:
        a = check_open(e->a);
        if (is_float(a)) return e->type = a;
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
        check_open(e->b);
        check_open(e->c);
        adapt(e->b, e->c);
        a = e->b->type;
        b = e->c->type;
        if (is_handle(a) || is_handle(b)) fail(e->line, e->col, "a conditional expression gives no handle; use an 'if' statement with a call in each block");
        if (a != b)
            fail(e->c->line, e->c->col, "both branches of a conditional expression must have the same type, "
                                        "but 'then' gives %s and 'else' gives %s%s", a->name, b->name, match_hint(a, b));
        e->lo = min64(e->b->lo, e->c->lo);
        e->hi = max64(e->b->hi, e->c->hi);
        return e->type = a;
    case E_BIN:
        break;
    }
    check_open(e->a);
    check_open(e->b);
    adapt(e->a, e->b);
    if (!is_arith(e->op) || e->op == T_PERCENT) { /* the result says nothing about the operands */
        settle(e->a, NULL);
        settle(e->b, NULL);
    }
    a = e->a->type;
    b = e->b->type;
    if ((is_float(a) || is_float(b)) && (is_compare(e->op) || (is_arith(e->op) && e->op != T_PERCENT))) {
        if (a != b)
            fail(e->oline, e->ocol, "'%s' needs both sides to have the same type, but the left is %s and the right is %s%s",
                 tok_text[e->op], a->name, b->name, match_hint(a, b));
        return e->type = is_compare(e->op) ? &ty_bool : a;
    }
    if (e->op == T_EQ || e->op == T_NE) {
        if (is_handle(a) || is_handle(b)) fail(e->oline, e->ocol, "handles cannot be compared; is_null(...) says whether a nullable one is NULL");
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
        case T_SHR: return shifted_down(a, b);
        default: return r; /* + - * */
        }
    default: break;
    }
    fail(e->line, e->col, "an Int constant is made of Int literals, constants declared above, - + * / %% ~ & | ^ << >>, wrap_add and wrap_mul");
}

/* The value of a constant that is not a Text literal. With 'literal', it starts as a number does, and not with a name. */
static const Expr *check_const(Expr *e, bool literal) {
    const Type *t = check_open(e);
    if (is_float(t)) { /* it keeps its digits: each use of the constant rounds them to the type that it needs */
        if (e->kind != E_FLOAT || !literal) fail(e->line, e->col, "a float constant is one literal, such as 0.5 or -1e-10");
        Expr any = *e;
        settle(&any, NULL); /* what is too large or too small for F64 is so for F32 */
        return e;
    }
    if (t == &ty_text) fail(e->line, e->col, "a Text constant is one literal");
    if (t != &ty_int) fail(e->line, e->col, "a constant is an Int, a Text or a float literal, but this value is %s", t->name);
    Expr *value = new_expr(E_INT, e->line, e->col);
    value->ival = constant_value(e);
    return value;
}

/* The size of an array, as an Int constant. */
static int64_t check_size(Expr *e) {
    if (e->kind == E_VAR && !e->sym)
        fail(e->line, e->col, "a size is an Int constant, and there is no constant '%.*s' above", (int)e->name.len, e->name.s);
    const Type *t = check_expr(e);
    if (t != &ty_int) fail(e->line, e->col, "a size must be Int but is %s", t->name);
    return constant_value(e);
}

/* The C text of an element of a table of constants. With 'literal', it starts as a number does, and not with a name. */
static const char *check_item(Expr *e, const Type *elem, bool literal) {
    const Type *t = check_open(e), *want = elem->value;
    if (!(is_float(t) && is_float(want)) && t != want)
        fail(e->line, e->col, "an element of this table must be %s but is %s%s", want->name, t->name, convert_hint(want, t));
    if (is_float(want)) {
        if (e->kind != E_FLOAT || !literal) fail(e->line, e->col, "a float in a table is one literal, such as 0.5 or -1e-10");
        return float_text(e, want);
    }
    const int64_t v = constant_value(e);
    if (v < elem->lo || v > elem->hi) fail(e->line, e->col, "%" PRId64 " does not fit %s", v, elem->name);
    Buf b = { 0 };
    if (is_u64(elem)) add(&b, "UINT64_C(%" PRIu64 ")", (uint64_t)v);
    else if (v == INT64_MIN) add(&b, "INT64_MIN");
    else if (is_wide(elem)) add(&b, elem->lo == 0 ? "UINT32_C(%" PRId64 ")" : "INT64_C(%" PRId64 ")", v);
    else add(&b, "%" PRId64, v);
    return b.s;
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

/* The name of a state that is a parameter, a 'var' or a 'ref'. */
static bool is_state_name(const Expr *e) {
    const Sym *sym = e->kind == E_VAR ? lookup(&e->name) : NULL;
    return sym && is_state(sym->type);
}

/* PLACE = PLACE; for two states: a copy of what is in it. A name stands for the same memory as before. */
static void check_state_copy(Stmt *s, const Type *want) {
    Expr *from = s->e;
    const Type *t = from->kind == E_VAR || from->kind == E_FIELD || from->kind == E_INDEX ? check_place(from) : check_expr(from);
    if (!is_alike(want, t))
        fail(from->line, from->col, "'%s' is a state %s, but this %s %s", place_name(s->target), want->record->type->name, is_state(t) ? "is" : "value is", t->name);
    need_plain(want, s->target->line, s->target->col, "copied");
}

static void check_assign(Stmt *s) {
    Expr *const to = s->target;
    const bool element = to->kind == E_INDEX, name = to->kind == E_VAR && !is_state_name(to);
    if (name) check_target(to);
    else check_place(to);
    if (to->kind == E_FIELD && is_record(to->a->type))
        fail(to->line, to->col, "a record never changes, so its fields cannot be assigned; make a new one with 'let'");
    const Type *want = to->type, *owner = name || to->kind == E_VAR ? want : to->a->type; /* which says whether it can be changed */
    if (is_buffer(want) && !name && is_pointer(innermost(want)))
        fail(to->line, to->col, "'%s' is %s: only the C program sets the pointer and the length; copy(...) and fill(...) change elements", place_name(to), is_pointer(want) ? "a buffer field" : "an array of buffer fields");
    if (is_buffer(want) && !name) fail(to->line, to->col, "'%s' is an array and cannot be assigned as a whole; copy(...) and fill(...) change its elements", place_name(to));
    if (is_handle(want) && !name) fail(to->line, to->col, "'%s' is a handle, and only the C program sets the handles in a state", place_name(to));
    if (!name && (!owner->writable || (to->member && to->member->fixed))) {
        const Expr *const by = authority(to);
        const char *const note = fixed_note(to);
        if (*note) fail(to->line, to->col, "'%s' cannot be changed%s", place_name(to), note);
        if (is_buffer(by->type))
            fail(to->line, to->col, "'%s' is %s, which cannot be changed; the type of a buffer that can be is mut %s[]", place_name(by), by->type->name, by->type->elem->name);
        if (by->sym->kind == K_REF)
            fail(to->line, to->col, "'%s' names a %s that cannot be changed: the 'ref' goes through something that can only be read", place_name(by), by->type->name);
        fail(to->line, to->col, "'%s' is %s, which cannot be changed; the type of a state that can be is mut %s", place_name(by), by->type->name, by->type->name);
    }
    if (is_state(want)) {
        check_state_copy(s, want);
        return;
    }
    const Type *t = check_as(s->e, want);
    if (t != want)
        fail(s->e->line, s->e->col, "%s'%s' is %s, but this value is %s%s", element ? "an element of " : "", place_name(element ? to->a : to),
             want->name, t->name, convert_hint(want, t));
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

/* "ref" NAME "=" PLACE: a state in a state gets a name until the end of the block. The place is found once, now, and stays the same one:
 * it is in the memory of the root, because no buffer field is on the way, and nothing can give the name another place. */
static void check_ref(Stmt *s) {
    Expr *const e = s->e;
    const Type *t = e->kind == E_INDEX || e->kind == E_FIELD || e->kind == E_VAR || e->kind == E_SLICE ? check_place(e) : check_expr(e);
    if (e->kind == E_VAR && is_state(t)) fail(e->line, e->col, "'%s' has a name already; a 'ref' names a state inside another one, such as m.trk[i]", place_name(e));
    if (!is_state(t)) fail(e->line, e->col, "a 'ref' names a state inside another one, such as m.trk[i], but this is %s", t->name);
    for (const Expr *x = e; x->kind != E_VAR; x = x->a)
        if (x->kind == E_INDEX && is_pointer(x->a->type))
            fail(e->line, e->col, "a 'ref' goes through the fields and arrays of a state, but '%s' is a buffer", place_name(x->a));
    s->sym = define(&s->name, t, K_REF);
    s->sym->place = e;
}

/* A call as a statement: of a function without a result, or of one with a result after "drop". */
static void check_call_stmt(Expr *e, bool drop) {
    int len;
    const char *name = call_name(e, &len);
    if (e->kind == E_CALL && e->fn == B_BYTES) check_open(e); /* says what is wrong */
    if (drop && !call_has_result(e))
        fail(e->line, e->col, "function '%.*s' has no result to drop; write: %.*s(...);", len, name, len, name);
    if (!drop && call_has_result(e))
        fail(e->line, e->col, "function '%.*s' returns %s, and such a call is not a statement; use its result, for example: "
             "let result = %.*s(...); or write: drop %.*s(...);", len, name, (e->callee ? e->callee->ret : check_expr(e))->name, len, name, len, name);
    check_call(e);
    settle(e, NULL);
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
        case S_REF:
            check_ref(s);
            continue;
        default:
            break;
        }
        if (!s->e && s->kind == S_VAR) { /* an array or a state */
            s->sym = define(&s->name, s->type, K_VAR);
            continue;
        }
        if (!s->e) { /* return; */
            flow = RETURNS;
            continue;
        }
        const Type *t = check_as(s->e, s->kind == S_RETURN ? fn->ret : s->type);
        switch (s->kind) {
        case S_LET: case S_VAR:
            if (s->type && s->type != t && !(is_handle(t) && is_alike(s->type, t)))
                fail(s->e->line, s->e->col, "'%.*s' is declared %s but its value is %s%s", (int)s->name.len, s->name.s,
                     s->type->name, t->name, convert_hint(s->type, t));
            if (s->kind == S_VAR && is_record(t))
                fail(s->e->line, s->e->col, "a 'var' cannot hold a record, but this value is %s; use 'let'", t->name);
            if (s->kind == S_VAR && is_handle(t)) fail(s->e->line, s->e->col, "a 'var' cannot hold a handle, but this value is %s; use 'let'", t->name);
            s->sym = define(&s->name, s->type ? s->type : t, s->kind == S_VAR ? K_VAR : K_LET);
            if (s->kind == S_VAR) break; /* any value: a loop can assign it later */
            s->sym->lo = s->e->lo;
            s->sym->hi = s->e->hi;
            s->sym->let = s;
            s->prev = last_let;
            last_let = s;
            break;
        case S_ASSIGN: case S_BREAK: case S_CONTINUE: case S_CALL: case S_DROP: case S_REF: /* done above */
            break;
        case S_FOR:
            check_for(s, t);
            break;
        case S_RETURN:
            if (t != fn->ret)
                fail(s->e->line, s->e->col, "function '%.*s' returns %s, but this value is %s%s", (int)fn->name.len,
                     fn->name.s, fn->ret->name, t->name, convert_hint(fn->ret, t));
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
        if (fn->module == module_at(0) && !fn->external && (!last || last->host || !fn->host)) last = fn;
        fn->lo = fn->host ? INT64_MIN : INT64_MAX; /* a host function can give any Int; of others, no 'return' seen yet */
        fn->hi = fn->host ? INT64_MAX : INT64_MIN;
        scope = NULL;
        for (int i = 0; i < fn->params.count; i++) define(&member(&fn->params, i)->name, member(&fn->params, i)->type, K_PARAM);
        if (!fn->host && !fn->external && check_block(fn->body) != RETURNS) fn->reaches_end = true;
        ranges_closer(fn->body);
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
    ST_CONVERT, ST_SHIFT,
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
    [ST_CONVERT] = { "OK_CONVERT", "float has no Int value" },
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
#define GET_WIDE(suffix, type, value, item) \
    "static int ok_get_" suffix "(const " type " *p, int64_t n, int64_t i, " value " *r) {\n" \
    "    if (i < 0 || i >= n) return OK_INDEX;\n" \
    "    *r = " item ";\n" \
    "    return OK_OK;\n" \
    "}\n"
#define PUT_ANY(suffix, type, value, cast) /* every value fits */ \
    "static int ok_put_" suffix "(" type " *p, int64_t n, int64_t i, " value " v) {\n" \
    "    if (i < 0 || i >= n) return OK_INDEX;\n" \
    "    p[i] = " cast "v;\n" \
    "    return OK_OK;\n" \
    "}\n"
#define CHOOSE(name, type, compare) "static " type " ok_" name "(" type " a, " type " b) { return b " compare " a ? b : a; }\n"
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
    [H_ABS] = { "abs",
        "static int ok_abs(int64_t a, int64_t *r) {\n"
        "    if (a == INT64_MIN) return OK_OVERFLOW;\n"
        "    *r = a < 0 ? -a : a;\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_MAX] = { "max", CHOOSE("max", "int64_t", ">") },
    [H_MAX32] = { "max32", CHOOSE("max32", "int32_t", ">") },
    /* With a NaN no comparison is true, so these four then give a. C's fmin is another function. */
    [H_MIN_F32] = { "min_f32", CHOOSE("min_f32", "float", "<") },
    [H_MIN_F64] = { "min_f64", CHOOSE("min_f64", "double", "<") },
    [H_MAX_F32] = { "max_f32", CHOOSE("max_f32", "float", ">") },
    [H_MAX_F64] = { "max_f64", CHOOSE("max_f64", "double", ">") },
    /* A cast to an integer type is defined in C only if the value fits, so each one comes after a comparison. */
    [H_TO_INT] = { "to_int",
        "/* x without its fraction. 2^63 is the first number that is too large; a NaN fails both tests. */\n"
        "static int ok_to_int(double x, int64_t *r) {\n"
        "    if (!(x >= -0x1p+63 && x < 0x1p+63)) return OK_CONVERT;\n"
        "    *r = (int64_t)x;\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_ROUND_EVEN] = { "round_even",
        "/* The nearest integer, ties to even. From 2^52 on a double has no fraction, so the sum is rounded to one. */\n"
        "static double ok_round_even(double x) {\n"
        "    const double shift = x < 0 ? -0x1p+52 : 0x1p+52;\n"
        "    const double sum = x + shift;\n"
        "    const double r = sum - shift;\n"
        "    return x > -0x1p+52 && x < 0x1p+52 ? r : x;\n"
        "}\n" },
    [H_ROUND_SAT] = { "round_sat",
        "/* The nearest integer in lo..hi, ties to even; lo for a NaN. lo and hi are integers from -2^51 to 2^51, so\n"
        " * the sum is from 2^52 to 2^53, where a double has no fraction. */\n"
        "static double ok_round_sat(double x, double lo, double hi) {\n"
        "    const double a = x > lo ? x : lo;\n"
        "    const double b = a < hi ? a : hi;\n"
        "    const double sum = b + 0x1.8p+52;\n"
        "    return sum - 0x1.8p+52;\n"
        "}\n" },
    [H_F32_BITS] = { "f32_bits",
        "static int32_t ok_f32_bits(float x) {\n"
        "    int32_t r;\n"
        "    _Static_assert(sizeof r == sizeof x, \"OkLang needs a float of 32 bits\");\n"
        "    memcpy(&r, &x, sizeof r);\n"
        "    return r;\n"
        "}\n" },
    [H_F32_FROM_BITS] = { "f32_from_bits",
        "/* The float with the lowest 32 bits of i, which is -2^31 to 2^32 - 1. */\n"
        "static float ok_f32_from_bits(int64_t i) {\n"
        "    const uint32_t bits = (uint32_t)i;\n"
        "    float r;\n"
        "    _Static_assert(sizeof r == sizeof bits, \"OkLang needs a float of 32 bits\");\n"
        "    memcpy(&r, &bits, sizeof r);\n"
        "    return r;\n"
        "}\n" },
    [H_GET_I8] = { "get_i8", GET("i8", "int8_t") },
    [H_GET_U16] = { "get_u16", GET("u16", "uint16_t") },
    [H_GET_U32] = { "get_u32", GET("u32", "uint32_t") },
    [H_GET_I32] = { "get_i32", GET("i32", "int32_t") },
    [H_GET_U64] = { "get_u64", GET_WIDE("u64", "uint64_t", "int64_t", "ok_signed(p[i])") },
    [H_GET_I64] = { "get_i64", GET("i64", "int64_t") },
    [H_GET_F32] = { "get_f32", GET_WIDE("f32", "float", "float", "p[i]") },
    [H_GET_F64] = { "get_f64", GET_WIDE("f64", "double", "double", "p[i]") },
    [H_PUT_I8] = { "put_i8", PUT("i8", "int8_t", "INT8_MIN", "INT8_MAX") },
    [H_PUT_U16] = { "put_u16", PUT("u16", "uint16_t", "0", "UINT16_MAX") },
    [H_PUT_U32] = { "put_u32", PUT("u32", "uint32_t", "0", "UINT32_MAX") },
    [H_PUT_I32] = { "put_i32", PUT("i32", "int32_t", "INT32_MIN", "INT32_MAX") },
    [H_PUT_U64] = { "put_u64", PUT_ANY("u64", "uint64_t", "int64_t", "(uint64_t)") },
    [H_PUT_I64] = { "put_i64", PUT_ANY("i64", "int64_t", "int64_t", "") },
    [H_PUT_F32] = { "put_f32", PUT_ANY("f32", "float", "float", "") },
    [H_PUT_F64] = { "put_f64", PUT_ANY("f64", "double", "double", "") },
    [H_SLICE] = { "slice",
        "/* Whether from..to is a part of a buffer with n elements. */\n"
        "static int ok_slice(int64_t n, int64_t from, int64_t to) { return from < 0 || from > to || to > n ? OK_INDEX : OK_OK; }\n" },
    [H_COPY] = { "copy",
        "/* The buffers can overlap. A pointer to nothing can be NULL, so it is not used. */\n"
        "static int ok_copy(void *to, int64_t n, const void *from, int64_t m, size_t size) {\n"
        "    if (n != m) return OK_INDEX;\n"
        "    if (n > 0) memmove(to, from, (size_t)n * size);\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_TEXT_LEN] = { "text_len",
        "/* The number of elements before the first 0, which must be one of the n. */\n"
        "static int ok_text_len(const uint8_t *p, int64_t n, int64_t *r) {\n"
        "    const uint8_t *const end = n > 0 ? memchr(p, 0, (size_t)n) : NULL;\n"
        "    if (!end) return OK_INDEX;\n"
        "    *r = (int64_t)(end - p);\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_TEXT_IS] = { "text_is",
        "static int ok_text_is(const uint8_t *p, int64_t n, const char *t, bool *r) {\n"
        "    int64_t len = 0;\n"
        "    const int e = ok_text_len(p, n, &len);\n"
        "    if (e != OK_OK) return e;\n"
        "    *r = strlen(t) == (size_t)len && memcmp(p, t, (size_t)len) == 0;\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_COUNTER] = { "counter",
        "/* The index i of a loop, which fits in int32_t. n counts along with it, so both are the same number. From i, GCC makes\n"
        " * vectors of int64_t and narrows them in each pass; Clang does that if it gets n. */\n"
        "static int32_t ok_counter(int64_t i, int32_t n) {\n"
        "#ifdef __clang__\n"
        "    (void)n;\n"
        "    return (int32_t)i;\n"
        "#else\n"
        "    (void)i;\n"
        "    return n;\n"
        "#endif\n"
        "}\n" },
    /* They wrap around first, as ok_add_range does. */
    [H_LEAST] = { "least",
        "/* The larger one of a and the least v for which v + lo is at least from. If there is none: the largest Int. */\n"
        "static int64_t ok_least(int64_t lo, int64_t from, int64_t a) {\n"
        "    const int64_t v = (int64_t)((uint64_t)from - (uint64_t)lo);\n"
        "    if ((lo > 0) != (v < from)) return lo > 0 ? a : INT64_MAX;\n"
        "    return v > a ? v : a;\n"
        "}\n" },
    [H_END] = { "end",
        "/* The smaller one of b and the least v for which v + hi is not below n; so v + hi is below n for each v below that. */\n"
        "static int64_t ok_end(int64_t hi, int64_t n, int64_t b) {\n"
        "    const int64_t v = (int64_t)((uint64_t)n - (uint64_t)hi);\n"
        "    if ((hi > 0) != (v < n)) return hi > 0 ? INT64_MIN : b;\n"
        "    return v < b ? v : b;\n"
        "}\n" },
    [H_EXTENT] = { "extent",
        "/* How many elements a buffer in a state has: none if its pointer is NULL or its length is negative. */\n"
        "static int64_t ok_extent(const void *p, int64_t n) { return p && n > 0 ? n : 0; }\n" },
    /* A size_t is never negative, and may have 32 or 64 bits. Through uint64_t no comparison is always true in C, which would be a warning. */
    [H_FITS_SIZE] = { "fits_size", "static bool ok_fits_size(int64_t v) { return v >= 0 && (uint64_t)(size_t)v == (uint64_t)v; }\n" },
    [H_GET_SIZE] = { "get_size",
        "static int ok_get_size(const size_t *p, int64_t n, int64_t i, int64_t *r) {\n"
        "    if (i < 0 || i >= n) return OK_INDEX;\n"
        "    if ((uint64_t)p[i] > INT64_MAX) return OK_NARROW;\n"
        "    *r = (int64_t)p[i];\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_PUT_SIZE] = { "put_size",
        "static int ok_put_size(size_t *p, int64_t n, int64_t i, int64_t v) {\n"
        "    if (i < 0 || i >= n) return OK_INDEX;\n"
        "    if (!ok_fits_size(v)) return OK_NARROW;\n"
        "    p[i] = (size_t)v;\n"
        "    return OK_OK;\n"
        "}\n" },
    [H_SIZE_EXTENT] = { "size_extent",
        "/* The same for a length that is a size_t. */\n"
        "static int ok_size_extent(const void *p, size_t n, int64_t *r) {\n"
        "    if (p && (uint64_t)n > INT64_MAX) return OK_NARROW;\n"
        "    *r = p ? (int64_t)n : 0;\n"
        "    return OK_OK;\n"
        "}\n" },
};

typedef struct {
    bool helper[NHELPERS];
    bool status[NSTATUSES];
    bool floats, math;  /* F32 or F64; a function of <math.h> */
    bool arrays;        /* an array or a state that a function declares, or a table */
} Used;
static Used used;

/* Marks a helper as used and returns its name. */
static const char *use(Helper h) {
    used.helper[h] = true;
    if (h == H_MUL_RANGE) use(H_MUL);
    if (h == H_CLAMP) used.status[ST_CLAMP] = true;
    if (h == H_SHL || h == H_GET_U64) use(H_SIGNED);
    if (h == H_TEXT_IS) use(H_TEXT_LEN);
    if (h == H_SHR) use(H_SHIFT_DOWN);
    if (h == H_SHL || h == H_SHR) used.status[ST_SHIFT] = true;
    if (h == H_TO_INT) used.status[ST_CONVERT] = true;
    const bool put = h == H_PUT_U8 || h == H_PUT_I16 || (h >= H_PUT_I8 && h <= H_PUT_I32);
    if (h == H_PUT_SIZE) use(H_FITS_SIZE);
    if (put || h == H_GET_SIZE || h == H_PUT_SIZE || h == H_SIZE_EXTENT) used.status[ST_NARROW] = true;
    if (put || h == H_GET_SIZE || h == H_PUT_SIZE || h == H_GET_U8 || h == H_GET_I16 || (h >= H_GET_I8 && h <= H_TEXT_IS)) used.status[ST_INDEX] = true;
    return helpers[h].name;
}

/* What a status means in this program. */
static const char *status_text(int i) {
    if (i == ST_HOST && (nhandles > 0 || nexternal > 0)) return "a function of the C program failed, or there is a NULL where none can be";
    if (i == ST_NARROW && nexternal > 0) return "value does not fit its type in C, or is not the bits of an F32";
    if (i == ST_INDEX && nexternal > 0) return "index or slice out of range, a buffer of another length than it must have, or a text without its 0";
    if (i == ST_NARROW && nstates > 0) return used.helper[H_F32_FROM_BITS] ? "value does not fit the element or field, or is not the bits of an F32" : "value does not fit the element or field";
    if (i == ST_INDEX && (used.helper[H_SLICE] || used.helper[H_COPY] || used.helper[H_TEXT_LEN]))
        return "index or slice out of range, copy of another length, or a text without its 0";
    if (i == ST_INDEX && nstates > 0) return "index out of range";
    if (i == ST_NARROW && used.helper[H_F32_FROM_BITS]) return "value does not fit the buffer element, or is not the bits of an F32";
    return statuses[i].text;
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

/* Puts text between what is written already. */
static void insert(size_t at, const char *s) {
    const size_t len = strlen(s), rest = body.len - at;
    put("%s", s);
    memmove(body.s + at + len, body.s + at, rest);
    memcpy(body.s + at, s, len);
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
    if (e->sym->kind != K_TABLE) return variable(&e->name);
    e->sym->used = used.arrays = true;
    return e->sym->c;
}

/* Whether e is a field of a state, or an element that only a path has: in a state, or itself a state. */
static bool is_path(const Expr *e) {
    if (e->kind == E_FIELD) return is_state(e->a->type);
    return e->kind == E_INDEX && (e->a->kind != E_VAR || e->stored->kind != TK_STORED);
}

/* The length of the buffer that is at a place and is not a buffer field: for these see "paths in C". */
static const char *length(const Expr *e) {
    if (e->type->size > 0) return int_constant(e->type->size);
    return text("ok_n_%.*s", (int)e->name.len, e->name.s);
}

static int fast;        /* writing the fast copy after this preflight */
static bool narrow;     /* and the one for ok_w */
static bool planning;   /* writing a preflight */

/* The range of an Int, and whether an operation cannot trap, here: with "closer ranges" for a loop with a fast copy. */
static int64_t low(const Expr *e) { return fast || planning ? e->low : e->lo; }
static int64_t high(const Expr *e) { return fast || planning ? e->high : e->hi; }
static bool is_safe(const Expr *e) { return e->safe || ((fast || planning) && e->sure); }

/* Values that always fit are computed in int32_t: C compilers vectorize that
 * far better than int64_t. */
static bool is_small(const Expr *e) { return low(e) >= INT32_MIN && high(e) <= INT32_MAX; }

/* The same for the operation e with its operands; the left one of a prefix - is NULL. */
static bool is_small_operation(const Expr *e, const Expr *x, const Expr *y) { return is_safe(e) && is_small(e) && (!x || is_small(x)) && is_small(y); }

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
 * may keep the checks of some of its indexes.
 *
 * ---- conversions in a preflight
 *
 * CPUs have vectors of int32_t that become float or double at once, but often none of int64_t. So where
 * f32 or f64 has an Int that changes in the loop, the preflight also asks whether both ends of its range
 * fit in int32_t, and the fast copy converts from that. + - * in the operand are computed in int32_t if
 * both operands and the result fit, which is then exact. Whether that is so for all of them is another
 * question, ok_w: there can be a fast copy that is narrow and one that is not, where these operations
 * stay in int64_t and only the results are narrowed. What does not change in the loop is no
 * matter of vectors: it is computed as ever. Nor are / % and << here: for them it is not enough that everything fits.
 *
 * Where the index of a loop is such an operand, the narrow copy also has an int32_t that counts along with it: see
 * ok_counter for which compiler uses it. The counter gets as far as the end of the loop, so the start and the
 * end have to fit, and not only the last index. (An index of 32 bits is no way: Clang widens it, and the sum with it.)
 *
 * ---- neighbours
 *
 * card[at] | (card[at + 1] << 8) is one load for a C compiler only if it sees that the two are next to each other. With an
 * index of its own for each it often does not. So where the indexes of some elements of a buffer differ by a
 * constant, the fast copy makes a pointer to the first one, and the others are p[1], p[2], ... C has pointers
 * only into the buffer. That one is: it points to an element of the group, and that this index is valid holds for
 * everything that its names can be in the loop, also in a pass or a branch that does not come to that element.
 *
 * ---- tests in a loop
 *
 * A loop that has no fast copy can contain some that do. Their preflights run in each pass of the loop around them, and next to
 * a short loop that is a lot. Most of it is the same each time, so it goes before the loop around: everything
 * that is computed only from constants, lengths, and names that are defined there and do not change
 * in it. ok_g stands for those tests. Of the other names, one plus such a range is enough for most indexes, as
 * in x[start + i]: then it is solved for that name, also before the loop. ok_a and ok_b become the limits between which
 * all these indexes are valid and no sum on the way to them overflows, and what is left is ok_a <= start < ok_b. The largest
 * Int is never below ok_b, so it is an ok_a for "never". */

/* Elements of a buffer whose indexes are 'rest' and a constant, which is different for some of them. */
typedef struct Group {
    struct Group *older;
    const Sym *buffer;
    const Expr *rest;
    int64_t first;      /* the smallest constant */
    bool several;
} Group;
#define MAX_GROUPS 256  /* that an element is compared with */

/* A name whose value must be in ok_a..ok_b with this number. */
typedef struct { const char *name; int id; } Base;

/* The last limit that says only that a sum fits, and where it is in the text: an index that is this sum says more. */
typedef struct { const char *base, *lo, *hi; size_t start, end; } Limit;

/* The loop around the one that a preflight is for, if it has no fast copy itself. */
typedef struct {
    const Stmt *loop;
    int in;
    Buf before;         /* what goes before it */
    bool listed, few;   /* whether 'assigned' is filled, and has all names */
    Table assigned;
} Enclosing;
static Enclosing *enclosing;
static Buf before;      /* what the current preflight adds to that */

static struct {
    int id;             /* of the current or last preflight; what it proves is marked with it */
    int flag;           /* number of its ok_f and ok_w */
    int proven, open;   /* indexes that it covers and does not cover */
    int valid;          /* indexes that are valid anyway: those of arrays and tables */
    int converted;      /* conversions from int32_t */
    bool wide;          /* it computes ok_w */
    bool nested, files; /* the loop contains another loop, a file operation or a call of the host */
    Table assigned;     /* of Token: each name of a 'var' that the loop assigns */
    struct Group *groups; /* the last one of its elements */
    bool hoist;         /* a part of it can go before the loop around */
    Table bases;        /* of Base: the names with limits */
    Limit sum;
} pre = { .assigned = TABLE(Token), .bases = TABLE(Base) };
static bool checked;    /* writing the copy with all checks: no more preflights */

static Range no_range(void) { return (Range){ .ok = false }; }

static Range constants(int64_t lo, int64_t hi) {
    return (Range){ .ok = true, .fixed = true, .min = lo, .max = hi, .lo = int_constant(lo), .hi = int_constant(hi) };
}

/* What the checker knows about e, if that is a limit on both sides. */
static Range static_range(int64_t lo, int64_t hi) {
    return lo > INT64_MIN && hi < INT64_MAX ? constants(lo, hi) : no_range();
}

/* What is known about e itself. */
static Range known_range(const Expr *e) { return static_range(low(e), high(e)); }

/* Of something that has one value during the whole loop. */
static Range operand_range(const char *operand) { return (Range){ .ok = true, .lo = operand, .hi = operand }; }

/* The same, if it can be the base of a range, or has the value before the loop around already. */
static Range name_operand(const char *operand, bool outer) {
    Range r = operand_range(operand);
    r.outer = outer;
    if (pre.hoist && !outer) r.base = operand, r.lo = r.hi = "INT64_C(0)";
    return r;
}

static bool is_outer(const Range *r) { return pre.hoist && (r->outer || r->fixed); }

/* Writes a line before the loop around. */
FORMAT(1, 2)
static void put_before(const char *fmt, ...) {
    va_list ap;
    add(&before, "%*s", 4 * enclosing->in, "");
    va_start(ap, fmt);
    vadd(&before, fmt, ap);
    va_end(ap);
}

/* The two operands of a new range variable. */
static Range new_range(void) {
    ntmp++;
    return (Range){ .ok = true, .lo = text("ok_l%d", ntmp), .hi = text("ok_h%d", ntmp) };
}

/* The range without a base. */
static Range plain(const Range *a, int in) {
    if (!a->base) return *a;
    if (strcmp(a->lo, "INT64_C(0)") == 0 && strcmp(a->hi, "INT64_C(0)") == 0) return operand_range(a->base);
    const Range r = new_range();
    put_at(in, "int64_t %s = 0, %s = 0;\n", r.lo, r.hi);
    put_at(in, "ok_f%d &= ok_%s(%s, %s, %s, %s, &%s, &%s) == OK_OK;\n", pre.flag, use(H_ADD_RANGE), a->base, a->base, a->lo, a->hi, r.lo, r.hi);
    return r;
}

/* Asks that a range with a base is in from..n - 1. For a sum these are the ends of Int, and the largest one is left out. */
static void put_limit(const Range *r, const char *from, const char *n) {
    int i = 0;
    while (i < pre.bases.count && strcmp(((Base *)entry(&pre.bases, i))->name, r->base) != 0) i++;
    if (i == pre.bases.count) {
        *(Base *)new_entry(&pre.bases) = (Base){ r->base, ++ntmp };
        pre.bases.count++;
        put_before("int64_t ok_a%d = INT64_MIN, ok_b%d = INT64_MAX;\n", ntmp, ntmp);
    }
    const int id = ((Base *)entry(&pre.bases, i))->id;
    const Limit *last = &pre.sum;
    if (last->base && last->end == before.len && !strcmp(last->base, r->base) && !strcmp(last->lo, r->lo) && !strcmp(last->hi, r->hi)) before.len = last->start;
    const size_t at = before.len;
    put_before("ok_a%d = ok_%s(%s, %s, ok_a%d);\n", id, use(H_LEAST), r->lo, from, id);
    put_before("ok_b%d = ok_%s(%s, %s, ok_b%d);\n", id, use(H_END), r->hi, n, id);
    pre.sum = (Limit){ strcmp(from, "INT64_MIN") == 0 ? r->base : NULL, r->lo, r->hi, at, before.len };
}

static Range combine(Helper h, const Range *with, const Range *other, int in) {
    if (is_outer(with) && is_outer(other)) {
        Range r = new_range();
        r.outer = true;
        put_before("int64_t %s = 0, %s = 0;\n", r.lo, r.hi);
        put_before("ok_g%d &= ok_%s(%s, %s, %s, %s, &%s, &%s) == OK_OK;\n", pre.flag, use(h), with->lo, with->hi, other->lo, other->hi, r.lo, r.hi);
        return r;
    }
    const bool left = with->base && is_outer(other);
    if ((left && (h == H_ADD_RANGE || h == H_SUB_RANGE)) || (h == H_ADD_RANGE && other->base && is_outer(with))) {
        Range part = left ? *with : *other;
        const Range *const more = left ? other : with;
        const char *const base = part.base;
        part.base = NULL;
        part.outer = true;
        if (h == H_ADD_RANGE && strcmp(part.lo, "INT64_C(0)") == 0 && strcmp(part.hi, "INT64_C(0)") == 0) part = *more;
        else part = combine(h, &part, more, in);
        part.fixed = part.outer = false;
        part.base = base;
        put_limit(&part, "INT64_MIN", "INT64_MAX");
        return part;
    }
    const Range x = plain(with, in), y = plain(other, in), *const a = &x, *const b = &y;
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

/* Where 'name' is in a table of names; its count if it is not there. */
static int find_name(const Table *names, const Token *name) {
    int i = 0;
    while (i < names->count && !same_name(entry(names, i), name)) i++;
    return i;
}

/* Whether it is a 'var', and among these names, which a loop assigns. */
static bool is_assigned(const Table *names, const Sym *sym) { return sym->kind == K_VAR && find_name(names, &sym->name) < names->count; }

/* Whether a name has one value from before the loop around until its end. */
static bool is_outside(const Sym *sym) {
    if (!pre.hoist) return false;
    const Stmt *loop = enclosing->loop;
    const bool earlier = sym->name.line < loop->line || (sym->name.line == loop->line && sym->name.col < loop->col);
    return earlier && !is_assigned(&enclosing->assigned, sym);
}

/* A field of a record never changes, so its value is known unless the loop makes the record. */
static Range field_range(const Expr *e) {
    return root(e)->sym->loop == pre.id ? no_range() : name_operand(place(e), is_outside(root(e)->sym));
}

static Range name_range(const Expr *e) {
    if (e->sym->loop == pre.id) return e->sym->range;
    if (is_constant(e)) return constants(e->lo, e->hi);
    if (is_assigned(&pre.assigned, e->sym)) return no_range();
    return name_operand(place(e), is_outside(e->sym));
}

/* Whether the range r of e starts below min, or most likely will: the checker
 * may know a constant that e starts at. */
static bool starts_below(const Expr *e, const Range *r, int min) {
    return r->fixed ? r->min < min : e->lo >= INT32_MIN && e->lo < min;
}

/* Whether an index with this range is certainly too large for the buffer, or most likely: an element of a
 * U32[] can be larger than any buffer is long. In a v0.7 program this decided nothing, and must not now. */
static bool ends_above(const Type *buffer, const Range *r) {
    return r->fixed && typed_buffers && r->max >= (buffer->size > 0 ? buffer->size : INT32_MAX);
}

/* Tests that the index of the element e, with range i, is valid, and marks e if so.
 * That may not be possible, or not worth trying. */
static void prove_index(Expr *e, const Range *i, int in) {
    const bool itself = typed_buffers && i->ok && !i->fixed && !i->base && strcmp(i->hi, length(e->a)) == 0; /* n < n; C compilers warn about that */
    if (!i->ok || itself || starts_below(e->b, i, 0) || ends_above(e->a->type, i)) {
        pre.open++;
        return;
    }
    pre.proven++;
    e->proven = pre.id;
    if (i->base) {
        put_limit(i, "INT64_C(0)", length(e->a));
        return;
    }
    const char *const least = !i->fixed && strcmp(i->lo, "INT64_C(0)") != 0 ? text("%s >= 0 && ", i->lo) : "";
    if (is_outer(i)) put_before("ok_g%d &= %s%s < %s;\n", pre.flag, least, i->hi, length(e->a));
    else put_at(in, "ok_f%d &= %s%s < %s;\n", pre.flag, least, i->hi, length(e->a));
}

/* Whether two indexes are the same expression, of names, fields of records, numbers and operators. A field of a state
 * can have another value each time. */
static bool is_same(const Expr *a, const Expr *b) {
    if (a->kind != b->kind || a->op != b->op) return false;
    if (a->kind == E_VAR) return a->sym == b->sym;
    if (a->kind == E_INT) return a->ival == b->ival;
    if (a->kind == E_FIELD) return is_record(a->a->type) && same_name(&a->name, &b->name) && is_same(a->a, b->a);
    return (a->kind == E_NEG || (a->kind == E_BIN && is_same(a->b, b->b))) && is_same(a->a, b->a);
}

/* Whether e is a number, not too large to add some. */
static bool is_literal(const Expr *e, int64_t *v) {
    if (e->kind != E_INT && !(e->kind == E_NEG && e->a->kind == E_INT)) return false;
    *v = e->lo;
    return is_constant(e) && e->lo >= INT32_MIN && e->lo <= INT32_MAX;
}

/* Puts the element e, whose index is valid in the fast copy, into a group. In v0.7 there were none, and there are none in a path. */
static void group_element(Expr *e) {
    int64_t offset = 0, v;
    Expr *rest = e->b;
    if ((!typed_buffers && !bit_operators) || is_path(e)) return;
    for (; rest->kind == E_BIN && (rest->op == T_PLUS || rest->op == T_MINUS); ) {
        if (is_literal(rest->b, &v)) offset += rest->op == T_PLUS ? v : -v, rest = rest->a;
        else if (rest->op == T_PLUS && is_literal(rest->a, &v)) offset += v, rest = rest->b;
        else break;
    }
    if (is_constant(rest)) return;
    Group *g = pre.groups;
    for (int i = 0; g && (g->buffer != e->a->sym || !is_same(g->rest, rest)); i++) g = i < MAX_GROUPS ? g->older : NULL;
    if (!g) {
        g = alloc(sizeof *g);
        *g = (Group){ .older = pre.groups, .buffer = e->a->sym, .rest = rest, .first = offset };
        pre.groups = g;
    }
    g->several |= offset != g->first;
    g->first = min64(g->first, offset);
    e->grouped = pre.id;
    e->group = g;
    e->rest = rest;
    e->offset = offset;
}

static Range preflight_expr(Expr *e, bool wanted, int in);

/* Whether the value of e can be another one in the next pass. */
static bool varies(const Expr *e) {
    if (!e) return false;
    if (is_path(e)) return true;
    if (e->kind == E_VAR) return e->sym->loop == pre.id || is_assigned(&pre.assigned, e->sym);
    if (e->kind == E_INDEX || e->kind == E_FN_CALL) return true;
    for (int i = 0; i < e->nargs; i++)
        if (varies(e->args[i])) return true;
    return varies(e->a) || varies(e->b) || varies(e->c);
}

/* Whether all of the range can fit in int32_t. What is not known here is tested: see put_fits. */
static bool may_fit(const Range *r) { return r->ok && !(r->fixed && (r->min < INT32_MIN || r->max > INT32_MAX)); }

/* The flag f (ok_f) or w (ok_w) also says that the range fits in int32_t. */
static void put_fits(char flag, const Range *range, int in) {
    if (range->fixed) return;
    const Range fits = plain(range, in), *const r = &fits;
    if (flag == 'w') pre.wide = true;
    put_at(in, "ok_%c%d &= ", flag, pre.flag);
    if (strcmp(r->lo, "INT64_C(0)") != 0) put("%s >= INT32_MIN && ", r->lo);
    put("%s <= INT32_MAX;\n", r->hi);
}

/* What the range of an operation e with these ranges of its operands is; marks e if it then cannot trap. */
static Range operation_range(Expr *e, Helper h, const Range *a, const Range *b, int in) {
    if (!a->ok || !b->ok || (a->fixed && b->fixed)) return known_range(e);
    if ((h == H_DIV_RANGE || h == H_MOD_RANGE) && starts_below(e->b, b, 1)) return known_range(e);
    e->proven = pre.id;
    return combine(h, a, b, in);
}

/* The range of an Int that f32 or f64 converts, or of a part of it. Marks the operations that the narrow
 * copy computes in int32_t. Their operands are tested here, and the result by who uses it: the operation
 * above, which else takes the mark away, or the conversion. */
static Range preflight_operand(Expr *e, int in) {
    const bool minus = e->kind == E_NEG;
    if (!varies(e) || !(minus || (e->kind == E_BIN && (e->op == T_PLUS || e->op == T_MINUS || e->op == T_STAR)))) return preflight_expr(e, true, in);
    Expr *const x = minus ? NULL : e->a, *const y = minus ? e->a : e->b;
    const Range a = x ? preflight_operand(x, in) : constants(0, 0), b = preflight_operand(y, in);
    const Range r = operation_range(e, e->op == T_PLUS ? H_ADD_RANGE : e->op == T_STAR ? H_MUL_RANGE : H_SUB_RANGE, &a, &b, in);
    if (!may_fit(&a) || !may_fit(&b) || !may_fit(&r) || !(is_safe(e) || e->proven == pre.id)) {
        if (x) x->narrow = 0;
        y->narrow = 0;
        return r;
    }
    put_fits('w', &a, in);
    put_fits('w', &b, in);
    e->narrow = pre.id;
    return r;
}

/* Marks the loops whose index is an operand of what the narrow copy computes in int32_t. */
static void mark_counters(const Expr *e) {
    if (e->kind == E_VAR && e->sym->kind == K_INDEX && e->sym->loop == pre.id) e->sym->narrow = pre.id;
    const bool minus = e->kind == E_NEG;
    if (!minus && !(e->kind == E_BIN && (e->op == T_PLUS || e->op == T_MINUS || e->op == T_STAR))) return;
    if (e->narrow != pre.id && !is_small_operation(e, minus ? NULL : e->a, minus ? e->a : e->b)) return;
    mark_counters(e->a);
    if (!minus) mark_counters(e->b);
}

/* f32(x) or f64(x) of an Int. */
static void preflight_conversion(Expr *e, int in) {
    Expr *x = e->args[0];
    if (is_small(x)) {
        if (x->lo < INT32_MIN || x->hi > INT32_MAX) pre.converted++; /* only the fast copy knows that */
        preflight_expr(x, false, in);
        mark_counters(x);
        return;
    }
    const Range r = varies(x) ? preflight_operand(x, in) : preflight_expr(x, true, in);
    if (!may_fit(&r) || !varies(x)) return;
    put_fits('f', &r, in);
    mark_counters(x);
    e->proven = pre.id;
    pre.converted++;
}

static bool has_step(const Stmt *s) { return s->e3 && !(s->e3->kind == E_INT && s->e3->ival == 1); }

/* Asks whether the narrow copy can count from start to end in int32_t, if it wants to: the ranges of both must fit,
 * also in a loop inside another one that does not run each time. */
static void preflight_counter(Stmt *s, const Range *start, const Range *end, int in) {
    if (s->sym->narrow != pre.id || has_step(s) || !may_fit(start) || !may_fit(end)) return;
    put_fits(pre.wide ? 'w' : 'f', start, in);
    put_fits(pre.wide ? 'w' : 'f', end, in);
    s->counted = pre.id;
}

/* Covers the indexes in e. If wanted, also computes the range of e itself, and
 * marks the operations in it that then cannot trap. */
static Range preflight_expr(Expr *e, bool wanted, int in) {
    Range a, b, c;
    Helper h;
    switch (e->kind) {
    case E_INT:
        return constants(e->ival, e->ival);
    case E_TEXT: case E_BOOL: case E_FLOAT:
        return no_range();
    case E_VAR:
        return wanted ? name_range(e) : no_range();
    case E_INDEX:
        if (is_path(e)) preflight_expr(e->a, false, in);
        a = preflight_expr(e->b, true, in);
        if (e->safe) pre.valid++;
        else if (is_buffer_field(e->a)) pre.open++; /* its length is read again each time; see "buffer fields" */
        else prove_index(e, &a, in);
        if (e->safe || e->proven == pre.id) group_element(e);
        return e->type == &ty_int ? known_range(e) : no_range();
    case E_SLICE: /* its check stays; next to the call that gets the slice it does not matter */
        preflight_expr(e->a, false, in);
        preflight_expr(e->b, false, in);
        preflight_expr(e->c, false, in);
        return no_range();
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
        if (e->fn == B_LEN && is_constant(e)) {
            preflight_expr(e->args[0], false, in); /* a path can have indexes */
            return constants(e->lo, e->hi);
        }
        if (e->fn == B_LEN && e->args[0]->kind == E_VAR) return name_operand(length(e->args[0]), pre.hoist);
        if (e->fn == B_LEN) {
            preflight_expr(e->args[0], false, in);
            return no_range();
        }
        if (e->fn == B_READ_AT || e->fn == B_WRITE_AT || e->fn == B_SYNC) {
            pre.files = true;
            return no_range();
        }
        if ((e->fn == B_F32 || e->fn == B_F64) && e->args[0]->type == &ty_int) {
            preflight_conversion(e, in);
            return no_range();
        }
        if (e->fn == B_ABS && e->type == &ty_int) { /* max(x, 0 - x, 0) */
            const Range zero = constants(0, 0);
            a = preflight_expr(e->args[0], wanted, in);
            if (!wanted || !a.ok || a.fixed) return wanted ? known_range(e) : no_range();
            e->proven = pre.id;
            b = combine(H_SUB_RANGE, &zero, &a, in);
            a = combine(H_MAX_RANGE, &a, &b, in);
            return combine(H_MAX_RANGE, &a, &zero, in);
        }
        if (e->fn >= B_NEW && !(e->fn == B_MAX && e->type == &ty_int)) { /* the same as for the bit operators below */
            for (int i = 0; i < e->nargs; i++) preflight_expr(e->args[i], false, in);
            return wanted ? known_range(e) : no_range();
        }
        a = preflight_expr(e->args[0], wanted, in);
        b = preflight_expr(e->args[1], wanted, in);
        h = e->fn == B_MAX ? H_MAX_RANGE : H_MIN_RANGE;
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
            return wanted ? known_range(e) : no_range();
        }
        break;
    case E_FIELD: /* one of a state can change in each pass, also by a store to something else: so there is only what the checker knows */
        if (!is_path(e)) return wanted ? field_range(e) : no_range();
        preflight_expr(e->a, false, in);
        return wanted && e->type == &ty_int ? known_range(e) : no_range();
    case E_RECORD:
    case E_FN_CALL: /* the indexes in the arguments are the caller's */
        if (e->kind == E_FN_CALL && e->callee->host) { /* like a file operation: index checks do not matter next to it */
            pre.files = true;
            return no_range();
        }
        for (int i = 0; i < e->nargs; i++) preflight_expr(e->args[i], false, in);
        return wanted ? known_range(e) : no_range();
    default: /* E_BIN */
        if (is_bits(e->op)) { /* the checker may know a range of the result; the operands can be anything, and can trap */
            preflight_expr(e->a, false, in);
            preflight_expr(e->b, false, in);
            return wanted ? known_range(e) : no_range();
        }
        if (!is_arith(e->op)) wanted = false;
        a = preflight_expr(e->a, wanted, in);
        b = preflight_expr(e->b, wanted, in);
        h = e->op == T_PLUS ? H_ADD_RANGE : e->op == T_MINUS ? H_SUB_RANGE : e->op == T_STAR ? H_MUL_RANGE
          : e->op == T_SLASH ? H_DIV_RANGE : H_MOD_RANGE;
    }
    if (!wanted || e->type != &ty_int) return no_range();
    return operation_range(e, h, &a, &b, in);
}

static void preflight_block(Stmt *s, int in);

/* A loop inside the one that the preflight is for. */
static void preflight_inner(Stmt *s, int in) {
    Range a = preflight_expr(s->e, true, in), b = preflight_expr(s->e2, true, in), c = no_range(), i;
    if (s->e3) c = preflight_expr(s->e3, true, in);
    pre.nested = true;
    if (s->never) return;
    if (!a.ok || !b.ok || (a.fixed && b.fixed && (!s->e3 || c.fixed))) {
        i = static_range(s->sym->low, s->sym->high);
    } else {
        const bool outer = is_outer(&a) && is_outer(&b) && (!s->e3 || is_outer(&c));
        a = plain(&a, in);
        b = plain(&b, in);
        c = plain(&c, in);
        i = new_range();
        const char *const last = c.ok ? text("ok_%s(%s, %s, %s, %s, %s, %s, &%s)", use(H_LAST), a.lo, a.hi, b.lo, b.hi, c.lo, c.hi, i.hi)
                                      : text("ok_%s(%s, INT64_C(1), &%s)", use(H_SUB), b.hi, i.hi);
        if (outer) {
            put_before("int64_t %s = 0;\n", i.hi);
            put_before("ok_g%d &= %s == OK_OK;\n", pre.flag, last);
        } else {
            put_at(in, "int64_t %s = 0;\n", i.hi);
            put_at(in, "ok_f%d &= %s == OK_OK;\n", pre.flag, last);
        }
        i.lo = a.lo;
        i.outer = outer;
    }
    define_range(s->sym, i);
    preflight_block(s->then_body, in);
    preflight_counter(s, &a, &b, in);
}

static void preflight_block(Stmt *s, int in) {
    for (; s && !pre.files; s = s->next) {
        switch (s->kind) {
        case S_LET:
            define_range(s->sym, preflight_expr(s->e, s->indexes && s->e->type == &ty_int, in));
            break;
        case S_VAR:
            if (s->e) preflight_expr(s->e, false, in);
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
        case S_RETURN: case S_CALL: case S_DROP: case S_REF:
            if (s->e) preflight_expr(s->e, false, in);
            break;
        case S_BREAK: case S_CONTINUE: /* the ranges cover all passes, also those that do not run */
            break;
        }
    }
}

/* Lists the names assigned in s in a table; false if there are too many. The table could take
 * more, but the limit decides which C comes out, so it is the one of v0.7. */
static bool find_assigned(const Stmt *s, Table *names) {
    for (; s; s = s->next) {
        if (!find_assigned(s->then_body, names) || !find_assigned(s->else_body, names)) return false;
        if (s->kind != S_ASSIGN || s->target->kind != E_VAR) continue;
        const int i = find_name(names, &s->target->name);
        if (i == MAX_ASSIGNED) return false;
        if (i < names->count) continue;
        *(Token *)new_entry(names) = s->target->name;
        names->count++;
    }
    return true;
}

/* Whether parts of a preflight can go before the loop around. In v0.7 none did. */
static bool can_hoist(void) {
    if (OKLANG_PREFLIGHT < 2 || !enclosing || (!typed_buffers && !bit_operators)) return false;
    if (!enclosing->listed) enclosing->few = find_assigned(enclosing->loop->then_body, &enclosing->assigned);
    enclosing->listed = true;
    return enclosing->few;
}

/* The start or the end of a loop, in C, if it is known before the loop around; else NULL. */
static const char *outer_bound(const Expr *e) {
    if (!pre.hoist) return NULL;
    if (e->kind == E_INT) return int_constant(e->ival);
    if (e->kind == E_VAR && is_outside(e->sym)) return place(e);
    if (e->kind == E_CALL && e->fn == B_LEN && e->args[0]->type->size > 0 && e->args[0]->kind == E_FIELD && e->args[0]->a->kind == E_VAR) return int_constant(e->lo);
    return e->kind == E_CALL && e->fn == B_LEN && e->args[0]->kind == E_VAR ? length(e->args[0]) : NULL;
}

/* Such a bound as an int64_t. The name of an int32_t gets a temporary, whose declaration goes to the end of 'wide': "end - 1" must
 * not be computed in 32 bits, and C compilers warn if an int32_t is compared with a constant beyond it. They also warn about
 * x < x, so in a loop from x to x the end is the same operand ('again') and gets one too. */
static const char *wide_bound(const Expr *e, const char *bound, const char **wide, bool again) {
    if (!again && (e->kind != E_VAR || !e->sym->small)) return bound;
    const char *const t = new_temp();
    *wide = text("%s%*sconst int64_t %s = %s;\n", *wide, 4 * enclosing->in, "", t, bound);
    return t;
}

/* The operands of a loop. Without a step, count and step are NULL. */
typedef struct {
    const char *start, *end, *step;
    const char *count;  /* how many passes */
    const char *counter; /* the int32_t that counts along in the narrow copy, if it is declared already */
} Loop;

/* Writes the preflight of loop s, unless a fast copy is not worth it: then it
 * writes nothing and returns false. */
static bool try_preflight(Stmt *s, const Loop *l, int in) {
    if (s->never || (uint64_t)s->hi - (uint64_t)s->lo < 8) return false; /* a few passes at most */
    pre.proven = pre.open = pre.valid = pre.converted = pre.assigned.count = 0;
    pre.nested = pre.files = pre.wide = false;
    pre.groups = NULL;
    pre.hoist = can_hoist();
    pre.bases.count = 0;
    pre.sum.base = NULL;
    before.len = 0;
    if (!find_assigned(s->then_body, &pre.assigned)) return false;
    const size_t old_len = body.len;
    const int old_tmp = ntmp;
    const Used old_used = used;
    Operand *const mark = operands;
    Range index = new_range();
    pre.id++;
    pre.flag = ntmp;
    const char *start = outer_bound(s->e), *end = outer_bound(s->e2), *wide_bounds = "";
    const bool outer = start && end && !l->count;
    if (outer) {
        start = wide_bound(s->e, start, &wide_bounds, false);
        end = wide_bound(s->e2, end, &wide_bounds, strcmp(start, end) == 0);
    }
    put_at(in, "if (ok_f%d) {\n", pre.flag);
    if (is_constant(s->e) && is_constant(s->e2) && (!s->e3 || is_constant(s->e3))) {
        index = constants(s->lo, s->hi);
    } else if (outer) {
        put_before("const int64_t %s = ok_g%d ? %s - 1 : 0;\n", index.hi, pre.flag, end);
        put_before("(void)%s;\n", index.hi);
        index.lo = start;
        index.outer = true;
    } else {
        if (l->count) put_at(in + 1, "const int64_t %s = (int64_t)((uint64_t)%s + (%s - 1) * (uint64_t)%s);\n", index.hi, l->start, l->count, l->step);
        else put_at(in + 1, "const int64_t %s = %s - 1;\n", index.hi, l->end);
        put_at(in + 1, "(void)%s;\n", index.hi);
        index.lo = l->start;
    }
    define_range(s->sym, index);
    preflight_block(s->then_body, in + 1);
    const Range from = is_small(s->e) ? constants(low(s->e), high(s->e)) : operand_range(l->start);
    const Range to = is_small(s->e2) ? constants(low(s->e2), high(s->e2)) : operand_range(l->end);
    preflight_counter(s, &from, &to, in + 1);
    for (int i = 0; i < pre.bases.count; i++) {
        const Base *v = entry(&pre.bases, i);
        put_at(in + 1, "ok_f%d &= %s >= ok_a%d && %s < ok_b%d;\n", pre.flag, v->name, v->id, v->name, v->id);
    }
    put_at(in, "}\n");
    if ((pre.proven > 0 || (pre.valid > 0 && pre.converted > 0)) && !pre.files && !(pre.nested && pre.open > 0)) {
        const bool guarded = before.len > 0; /* there is an ok_g if and only if something is computed with it */
        const char *test = guarded && outer ? text("ok_g%d", pre.flag) : text("%s < %s", l->start, l->end);
        if (guarded && !outer) test = text("ok_g%d && %s", pre.flag, test);
        const char *const wide = pre.wide ? text("%*sbool ok_w%d = true; /* and whether all operands of f32 and f64 fit in int32_t */\n", 4 * in, "", pre.flag) : "";
        insert(old_len, text("%*sbool ok_f%d = %s; /* whether no index in this loop can be out of range */\n%s", 4 * in, "", pre.flag, test, wide));
        if (!guarded) return true;
        test = outer ? text("%s < %s", start, end) : "true";
        const char *const first = text("%*sbool ok_g%d = %s; /* the part of ok_f%d that is the same in each pass */\n", 4 * enclosing->in, "", pre.flag, test, pre.flag);
        add(&enclosing->before, "%s%s%.*s", wide_bounds, first, (int)before.len, before.s);
        return true;
    }
    body.len = old_len;
    ntmp = old_tmp;
    used = old_used;
    release(mark);
    return false;
}

static bool preflight(Stmt *s, const Loop *l, int in) {
    planning = true;
    const bool worth = try_preflight(s, l, in);
    planning = false;
    return worth;
}

/* ---------- statements and expressions ---------- */

static const char *gen_expr(const Expr *e, int in);
static bool is_valid_index(const Expr *e);

/* An int64_t operand for an int32_t one. */
static const char *widen(const char *operand, int in) {
    const char *t = new_temp();
    put_at(in, "const int64_t %s = %s;\n", t, operand);
    return t;
}

/* ---- paths in C
 *
 * A path is one C member access: ok_p_m->f_track[ok_v_i].f_gain. Before it, all indexes in it are computed, from left to
 * right, and then tested, again from left to right. (Between the two there may be more to compute: the value of
 * an assignment, the ends of a slice.) So neither a value nor an address is formed with an index that is not valid.
 *
 * At an index of a buffer field, the pointer and the length go to temporaries, once all that is before them has been tested. The index is
 * tested against that length, and the path goes on from that pointer:
 *     float *const ok_t1 = ok_p_m->f_out[ok_v_b];
 *     const int64_t ok_t2 = ok_extent(ok_t1, ok_p_m->f_frames);
 *     if (ok_v_i < 0 || ok_v_i >= ok_t2) return OK_INDEX;
 *     const float ok_t3 = ok_t1[ok_v_i];
 * These temporaries are for this one access or argument, and are never used again. */
typedef struct { const char *index[MAX_STEPS]; int n; } Steps;

/* The C of a place, and of the struct in which the last field of it is, up to the name of a field: "ok_p_m->" */
typedef struct { const char *c, *owner; } Where;

/* What an argument for a buffer is; see "views". */
typedef struct { const char *p, *n; } View;

static void gen_steps(const Expr *e, Steps *s, int in) {
    if (e->kind == E_VAR) return;
    gen_steps(e->a, s, in);
    if (e->kind == E_INDEX) s->index[s->n++] = gen_expr(e->b, in);
}

/* The name that a field of a state has in C. */
static const char *field_name(const Record *r, const Token *name) { return text("%s%.*s", r->tag ? "" : "f_", (int)name->len, name->s); }

/* The C name of a pointer to a state, if e is the name of a parameter or a 'ref'; else NULL. */
static const char *state_pointer(const Expr *e) {
    if (e->kind != E_VAR || !is_state(e->type) || (e->sym->kind != K_PARAM && e->sym->kind != K_REF)) return NULL;
    return text(e->sym->kind == K_REF ? "ok_v_%.*s" : "ok_p_%.*s", (int)e->name.len, e->name.s);
}

/* What a pointer to the elements of a buffer is inside a function, and a cast to that from what it is in C, if one is needed. */
static const char *pointer_type(const Type *buffer) { return !is_byte(buffer->elem) ? buffer->c : buffer->writable ? "uint8_t *" : "const uint8_t *"; }
static const char *pointer_cast(const Type *buffer) { return !is_byte(buffer->elem) ? "" : buffer->writable ? "(uint8_t *)" : "(const uint8_t *)"; }

/* The pointer and the length that are in a buffer field now. */
static View load_buffer(const Expr *field, const Where *at, int in) {
    const char *const p = new_temp(), *const n = new_temp(), *const c = field->member->c_length;
    const Type *const length = field->member->length_type;
    put_at(in, "%sconst %s = %s%s;\n", pointer_type(field->type), p, pointer_cast(field->type), at->c);
    if (length == &ty_size) {
        put_at(in, "int64_t %s;\n", n);
        put_checked(in, "ok_%s(%s, %s%s, &%s)", use(H_SIZE_EXTENT), p, at->owner, c, n);
    } else {
        put_at(in, "const int64_t %s = ok_%s(%s, %s%s);\n", n, use(H_EXTENT), p, length ? at->owner : "", c);
    }
    return (View){ p, n };
}

/* Tests the indexes in e, from the root on, and gives the place in C. *n counts the indexes. */
static Where put_steps(const Expr *e, const Steps *s, int *n, int in) {
    if (e->kind == E_VAR) return (Where){ state_pointer(e) ? text("(*%s)", state_pointer(e)) : place(e), NULL };
    const Where a = put_steps(e->a, s, n, in);
    if (e->kind == E_FIELD) {
        const char *const owner = state_pointer(e->a) ? text("%s->", state_pointer(e->a)) : text("%s.", a.c);
        return (Where){ text("%s%s", owner, field_name(e->a->type->record, &e->name)), owner };
    }
    const char *const index = s->index[(*n)++];
    const View v = is_buffer_field(e->a) ? load_buffer(e->a, &a, in) : (View){ a.c, length(e->a) };
    if (!is_valid_index(e)) put_trap(ST_INDEX, in, "%s < 0 || %s >= %s", index, index, v.n);
    return (Where){ text("%s[%s]", v.p, index), a.owner };
}

/* All of it, for a place that is read, or that is an argument. */
static Where gen_place(const Expr *e, int in) {
    Steps s = { .n = 0 };
    int n = 0;
    gen_steps(e, &s, in);
    return put_steps(e, &s, &n, in);
}

/* The address of a state at a place, which is this in C. */
static const char *pointer_to(const Expr *e, const char *where) { return state_pointer(e) ? state_pointer(e) : text("&%s", where); }

/* Stops if a handle is NULL that must not be. */
static void put_null_test(const char *handle, int in) { put_trap(ST_HOST, in, "%s == NULL", handle); }

/* What C gives, a place in memory or the call of a function, in a temporary. 'stored' is its type there, and 'type' that of the value. */
static const char *take(const Type *stored, const Type *type, const char *where, int in) {
    const char *t = new_temp();
    if (is_handle(stored) || stored == &ty_text) { /* the pointer is const, and not what it points to */
        put_at(in, "%sconst %s = %s;\n", stored->c, t, where);
        if (!stored->nullable) put_null_test(t, in);
        return t;
    }
    if (stored == &ty_char) where = text("(uint8_t)%s", where);
    if (stored == &ty_size) { /* the only number that can be there and is no Int */
        const char *const size = new_temp();
        put_at(in, "const uint64_t %s = %s;\n", size, where);
        put_trap(ST_NARROW, in, "%s > INT64_MAX", size);
        where = text("(int64_t)%s", size);
    }
    if (is_u64(stored)) put_at(in, "const int64_t %s = ok_%s(%s);\n", t, use(H_SIGNED), where);
    else put_at(in, "const %s%s = %s;\n", type != &ty_int ? type->c : is_wide(stored) ? "int64_t " : "int32_t ", t, where);
    return t;
}

/* The number, the Bool or the handle at a place in memory now. A later store or call does not change what was read. */
static const char *load(const Expr *e, const char *where, int in) { return take(e->stored, e->type, where, in); }

/* ---- views
 *
 * What an argument for a buffer is in C: a pointer and a length in elements. The ends of a slice are
 * computed and checked before the next argument, and the pointer comes after the check.
 * An empty buffer can be NULL, and C has no NULL + 0; but then a valid slice of it starts at 0.
 * Without 'pointer', for len, there is only the length, and it is an int64_t: the checker knows no range of it, so nobody
 * who compares it expects the int32_t that the end of a slice can be. (That of a buffer field is an int64_t too. It has a range, that of the
 * field with the length; an int64_t is never too narrow.)
 *
 * The pointer of a Char[] or a Void[] is a uint8_t * from here on, wherever it comes from. C has the other types in the signature of a
 * function, whose first lines convert it, and in structs. */
static View gen_view(const Expr *e, bool pointer, int in) {
    if (e->kind == E_CALL) { /* bytes(t) */
        const char *t = gen_expr(e->args[0], in), *n = new_temp();
        put_at(in, "const int64_t %s = (int64_t)strlen(%s);\n", n, t);
        return (View){ text("(const uint8_t *)%s", t), n };
    }
    const Expr *const whole = e->kind == E_SLICE ? e->a : e;
    Steps s = { .n = 0 };
    gen_steps(whole, &s, in);
    const char *from = whole == e ? NULL : gen_expr(e->b, in), *to = whole == e ? NULL : gen_expr(e->c, in);
    int n_steps = 0;
    const Where at = pointer || whole->kind != E_VAR ? put_steps(whole, &s, &n_steps, in) : (Where){ NULL, NULL };
    const View all = is_buffer_field(whole) ? load_buffer(whole, &at, in) : (View){ pointer ? at.c : NULL, length(whole) };
    const bool in_state = pointer && whole->kind != E_VAR && !is_buffer_field(whole);
    const char *const p = in_state && is_byte(whole->type->elem) ? text("(%s%s)", pointer_cast(whole->type), all.p) : all.p;
    for (int i = 0; i < n_steps && !pointer; i++) put_at(in, "(void)%s;\n", s.index[i]); /* nobody needs one that is not tested */
    if (whole == e) return (View){ p, all.n };
    put_checked(in, "ok_%s(%s, %s, %s)", use(H_SLICE), all.n, from, to);
    /* An operand must not look like an int32_t, nor like a constant that does not fit one: see the comparisons in gen_expr. */
    if (is_constant(e->b) && e->b->lo == 0) return (View){ p, pointer || (e->c->kind == E_INT) == is_small(e->c) ? to : widen(to, in) };
    const char *start = new_temp(), *n = new_temp();
    if (!pointer) start = NULL;
    else if (e->b->lo > 0) put_at(in, "%sconst %s = %s + %s;\n", pointer_type(e->type), start, p, from);
    else put_at(in, "%sconst %s = %s > 0 ? %s + %s : %s;\n", pointer_type(e->type), start, from, p, from, p);
    put_at(in, "const int64_t %s = (int64_t)%s - %s;\n", n, to, from);
    return (View){ start, n };
}

/* The number of bytes in n elements. It fits an Int if C has told the truth about the length. */
static const char *count_bytes(const Type *buffer, const char *n, int in) {
    if (buffer->elem->bytes == 1) return n;
    const char *const t = new_temp(), *const size = buffer->elem == &ty_size ? "(int64_t)sizeof(size_t)" : int_constant(buffer->elem->bytes);
    put_at(in, "int64_t %s;\n", t);
    put_checked(in, "ok_%s(%s, %s, &%s)", use(H_MUL), n, size, t);
    return t;
}

/* An argument for a buffer with this type: the pointer has the type that the parameter has in C, and the length is in its elements. */
static View gen_buffer(const Expr *e, const Type *type, int in) {
    const View v = gen_view(e, true, in);
    if (!is_byte(type->elem)) return v;
    return (View){ text("%s%s", type->elem == &ty_void ? "" : type->writable ? "(char *)" : "(const char *)", v.p), count_bytes(e->type, v.n, in) }; /* a void * needs no cast */
}

/* An argument as it stands in the C call. The type is that of the parameter. A record
 * is always in a C variable, and the callee only reads it. */
static const char *gen_arg(const Expr *e, const Type *type, int in) {
    if (is_state(type)) return pointer_to(e, gen_place(e, in).c);
    if (is_buffer(type)) {
        const View v = gen_buffer(e, type, in);
        return text("%s, %s", v.p, v.n);
    }
    if (is_borrowed(type)) return place(e);
    const char *value = gen_expr(e, in);
    return is_record(type) ? text("&%s", value) : value;
}

/* The operand of e as an int32_t, in which it fits: with the counter of a loop for its index. */
static const char *small_operand(const Expr *e, const char *operand) {
    if (e->kind != E_VAR || !e->sym->counter) return text("(int32_t)%s", operand);
    return text("ok_%s(%s, %s)", use(H_COUNTER), operand, e->sym->counter);
}

/* A call of a built-in function with a float argument or result. The helpers for conversions compute in F64,
 * which has every value of F32. The functions of <math.h> have an f at the end of their names for F32. */
static const char *gen_float_call(const Expr *e, const char *const *arg, int in) {
    const char *a = arg[0], *t = new_temp();
    const Type *type = e->args[0]->type;
    const bool f32 = type == &ty_f32;
    const char *wide = f32 ? text("(double)%s", a) : a;
    switch (e->fn) {
    case B_F32: case B_F64: /* a CPU can convert many int32_t at once, and one int64_t */
        if (type == &ty_int && (is_small(e->args[0]) || (fast && e->proven == fast))) a = small_operand(e->args[0], a);
        put_at(in, "const %s%s = %s%s;\n", e->type->c, t, e->type->cast, a);
        break;
    case B_TRUNC: case B_ROUND_EVEN:
        if (e->fn == B_ROUND_EVEN) wide = text("ok_%s(%s)", use(H_ROUND_EVEN), wide);
        put_at(in, "int64_t %s;\n", t);
        put_checked(in, "ok_%s(%s, &%s)", use(H_TO_INT), wide, t);
        break;
    case B_ROUND_SAT:
        put_at(in, "const %s %s = (%s)ok_%s(%s, (double)%s, (double)%s);\n", is_small(e) ? "int32_t" : "int64_t", t,
               is_small(e) ? "int32_t" : "int64_t", use(H_ROUND_SAT), wide, arg[1], arg[2]);
        break;
    case B_F32_BITS:
        put_at(in, "const int32_t %s = ok_%s(%s);\n", t, use(H_F32_BITS), a);
        break;
    case B_F32_FROM_BITS:
        if (!is_safe(e)) put_trap(ST_NARROW, in, "%s < INT32_MIN || %s > UINT32_MAX", a, a);
        put_at(in, "const float %s = ok_%s(%s);\n", t, use(H_F32_FROM_BITS), a);
        break;
    case B_MIN: case B_MAX:
        put_at(in, "const %s%s = ok_%s(%s, %s);\n", type->c, t,
               use(e->fn == B_MIN ? (f32 ? H_MIN_F32 : H_MIN_F64) : (f32 ? H_MAX_F32 : H_MAX_F64)), a, arg[1]);
        break;
    case B_IS_NAN: case B_IS_FINITE:
        used.math = true;
        put_at(in, "const bool %s = %s(%s);\n", t, e->fn == B_IS_NAN ? "isnan" : "isfinite", a);
        break;
    default:
        used.math = true;
        put_at(in, "const %s%s = %s%s(%s%s%s);\n", type->c, t, e->fn == B_ABS ? "fabs" : builtins[e->fn].name, f32 ? "f" : "", a,
               e->nargs > 1 ? ", " : "", e->nargs > 1 ? arg[1] : "");
    }
    return t;
}

/* Stops if the value of e does not fit an element. C compilers warn about a comparison that an int32_t cannot
 * fail, so only what can happen is tested; for a Bytes and a Samples, the C stays what it was. */
static void put_narrow(const Type *elem, const Expr *e, const char *value, int in) {
    if (e->type != &ty_int) return;
    if (elem == &ty_size) { /* C only promises that a size_t has 16 bits */
        if (low(e) < 0 || high(e) > UINT16_MAX) put_trap(ST_NARROW, in, "!ok_%s(%s)", use(H_FITS_SIZE), value);
        return;
    }
    const bool below = low(e) < elem->lo, above = high(e) > elem->hi;
    if ((below && above) || ((below || above) && (elem == &ty_u8 || elem == &ty_i16)))
        put_trap(ST_NARROW, in, "%s < %" PRId64 " || %s > %" PRId64, value, elem->lo, value, elem->hi);
    else if (below) put_trap(ST_NARROW, in, "%s < %" PRId64, value, elem->lo);
    else if (above) put_trap(ST_NARROW, in, "%s > %" PRId64, value, elem->hi);
}

/* copy and fill: both arguments, then what can stop, then the elements. */
static void gen_move(const Expr *e, int in) {
    const Type *elem = e->args[0]->type->elem;
    const Expr *from = e->args[1];
    const int size = (int)strlen(elem->c) - 1; /* without the space at the end */
    const View to = gen_view(e->args[0], true, in);
    if (e->fn == B_COPY) {
        const View v = gen_view(from, true, in);
        put_checked(in, "ok_%s(%s, %s, %s, %s, sizeof(%.*s))", use(H_COPY), to.p, to.n, v.p, v.n, size, elem->c);
        return;
    }
    const char *value = gen_expr(from, in);
    put_narrow(elem, from, value, in);
    /* 0 and 0.0 have no bit that is set. The text of -0.0 starts with the sign. */
    if (from->kind == E_FLOAT ? strncmp(from->s, "0x0p", 4) == 0 : from->kind == E_INT && from->ival == 0) {
        if (e->args[0]->type->size == 0) put_at(in, "if (%s > 0) ", to.n); /* memset does not take NULL either */
        else put_at(in, "%s", "");
        put("memset(%s, 0, (size_t)%s * sizeof(%.*s));\n", to.p, to.n, size, elem->c);
        return;
    }
    const int k = ++ntmp;
    put_at(in, "for (int64_t ok_k%d = 0; ok_k%d < %s; ok_k%d++) %s[ok_k%d] = %s%s;\n", k, k, to.n, k, to.p, k, elem->cast, value);
}

/* The C function that clears this state, and those for the states in it, are needed. */
static const char *use_clear(const Record *state) {
    Record *r = record_at(state->number);
    for (int i = 0; i < r->fields.count && !r->cleared; i++) {
        const Type *t = member(&r->fields, i)->type;
        while (is_buffer(t)) t = t->elem;
        if (is_state(t)) use_clear(t->record);
    }
    r->cleared = true;
    return r->type->name;
}

static const char *gen_call(const Expr *e, int in) {
    if (e->fn == B_CLEAR) {
        const char *p = gen_arg(e->args[0], e->args[0]->type, in);
        put_at(in, "ok_clear_%s(%s);\n", use_clear(e->args[0]->type->record), p);
        return NULL;
    }
    if (e->fn == B_LEN) return gen_view(e->args[0], false, in).n;
    if (e->fn == B_IS_NULL) { /* a pointer can be NULL while its length is not 0 */
        const char *const field = is_handle(e->args[0]->type) ? gen_expr(e->args[0], in) : gen_place(e->args[0], in).c, *const null = new_temp();
        put_at(in, "const bool %s = %s == NULL;\n", null, field);
        return null;
    }
    if (e->fn == B_COPY || e->fn == B_FILL) {
        gen_move(e, in);
        return NULL;
    }
    const char *arg[MAX_ARGS];
    for (int i = 0; i < e->nargs; i++) arg[i] = gen_arg(e->args[i], parameter(e, i), in);
    if (is_float(e->type) || is_float(e->args[0]->type)) return gen_float_call(e, arg, in);
    const char *t = new_temp();
    switch (e->fn) {
    case B_SYNC:
        put_at(in, "const int64_t %s = ok_%s(%s);\n", t, use(H_SYNC), arg[0]);
        break;
    case B_ADD_FITS:
        put_at(in, "const bool %s = ok_%s(%s, %s);\n", t, use(H_ADD_FITS), arg[0], arg[1]);
        break;
    case B_MIN: case B_MAX:
        if (is_small(e->args[0]) && is_small(e->args[1]))
            put_at(in, "const int32_t %s = ok_%s((int32_t)%s, (int32_t)%s);\n", t, use(e->fn == B_MIN ? H_MIN32 : H_MAX32), arg[0], arg[1]);
        else
            put_at(in, "const int64_t %s = ok_%s(%s, %s);\n", t, use(e->fn == B_MIN ? H_MIN : H_MAX), arg[0], arg[1]);
        break;
    case B_ABS:
        if (is_safe(e) || (fast && e->proven == fast)) { /* in int32_t if the result fits: then the operand does too */
            const char *type = is_small(e) ? "int32_t" : "int64_t";
            put_at(in, "const %s %s = %s < 0 ? -(%s)%s : (%s)%s;\n", type, t, arg[0], type, arg[0], type, arg[0]);
            break;
        }
        put_at(in, "int64_t %s;\n", t);
        put_checked(in, "ok_%s(%s, &%s)", use(H_ABS), arg[0], t);
        break;
    case B_CLAMP:
        if (is_safe(e) && is_small(e->args[0]) && is_small(e->args[1]) && is_small(e->args[2])) {
            put_at(in, "const int32_t %s = ok_%s((int32_t)%s, (int32_t)%s, (int32_t)%s);\n", t, use(H_CLAMP32), arg[0], arg[1], arg[2]);
            break;
        }
        put_at(in, "int64_t %s;\n", t);
        put_checked(in, "ok_%s(%s, %s, %s, &%s)", use(H_CLAMP), arg[0], arg[1], arg[2], t);
        break;
    case B_TEXT_LEN:
        put_at(in, "int64_t %s;\n", t);
        put_checked(in, "ok_%s(%s, &%s)", use(H_TEXT_LEN), arg[0], t);
        break;
    case B_TEXT_IS:
        put_at(in, "bool %s;\n", t);
        put_checked(in, "ok_%s(%s, %s, &%s)", use(H_TEXT_IS), arg[0], arg[1], t);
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

/* Whether e is a handle that can be NULL, where one is needed that cannot. */
static bool needs_null_test(const Expr *e, const Type *want) { return is_handle(want) && !want->nullable && e->type->nullable; }

/* ---- calls of functions of C
 *
 * First all arguments, from left to right, as for every call. Then everything is tested, in the order of the parameters: a number has to fit its type
 * (4), a handle not to be NULL (8), and a buffer to have the elements that the function needs, or as many as the others with the same
 * length (3). That length is tested in its own place (4). If all that holds, the function is called, or else it is not. */

/* How many elements the parameter has, if this is known now; else -1. */
static int64_t known_length(const Expr *e, const Type *type) {
    int64_t n = is_array(e->type) ? e->type->size : -1;
    if (e->kind == E_SLICE && is_constant(e->b) && is_constant(e->c) && e->b->lo >= 0 && e->c->lo >= e->b->lo) n = e->c->lo - e->b->lo; /* or the slice stops the function */
    if (n < 0 || !is_byte(type->elem) || e->type->elem->bytes == 1) return n;
    return e->type->elem == &ty_size || n > MAX_STATE ? -1 : n * e->type->elem->bytes;
}

/* The number of elements n of a buffer as an argument of type t. If C gave us the buffer, the number can be anything. */
static const char *gen_count(const Type *t, const Expr *buffer, const char *n, int64_t known, int in) {
    const bool negative = buffer->kind == E_VAR && known < 0;
    if (t == &ty_size) {
        if (known < 0 || known > UINT16_MAX) put_trap(ST_NARROW, in, "!ok_%s(%s)", use(H_FITS_SIZE), n);
    } else if (t->hi == INT64_MAX) {
        if (negative) put_trap(ST_NARROW, in, "%s < 0", n);
    } else if (known < 0 || known > t->hi) {
        put_trap(ST_NARROW, in, "%s%s > %" PRId64, negative ? text("%s < 0 || ", n) : "", n, t->hi);
    }
    return text("%s%s", t->cast, n);
}

/* A number as an argument of type t. */
static const char *gen_number(const Type *t, const Expr *e, const char *value, int in) {
    put_narrow(t, e, value, in);
    if (t != &ty_char) return text("%s%s", t->cast, value);
    const char *const c = new_temp(); /* C does not say what a cast of 128 to a char is */
    put_at(in, "char %s;\n", c);
    put_at(in, "*(uint8_t *)&%s = (uint8_t)%s;\n", c, value);
    return c;
}

static const char *gen_extern_call(const Expr *e, int in) {
    const Fn *const f = e->callee;
    const Expr *arg[MAX_PARAMS] = { NULL }; /* by parameter, as the others here */
    View v[MAX_PARAMS];
    int64_t known[MAX_PARAMS];
    int first[MAX_PARAMS]; /* of a number of elements: the first buffer with it, or -1 */
    for (int i = 0, k = 0; i < f->params.count; i++) {
        const Member *const p = member(&f->params, i);
        first[i] = -1;
        if (p->counted) continue;
        arg[i] = e->args[k++];
        if (!is_buffer(p->type)) {
            v[i] = (View){ gen_arg(arg[i], p->type, in), NULL };
            continue;
        }
        v[i] = gen_buffer(arg[i], p->type, in);
        known[i] = known_length(arg[i], p->type);
        if (known[i] < 0 && arg[i]->kind == E_SLICE) v[i].n = widen(v[i].n, in); /* the end of a slice can be an int32_t */
        else if (arg[i]->kind == E_SLICE && arg[i]->b->lo > 0) put_at(in, "(void)%s;\n", v[i].n); /* a temporary, and there may be nothing to test */
    }
    for (int i = f->params.count - 1; i >= 0; i--)
        if (member(&f->params, i)->length) first[member(&f->params, i)->count] = i;
    const char *args = "";
    for (int i = 0; i < f->params.count; i++) {
        const Member *const p = member(&f->params, i);
        const char *c = p->counted ? NULL : v[i].p;
        if (p->counted) {
            const int b = first[i];
            c = gen_count(p->type, arg[b], v[b].n, known[b], in);
        } else if (p->least > 0) {
            if (known[i] < p->least) put_trap(ST_INDEX, in, "%s < %s", v[i].n, int_constant(p->least));
        } else if (is_buffer(p->type)) {
            const int b = first[p->count];
            const bool same = strcmp(v[i].n, v[b].n) == 0 || (known[i] >= 0 && known[i] == known[b]);
            if (!same) put_trap(ST_INDEX, in, "%s != %s", v[i].n, v[b].n);
        } else if (p->type->kind == TK_STORED) {
            c = gen_number(p->type, arg[i], c, in);
        } else if (needs_null_test(arg[i], p->type)) {
            put_null_test(c, in);
        }
        args = text("%s%s%s", args, i ? ", " : "", c);
    }
    const char *const call = text("(%.*s)(%s)", (int)f->name.len, f->name.s, args); /* in parentheses it is never a macro */
    if (has_result(f)) return take(f->ret, e->type, call, in);
    put_at(in, "%s;\n", call);
    return NULL;
}

/* A call of an earlier function, which has the same C interface for everyone.
 * Nothing is assumed about what it does; the operands are constants, names and
 * temporaries, so it cannot change those that are already computed. The status of a host
 * function is not one of ours: whatever it is, if not 0, the caller gives OK_HOST. */
static const char *gen_fn_call(const Expr *e, int in) {
    const Fn *f = e->callee;
    const char *args = "", *t = NULL, *arg[MAX_PARAMS];
    if (f->external) return gen_extern_call(e, in);
    for (int i = 0; i < e->nargs; i++) arg[i] = gen_arg(e->args[i], parameter(e, i), in);
    for (int i = 0; i < e->nargs; i++) {
        if (needs_null_test(e->args[i], parameter(e, i))) put_null_test(arg[i], in);
        args = text("%s%s%s", args, i ? ", " : "", arg[i]);
    }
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
    if (is_float(e->type)) { /* one operation in a statement, so the C compiler cannot make one of two; -a is not 0 - a */
        if (x) put_at(in, "const %s%s = %s %s %s;\n", e->type->c, t, a, tok_text[op], b);
        else put_at(in, "const %s%s = -%s;\n", e->type->c, t, b);
        return t;
    }
    if (is_small_operation(e, x, y) || (narrow && e->narrow == fast)) {
        if (x) put_at(in, "const int32_t %s = %s %s %s;\n", t, small_operand(x, a), tok_text[op], small_operand(y, b));
        else put_at(in, "const int32_t %s = -%s;\n", t, small_operand(y, b));
    } else if (is_safe(e) || (fast && e->proven == fast && op != T_SLASH && op != T_PERCENT)) {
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
    if (shift && !is_safe(e)) {
        put_at(in, "int64_t %s;\n", t);
        put_checked(in, "ok_%s(%s, %s, &%s)", use(e->op == T_SHL ? H_SHL : H_SHR), a, b, t);
    } else if (fast && e->masked) {
        put_at(in, "const int32_t %s = (int32_t)((uint32_t)%s >> %s);\n", t, a, b);
    } else if (e->op == T_SHR && low(e->a) < 0) {
        put_at(in, "const int64_t %s = ok_%s(%s, %s);\n", t, use(H_SHIFT_DOWN), a, b);
    } else if (shift && is_small(e) && is_small(e->a) && low(e->a) >= 0 && high(e->b) <= 31) {
        put_at(in, "const int32_t %s = (int32_t)((uint32_t)%s %s %s);\n", t, a, op, b);
    } else if (shift && low(e->a) >= 0) {
        put_at(in, "const int64_t %s = (int64_t)((uint64_t)%s %s %s);\n", t, a, op, b);
    } else if (low(e) >= 0 && is_small(e) && is_small(e->a) && is_small(e->b)) {
        put_at(in, "const int32_t %s = (int32_t)((uint32_t)%s %s (uint32_t)%s);\n", t, a, op, b);
    } else if (low(e) >= 0) {
        put_at(in, "const %s%s = (%s)((uint64_t)%s %s (uint64_t)%s);\n", is_small(e) ? "int32_t " : "int64_t ", t,
               is_small(e) ? "int32_t" : "int64_t", a, op, b);
    } else {
        put_at(in, "const int64_t %s = ok_%s((uint64_t)%s %s (uint64_t)%s);\n", t, use(H_SIGNED), a, op, b);
    }
    return t;
}

/* Whether nothing has to test the index of an element: here never, or not in this copy of a loop. */
static bool is_valid_index(const Expr *e) { return e->safe || (fast && e->proven == fast); }

/* An element behind a pointer to the first one of its group: see "neighbours". */
static bool is_neighbour(const Expr *e) { return fast && e->grouped == fast && e->group->several; }

/* The index of an element, or what element() needs of it. */
static const char *gen_index(const Expr *e, int in) { return gen_expr(is_neighbour(e) ? e->rest : e->b, in); }

/* An element with a valid index, in C. */
static const char *element(const Expr *e, const char *index, int in) {
    const char *const buffer = place(e->a);
    if (!is_neighbour(e)) return text("%s[%s]", buffer, index);
    const int64_t first = e->group->first;
    const char *const p = new_temp();
    if (first == 0) put_at(in, "%sconst %s = %s + %s;\n", pointer_type(e->a->type), p, buffer, index);
    else put_at(in, "%sconst %s = %s + ((int64_t)%s + %s);\n", pointer_type(e->a->type), p, buffer, index, int_constant(first));
    return text("%s[%" PRId64 "]", p, e->offset - first);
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
    if (is_float(e->type)) used.floats = true;
    switch (e->kind) {
    case E_FLOAT: return e->ival ? text("(%s)", e->s) : e->s;
    case E_INT: return int_constant(e->ival);
    case E_BOOL: return e->ival ? "true" : "false";
    case E_VAR: return place(e);
    case E_FIELD: return is_path(e) ? load(e, gen_place(e, in).c, in) : place(e);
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
        if (is_path(e)) return load(e, gen_place(e, in).c, in);
        b = gen_index(e, in);
        if (is_valid_index(e)) return load(e, element(e, b, in), in);
        t = new_temp();
        a = place(e->a);
        put_at(in, "%s%s;\n", e->type->c, t);
        put_checked(in, "ok_%s(%s, %s, %s, &%s)", use(e->stored->get), a, length(e->a), b, t);
        return t;
    case E_SLICE: /* only an argument: see gen_view */
        break;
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

/* The body of a loop, after its first line. 'at' is where the loop begins. */
static void gen_body(Stmt *s, size_t at, int in) {
    Enclosing here = { .loop = s, .in = in, .assigned = TABLE(Token) }, *const old = enclosing;
    enclosing = fast || checked ? NULL : &here;
    gen_block(s->then_body, in + 1);
    enclosing = old;
    if (here.before.len > 0) insert(at, here.before.s);
    free(here.before.s);
    for (int i = 0; i < here.assigned.nblocks; i++) free(here.assigned.blocks[i]);
    free(here.assigned.blocks);
}

/* One copy of a loop. */
static void gen_loop(Stmt *s, const Loop *l, int in) {
    const char *i = variable(&s->name);
    const size_t at = body.len;
    if (narrow && s->counted == fast) {
        const char *const k = s->sym->counter = l->counter ? l->counter : text("ok_i%d", ++ntmp);
        if (!l->counter) put_at(in, "int32_t %s = (int32_t)%s;\n", k, l->start);
        put_at(in, "for (int64_t %s = %s; %s < %s; %s++, %s++) {\n", i, l->start, i, l->end, i, k);
    } else if (l->count) { /* counting passes: the index itself never goes past the last value */
        const int k = ++ntmp;
        put_at(in, "for (uint64_t ok_k%d = 0; ok_k%d < %s; ok_k%d++) {\n", k, k, l->count, k);
        put_at(in + 1, "const int64_t %s = (int64_t)((uint64_t)%s + ok_k%d * (uint64_t)%s);\n", i, l->start, k, l->step);
        put_at(in + 1, "(void)%s;\n", i);
    } else {
        put_at(in, "for (int64_t %s = %s; %s < %s; %s++) {\n", i, l->start, i, l->end, i);
    }
    gen_body(s, at, in);
    s->sym->counter = NULL;
    put_at(in, "}\n");
}

/* The loop uses copies of the start, the end and the step because its body may
 * assign a var that they name. */
static void gen_for(Stmt *s, int in) {
    const char *start = gen_expr(s->e, in), *end = gen_expr(s->e2, in), *step = s->e3 ? gen_expr(s->e3, in) : NULL;
    Loop l = { .start = start, .end = new_temp() };
    put_at(in, "const int64_t %s = %s;\n", l.end, end);
    if (has_step(s)) {
        l.start = new_temp();
        l.step = new_temp();
        l.count = new_temp();
        put_at(in, "const int64_t %s = %s, %s = %s;\n", l.start, start, l.step, step);
        if (s->e3->lo <= 0) put_trap(ST_STEP, in, "%s <= 0", l.step);
        put_at(in, "const uint64_t %s = ok_%s(%s, %s, %s);\n", l.count, use(H_COUNT), l.start, l.end, l.step);
    }
    if (OKLANG_PREFLIGHT < 1 || fast || checked || !preflight(s, &l, in)) {
        gen_loop(s, &l, in);
        return;
    }
    const char *const test = pre.wide ? text("ok_f%d && ok_w%d", pre.flag, pre.flag) : text("ok_f%d", pre.flag);
    if (s->counted == pre.id) { /* before the test, which then stands next to the loop */
        l.counter = text("ok_i%d", ++ntmp);
        if (is_small(s->e)) put_at(in, "int32_t %s = (int32_t)%s;\n", l.counter, start);
        else put_at(in, "int32_t %s = %s ? (int32_t)%s : 0;\n", l.counter, test, start);
    }
    put_at(in, "if (%s) {\n", test);
    fast = pre.id;
    narrow = true;
    gen_loop(s, &l, in + 1);
    narrow = false;
    if (pre.wide) {
        put_at(in, "} else if (ok_f%d) {\n", pre.flag);
        gen_loop(s, &l, in + 1);
    }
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
    const size_t at = body.len;
    put_at(in, "for (;;) {\n");
    const char *condition = gen_expr(s->e, in + 1);
    put_at(in + 1, "if (!%s) break;\n", condition);
    gen_body(s, at, in);
    put_at(in, "}\n");
}

/* PLACE = VALUE; where the place goes through a state. The order is that of all assignments: the indexes of the target, the value,
 * the test of the indexes, the test whether the value fits, the store. A state is copied through a pointer: x = x would be a
 * reason for a warning. Two places of one type are the same or do not overlap, so C can copy them. */
static void gen_path_assign(const Expr *to, const Expr *e, int in) {
    Steps s = { .n = 0 };
    int n = 0;
    gen_steps(to, &s, in);
    const char *value;
    if (is_state(to->type)) {
        const char *const p = pointer_to(e, gen_place(e, in).c);
        value = new_temp();
        const Where target = put_steps(to, &s, &n, in);
        put_at(in, "const %s*const %s = %s;\n", to->type->c, value, p);
        put_at(in, "%s = *%s;\n", target.c, value);
        return;
    }
    value = gen_expr(e, in);
    const Where target = put_steps(to, &s, &n, in);
    put_narrow(to->stored, e, value, in);
    put_at(in, to->stored == &ty_char ? "*(uint8_t *)&%s = %s%s;\n" : "%s = %s%s;\n", target.c, to->stored->cast ? to->stored->cast : "", value);
}

/* The index of the target, then the value, then the check of both, then the store. */
static void gen_assign(const Stmt *s, int in) {
    const Expr *to = s->target;
    if (is_path(to) || is_state(to->type)) {
        gen_path_assign(to, s->e, in);
        return;
    }
    const char *index = to->kind == E_INDEX ? gen_index(to, in) : NULL, *value = gen_expr(s->e, in);
    if (!index) {
        put_at(in, "%s = %s;\n", place(to), value);
        return;
    }
    const Type *elem = to->a->type->elem;
    if (!is_valid_index(to)) {
        put_checked(in, "ok_%s(%s, %s, %s, %s)", use(elem->put), place(to->a), length(to->a), index, value);
        return;
    }
    put_narrow(elem, s->e, value, in);
    const char *const target = element(to, index, in);
    put_at(in, "%s = %s%s;\n", target, elem->cast, value);
}

static void gen_let(const Stmt *s, int in) {
    const char *name = variable(&s->name);
    if (!s->e && is_state(s->type)) { /* all 0 each time */
        used.arrays = true;
        put_at(in, "%s%s = { 0 };\n", s->type->c, name);
        put_at(in, "(void)%s;\n", name);
        return;
    }
    if (!s->e) { /* the same for an array */
        used.arrays = true;
        if (s->type->elem->value && is_float(s->type->elem->value)) used.floats = true;
        put_at(in, "%s%s[%" PRId64 "] = { 0 };\n", s->type->elem->c, name, s->type->size);
        put_at(in, "(void)%s;\n", name);
        return;
    }
    const char *value = gen_expr(s->e, in);
    if (is_handle(s->e->type)) {
        if (needs_null_test(s->e, s->sym->type)) put_null_test(value, in);
        put_at(in, "%sconst %s = %s;\n", s->e->type->c, name, value);
        put_at(in, "(void)%s;\n", name);
        return;
    }
    s->sym->small = s->kind == S_LET && s->e->type == &ty_int && is_small(s->e);
    if (s->sym->small)
        put_at(in, "const int32_t %s = (int32_t)%s;\n", name, value);
    else
        put_at(in, "%s%s%s = %s;\n", s->e->type->c, s->kind == S_LET ? "const " : "", name, value);
    put_at(in, "(void)%s;\n", name);
}

/* A pointer to the state, which the indexes in the path have reached once. */
static void gen_ref(const Stmt *s, int in) {
    const char *const name = variable(&s->name), *const p = pointer_to(s->e, gen_place(s->e, in).c);
    put_at(in, "%s%s*const %s = %s;\n", s->e->type->writable ? "" : "const ", s->e->type->c, name, p);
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
        case S_REF:
            gen_ref(s, in);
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
            gen_expr(s->e, in);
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
    printf("%sfn %s%s%s", f->host ? "host " : f->external ? "extern " : "", f->usage, has_result(f) ? " -> " : "", f->ret->name);
}

static void print_c_signature(const Fn *f) {
    printf("int ok_%s_%.*s(", f->host ? "host" : "fn", (int)f->name.len, f->name.s);
    for (int i = 0; i < f->params.count; i++) {
        const Member *p = member(&f->params, i);
        const int len = (int)p->name.len;
        if (i > 0) printf(", ");
        if (is_record(p->type) || is_state(p->type)) printf("%s%s*ok_p_%.*s", p->type->writable ? "" : "const ", p->type->c, len, p->name.s);
        else printf("%sok_%c_%.*s", p->type->c, is_buffer(p->type) && is_byte(p->type->elem) ? 'p' : 'v', len, p->name.s);
        if (is_buffer(p->type)) printf(", int64_t ok_n_%.*s", len, p->name.s);
    }
    if (has_result(f)) printf("%s%s*ok_out)", f->params.count ? ", " : "", f->ret->c);
    else printf("%s)", f->params.count ? "" : "void");
}

/* A field of a C struct. */
static void print_field(const Record *r, const Member *m) {
    printf("    %s%s", innermost(m->type)->c, field_name(r, &m->name));
    for (const Type *t = m->type; is_array(t); t = t->elem) printf("[%" PRId64 "]", t->size);
    puts(";");
}

/* A number of bytes, where a pointer has 8 of them and where it has 4. */
static void print_bytes(int64_t n, int64_t n32) {
    if (n == n32) printf("%" PRId64, n);
    else printf("(sizeof(void *) == 8 ? %" PRId64 " : %" PRId64 ")", n, n32);
}

/* A C type without the space before the name that it declares. */
static const char *bare(const char *c) {
    const size_t n = strlen(c);
    return n > 0 && c[n - 1] == ' ' ? text("%.*s", (int)n - 1, c) : c;
}

/* The C type of a field; with 'pointer', of a pointer to it. A field that is const in C has another type than one that is not.
 * With 'plain', a buffer field without 'mut' is a pointer to elements that C can change. */
static const char *member_type(const Member *m, bool pointer, bool plain) {
    const Type *const base = innermost(m->type);
    const char *const c = plain && is_pointer(base) ? base->c + strlen("const ") : base->c;
    const char *t = is_pointer(base) || is_handle(base) ? text("%s%s", c, m->constant ? "const " : "") : text("%s%s", m->constant ? "const " : "", c);
    if (pointer) t = text("%s%s", t, is_array(m->type) ? "(*)" : "*");
    for (const Type *a = m->type; is_array(a); a = a->elem) t = text("%s[%" PRId64 "]", t, a->size);
    return bare(t);
}

/* What the C compiler compares for a view of a struct that C defines, field by field:
 *   - its type, exactly: that of its address, which has the sizes of an array, const, volatile and _Atomic in it, and which a bit-field does
 *     not have. The size, too: for Clang a pointer to an array without a size is one to any array;
 *   - that it is aligned, in the struct and with it, as it is not in a packed one;
 *   - that it shares no byte with another field of the view, as the members of a union do.
 * It cannot see that a single field is in a union that has no name; that no view says so is up to its author. */
static void print_view(const Record *r) {
    const char *const name = r->tag;
    printf("/* extern state %s */\n#ifndef OK_VIEW_%s\n#define OK_VIEW_%s 0x%016" PRIx64 "u\n", r->usage, name, name, r->shape);
    for (int i = 0; i < r->fields.count; i++) {
        const Member *const m = member(&r->fields, i);
        const Type *const base = innermost(m->type);
        const char *const field = field_name(r, &m->name), *const type = member_type(m, false, false), *const align = is_pointer(base) || is_handle(base) ? "void *" : bare(base->c);
        const char *is = text("OK_IS(&((struct %s *)0)->%s, %s)", name, field, member_type(m, true, false));
        if (is_pointer(base) && !base->writable) is = text("(%s || OK_IS(&((struct %s *)0)->%s, %s))", is, name, field, member_type(m, true, true));
        printf("OK_LAYOUT(%s && OK_SIZE(struct %s, %s) == sizeof(%s), \"member '%s' of struct %s has another type than in OkLang: %s%s\");\n", is, name, field, type, field, name, m->constant ? "const " : "", m->type->name);
        printf("OK_LAYOUT(offsetof(struct %s, %s) %% OK_ALIGNOF(%s) == 0 && OK_ALIGNOF(struct %s) %% OK_ALIGNOF(%s) == 0, \"member '%s' of struct %s is not aligned\");\n", name, field, align, name, align, field, name);
        if (i > 0) printf("OK_LAYOUT(");
        for (int k = 0; k < i; k++) printf("%sOK_APART(struct %s, %s, %s)", k ? "\n    && " : "", name, field, field_name(r, &member(&r->fields, k)->name));
        if (i > 0) printf(", \"member '%s' of struct %s shares memory with another field of the view\");\n", field, name);
    }
    printf("#elif OK_VIEW_%s != 0x%016" PRIx64 "u\n#error \"another OkLang file has another view of struct %s\"\n#endif\n\n", name, r->shape, name);
}

/* The alignment of a field, in C. */
static void print_align(const Type *t) {
    const Type *const base = innermost(t);
    if (is_state(base) && base->record->open) printf("OK_ALIGNOF(%s)", bare(base->c));
    else print_bytes(t->align, t->align32);
}

/* The layout of a state with a C struct in it, whose size ok does not know: each field comes right after the one before it. */
static void print_open_layout(const Record *r, const char *type) {
    const Token *last = NULL;
    printf("OK_LAYOUT(sizeof(%s) <= INT32_MAX", type);
    for (int i = 0; i < r->fields.count; i++) {
        const Member *const m = member(&r->fields, i);
        const Type *const base = innermost(m->type);
        printf("\n    && offsetof(%s, %s) == ", type, field_name(r, &m->name));
        if (last) printf("OK_AFTER(%s, %s, ", type, field_name(r, last));
        if (last) print_align(m->type);
        printf(last ? ")" : "0");
        if (!is_state(base) || !base->record->open) {
            printf(" && OK_SIZE(%s, %s) == ", type, field_name(r, &m->name));
            print_bytes(m->type->bytes, m->type->bytes32);
        }
        last = &m->name;
    }
    printf("\n    && sizeof(%s) == OK_AFTER(%s, %s, OK_ALIGNOF(%s))", type, type, field_name(r, last), type);
}

/* The C type of a state. ok relies on its size, and C code on both sides on all of it, so the C compiler has to agree with
 * parse_state about the layout. */
static void print_state(const Record *r) {
    const char *name = r->type->name, *const type = bare(r->type->c);
    int64_t at = 0, at32 = 0;
    printf("/* state %s */\n#ifndef OK_ST_%s\n#define OK_ST_%s 0x%016" PRIx64 "u\n%sstruct %s {\n", r->usage, name, name, r->shape, r->tag ? "" : "typedef ", r->tag ? r->tag : type);
    for (int i = 0; i < r->fields.count; i++) print_field(r, member(&r->fields, i));
    printf("}%s%s;\n", r->tag ? "" : " ", r->tag ? "" : type);
    if (r->open) {
        print_open_layout(r, type);
    } else {
        printf("OK_LAYOUT(sizeof(%s) == ", type);
        print_bytes(r->type->bytes, r->type->bytes32);
    }
    for (int i = 0; i < r->fields.count && !r->open; i++) {
        const Member *m = member(&r->fields, i);
        at = aligned(at, m->type->align);
        at32 = aligned(at32, m->type->align32);
        printf("\n    && offsetof(%s, %s) == ", type, field_name(r, &m->name));
        print_bytes(at, at32);
        at += m->type->bytes;
        at32 += m->type->bytes32;
    }
    printf(", \"OkLang needs another layout of state %s\");\n#elif OK_ST_%s != 0x%016" PRIx64 "u\n", name, name, r->shape);
    printf("#error \"another OkLang file declares state %s with other fields\"\n#endif\n\n", name);
}

/* The functions that clear a state. They store 0 in each field and leave the bytes between the fields alone. */
static void print_clears(void) {
    static const char index[] = "ijk";
    for (int k = 0; k < records.count; k++) {
        const Record *r = record_at(k);
        const char *name = r->type->name;
        if (!r->cleared) continue;
        printf("static void ok_clear_%s(%s*p) {\n", name, r->type->c);
        for (int i = 0; i < r->fields.count; i++) {
            const Member *m = member(&r->fields, i);
            const Type *t = m->type;
            Buf at = { 0 };
            add(&at, "p->%s", field_name(r, &m->name));
            printf("    ");
            for (const char *x = index; is_buffer(t); t = t->elem, x++) {
                printf("for (int64_t %c = 0; %c < %" PRId64 "; %c++) ", *x, *x, t->size, *x);
                add(&at, "[%c]", *x);
            }
            if (is_state(t)) printf("ok_clear_%s(&%s);\n", t->name, at.s);
            else printf("%s = %s;\n", at.s, t == &ty_bool ? "false" : t->value == &ty_int ? "0" : t->value == &ty_f32 ? "0.0f" : "0.0");
        }
        puts("}\n");
    }
}

/* The C headers that the program names. */
static void print_includes(void) {
    for (int i = 0; i < includes.count; i++) {
        const Token *const path = entry(&includes, i);
        printf("#include \"%.*s\"\n%s", (int)path->len, path->s, i + 1 == includes.count ? "\n" : "");
    }
}

static bool has_external(void) { /* an 'extern const' */
    for (int i = 0; i < consts.count; i++)
        if (const_at(i)->external) return true;
    return false;
}

/* The constants that C has too. Each has the type of an integer there, and is the same Int: a uint64_t from 2^63 on is a negative one, as in a U64. */
static void print_externals(void) {
    if (!has_external()) return;
    puts("#ifndef OK_IS_INT\n#ifdef __cplusplus /* the types are compared in C, which has _Generic */\n#define OK_IS_INT(value) true\n#else\n"
         "#define OK_IS_INT(value) _Generic((value), _Bool: 1, char: 1, signed char: 1, unsigned char: 1, short: 1, unsigned short: 1, int: 1, \\\n"
         "    unsigned: 1, long: 1, unsigned long: 1, long long: 1, unsigned long long: 1, default: 0)\n#endif\n#endif");
    for (int i = 0; i < consts.count; i++) {
        const Const *const k = const_at(i);
        const int len = (int)k->name.len;
        if (k->external) printf("OK_LAYOUT(OK_IS_INT(%.*s) && (int64_t)(%.*s) == %s, \"%.*s is not %" PRId64 " in C, but in OkLang\");\n", len, k->name.s, len, k->name.s, int_constant(k->value->ival), len, k->name.s, k->value->ival);
    }
    puts("");
}

/* A handle: that C has a type with this name, and that two files say the same about it. */
static void print_handle(const Record *r) {
    const char *const name = r->type->name;
    printf("/* %s */\n#ifndef OK_HANDLE_%s\n#define OK_HANDLE_%s %d\nOK_LAYOUT(sizeof(%s) == sizeof(void *), \"%s is not a type in C\");\n", r->usage, name, name, r->constant, r->type->c, name);
    printf("#elif OK_HANDLE_%s != %d\n#error \"another OkLang file says of the handle %s that it is%s a pointer to const\"\n#endif\n\n", name, r->constant, name, r->constant ? " not" : "");
}

/* The type of a parameter or of the result of a C function, in C. */
static const char *c_type(const Type *t) {
    if (t == &ty_none) return "void";
    return is_state(t) ? text("%s%s*", t->writable ? "" : "const ", t->c) : bare(t->c);
}

/* What the C compiler compares for each 'extern fn': the type of the function, exactly, which is that of all parameters and of the result. They are not
 * declared here, because a second declaration can differ from the one of the header in what is no type: 'static', or options of the
 * compiler. A function without a prototype, int f(), would fit every type, and so also one that nothing else has. The message is cut off where a string
 * could get longer than C compilers have to take. */
static void print_bindings(void) {
    if (nexternal == 0) return;
    puts("#ifndef OK_IS_FUNCTION /* the types only in C, which has _Generic */\n#ifdef __cplusplus\n#define OK_IS_FUNCTION(name, type, other) true\n#else\nstruct ok_nothing;\n"
         "#define OK_IS_FUNCTION(name, type, other) (_Generic(&name, type: 1, default: 0) && !_Generic(&name, other: 1, default: 0))\n#endif\n#endif");
    for (int i = 0; i < fns.count; i++) {
        const Fn *const f = fn_at(i);
        if (!f->external) continue;
        const char *params = f->params.count ? "" : "void";
        for (int k = 0; k < f->params.count; k++) params = text("%s%s%s", params, k ? ", " : "", c_type(member(&f->params, k)->type));
        const char *const ret = c_type(f->ret);
        printf("OK_LAYOUT(OK_IS_FUNCTION(%.*s, %s (*)(%s), %s (*)(struct ok_nothing *)), \"another type in C: extern fn %.2000s%s%s\");\n", (int)f->name.len, f->name.s, ret, params, ret, f->usage, has_result(f) ? " -> " : "", f->ret->name);
    }
    puts("");
}

/* The C types of the records and states. The host can include the headers of several files,
 * and -include one ahead of the emitted C, so each type is defined only once.
 * Two files can declare the same record, but not one name with other fields. */
static void print_records(void) {
    bool open = false; /* there is a view */
    for (int i = 0; i < records.count; i++) open |= record_at(i)->open;
    if (nstates > 0 || nhandles > 0 || nexternal > 0 || has_external()) puts("#ifndef OK_LAYOUT /* C and C++ have two names for it */\n#ifdef __cplusplus\n#define OK_LAYOUT static_assert\n"
                          "#else\n#define OK_LAYOUT _Static_assert\n#endif\n#endif\n");
    print_externals();
    if (open)
        puts("#ifndef OK_IS /* what a view of a C struct is compared with; the types only in C, which has _Generic */\n#ifdef __cplusplus\n#define OK_IS(pointer, type) true\n"
             "#define OK_ALIGNOF alignof\n#else\n#define OK_IS(pointer, type) _Generic((pointer), type: 1, default: 0)\n#define OK_ALIGNOF _Alignof\n#endif\n"
             "#define OK_SIZE(state, field) sizeof(((state *)0)->field)\n#define OK_END(state, field) (offsetof(state, field) + OK_SIZE(state, field))\n"
             "#define OK_APART(state, a, b) (OK_END(state, a) <= offsetof(state, b) || OK_END(state, b) <= offsetof(state, a))\n"
             "#define OK_AFTER(state, field, align) ((OK_END(state, field) + (align) - 1) / (align) * (align))\n#endif\n");
    for (int k = 0; k < records.count; k++) {
        const Record *r = record_at(k);
        const char *name = r->type->name;
        if (r->state) {
            if (r->view) print_view(r);
            else print_state(r);
            continue;
        }
        if (r->handle) {
            print_handle(r);
            continue;
        }
        printf("/* record %s */\n#ifndef OK_REC_%s\n#define OK_REC_%s 0x%016" PRIx64 "u\ntypedef struct {\n", r->usage,
               name, name, r->shape);
        for (int i = 0; i < r->fields.count; i++) {
            const Member *m = member(&r->fields, i);
            printf("    %sf_%.*s;\n", m->type->c, (int)m->name.len, m->name.s);
        }
        printf("} ok_rec_%s;\n#elif OK_REC_%s != 0x%016" PRIx64 "u\n", name, name, r->shape);
        printf("#error \"another OkLang file declares record %s with other fields\"\n#endif\n\n", name);
    }
    print_bindings();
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
        if (fn_at(i)->host == host && !fn_at(i)->external && !has_result(fn_at(i))) return "\n * One without a result has no ok_out.";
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

static bool has_float(const Table *members) { /* also as an element; not in another state */
    for (int i = 0; i < members->count; i++) {
        const Type *t = member(members, i)->type;
        while (is_buffer(t)) t = t->elem;
        if (is_float(t->value ? t->value : t)) return true;
    }
    return false;
}

/* The include guard names the interface, not only the file, so that it never
 * hides a different one. */
static void emit_header(void) {
    uint64_t h = HASH_START;
    for (int i = 0; i < includes.count; i++) h = hash(hash(h, "include "), text("%.*s;", (int)((Token *)entry(&includes, i))->len, ((Token *)entry(&includes, i))->s));
    for (int i = 0; i < consts.count; i++)
        if (const_at(i)->external) h = hash(h, text("extern %.*s = %" PRId64 ";", (int)const_at(i)->name.len, const_at(i)->name.s, const_at(i)->value->ival));
    for (int i = 0; i < records.count; i++) h = hash(hash(h, record_at(i)->view ? "extern state " : record_at(i)->state ? "state " : ""), record_at(i)->usage);
    for (int i = 0; i < fns.count; i++) {
        const Fn *f = fn_at(i);
        h = hash(hash(hash(h, f->host ? "host " : f->external ? "extern " : ""), f->usage), f->ret->name);
        if (has_float(&f->params) || is_float(f->ret)) h = hash(h, "float"); /* a record can have the name F32 too */
    }
    puts("/* Generated by OkLang (ok header). Do not edit. */");
    for (int i = 0; i < 2; i++)
        printf("#%s OK_H_%.*s_%016" PRIx64 "\n", i ? "define" : "ifndef", (int)fn->name.len, fn->name.s, h);
    printf("\n#include <stdbool.h>\n%s#include <stdint.h>\n\n", nstates || c_types ? "#include <stddef.h>\n" : "");
    print_includes();
    puts("#ifdef __cplusplus\nextern \"C\" {\n#endif\n");
    print_records();
    print_host();
    printf("/* Each function returns 0 and stores the result in *ok_out, or returns another\n"
           " * status and leaves *ok_out untouched. ok_n_ is a length in elements.%s */\n", no_result_note(false));
    for (int i = 0; i < fns.count; i++)
        if (!fn_at(i)->host && !fn_at(i)->external) print_declaration(fn_at(i));
    puts("\n#ifdef __cplusplus\n}\n#endif\n#endif");
}

static bool has_borrowed(const Fn *f) { /* a Bytes, Samples, File or Host parameter */
    for (int i = 0; i < f->params.count; i++)
        if (is_borrowed(member(&f->params, i)->type)) return true;
    return false;
}

static bool has_handle(const Fn *f, bool nullable) { /* a parameter; one that can be NULL only with 'nullable' */
    for (int i = 0; i < f->params.count; i++) {
        const Type *t = member(&f->params, i)->type;
        if (is_handle(t) && (nullable || !t->nullable)) return true;
    }
    return false;
}

static bool has_state(const Fn *f) { /* a parameter, also a buffer of them */
    for (int i = 0; i < f->params.count; i++) {
        const Type *t = member(&f->params, i)->type;
        if (is_state(is_buffer(t) ? t->elem : t)) return true;
    }
    return false;
}

static bool has_record(const Fn *f) { /* as a parameter or as the result */
    for (int i = 0; i < f->params.count; i++)
        if (is_record(member(&f->params, i)->type)) return true;
    return is_record(f->ret);
}

/* What C11 leaves open about float and double, as far as a file can see it. GCC defines all of these macros,
 * Clang only the first and the last one, and neither says what -ffp-contract is. So the rest is up to who
 * builds the program; see "Floats in C" in the guide. */
static void print_float_guards(void) {
    puts("#if FLT_RADIX != 2 || FLT_MANT_DIG != 24 || DBL_MANT_DIG != 53\n"
         "#error \"OkLang needs a float with 24 bits of precision and a double with 53\"\n#endif\n"
         "#if FLT_EVAL_METHOD != 0\n"
         "#error \"OkLang needs a target that computes float and double without extra precision\"\n#endif\n"
         "#if defined(__FAST_MATH__) || defined(__ASSOCIATIVE_MATH__) || defined(__RECIPROCAL_MATH__) || defined(__NO_SIGNED_ZEROS__) \\\n"
         "    || defined(__ROUNDING_MATH__) || (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__ != 0)\n"
         "#error \"OkLang needs exact floats: no -ffast-math, no part of it, and no -frounding-math\"\n#endif\n"
         "#ifdef __clang__\n#pragma STDC FP_CONTRACT OFF /* other compilers need -ffp-contract=off */\n#endif\n");
}

/* The tables of constants that the functions use. */
static void print_tables(void) {
    for (int i = 0; i < consts.count; i++) {
        const Const *k = const_at(i);
        if (!k->table || !k->table->used) continue;
        const Type *t = k->table->type;
        printf("/* const %.*s: %s */\nstatic const %s%s[%" PRId64 "] = {", (int)k->name.len, k->name.s, t->name, t->elem->c, k->table->c, t->size);
        for (int64_t n = 0; n < t->size; n++) printf("%s%s%s", n ? "," : "", n % 8 ? " " : "\n    ", k->items[n]);
        puts("\n};\n");
    }
}

static bool has_typed_buffer(const Fn *f) { /* a parameter that is not a Bytes or a Samples */
    for (int i = 0; i < f->params.count; i++) {
        const Type *t = member(&f->params, i)->type;
        if (is_buffer(t) && t != &ty_bytes && t != &ty_samples) return true;
    }
    return false;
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
        if (is_buffer(p->type) && is_byte(p->type->elem)) printf("    %sconst ok_v_%.*s = %sok_p_%.*s;\n", pointer_type(p->type), len, p->name.s, pointer_cast(p->type), len, p->name.s);
        printf("    (void)ok_%c_%.*s;\n", is_state(p->type) ? 'p' : 'v', len, p->name.s);
        if (is_buffer(p->type)) printf("    (void)ok_n_%.*s;\n", len, p->name.s);
    }
    for (int i = 0; i < f->params.count; i++) { /* as for every handle that comes from C */
        const Member *p = member(&f->params, i);
        if (is_handle(p->type) && !p->type->nullable) printf("    if (ok_v_%.*s == NULL) return %s;\n", (int)p->name.len, p->name.s, statuses[ST_HOST].name);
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
    if (used.arrays && used.status[ST_INDEX]) printf("                : status == %s ? \"%s\"\n", statuses[ST_INDEX].name, status_text(ST_INDEX));
    if (used.status[ST_NARROW] && (used.helper[H_F32_FROM_BITS] || used.arrays))
        printf("                : status == %s ? \"%s\"\n", statuses[ST_NARROW].name, status_text(ST_NARROW));
    for (int i = ST_STEP; i < NSTATUSES; i++) /* those before it need a file, or a buffer: this function has none from outside */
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

/* GCC 14 to 16 have an error (PR tree-optimization/126313) that can drop the first of two tests with the same way out, if the
 * second one compares with a value that is 0 or 1 only where the first one holds: "the buffer is not empty", then the index
 * min(1, len(x) - 1). The function then reads or writes in front of an empty buffer and returns OK_OK. With arithmetic that wraps
 * they do not do that, and the C here has no other use for these options: it never overflows. Who builds the C may not know any of
 * this, so the file says it itself. Never in a header: there it would reach the C that includes it. With -DOK_NO_GCC_WRAPV
 * it is off, for tests. See "GCC 14 to 16" in the guide, and tests/v8/toolchain.py, which shows the error.
 * It stands before the C headers of the program, so that it reaches their inline functions, and GCC can put these into the functions
 * here, which needs the same options in both; and once more behind them, because a header can switch the options off. */
static void print_gcc_wrapv(void) {
    puts("#if defined(__GNUC__) && !defined(__clang__) && !defined(__INTEL_COMPILER) && __GNUC__ >= 14 && __GNUC__ <= 16 && !defined(OK_NO_GCC_WRAPV)\n"
         "#pragma GCC optimize (\"wrapv\", \"wrapv-pointer\") /* GCC PR 126313: these versions can drop a bounds test otherwise */\n"
         "#endif\n");
}

static void emit_file(void) {
    bool borrowed = false;
    for (int i = 0; i < records.count; i++)
        if (has_float(&record_at(i)->fields)) used.floats = true;
    for (int i = 0; i < fns.count; i++) {
        Fn *f = fn_at(i);
        if (f->external) continue;
        if (has_borrowed(f)) borrowed = true;
        if (!f->host && has_handle(f, false)) used.status[ST_HOST] = true;
        if (has_float(&f->params) || is_float(f->ret)) used.floats = true;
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
    if (used.floats) puts("#include <float.h>");
    if (used.math) puts("#include <math.h>");
    printf("#include <inttypes.h>\n#include <stdbool.h>\n%s#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n\n", nstates || c_types ? "#include <stddef.h>\n" : "");
    print_gcc_wrapv();
    if (includes.count > 0) {
        print_includes();
        print_gcc_wrapv();
    }
    if (used.floats) print_float_guards();
    puts("#define OK_OK 0\n#define OK_OVERFLOW 1\n#define OK_DIV_ZERO 2");
    bool more = false; /* than overflow and division by zero */
    for (int i = ST_INDEX; i < NSTATUSES; i++) {
        if (!used.status[i]) continue;
        const int n = printf("#define %s %d", statuses[i].name, i);
        printf("%*s/* %s */\n", 22 - n, "", status_text(i));
        more = true;
    }
    puts("");
    if (files) puts("_Static_assert(sizeof(off_t) == 8, \"OkLang needs 64-bit file offsets\");\n");
    for (int h = 0; h < NHELPERS; h++)
        if (used.helper[h]) print_helper((Helper)h);
    print_records();
    print_clears();
    print_host();
    print_tables();
    puts(fns.count == 1 ? "/* The function itself. Returns OK_OK and stores the result in *ok_out, or"
                        : "/* The functions. Each returns OK_OK and stores the result in *ok_out, or");
    printf("%s%s */\n", more ? nstates ? " * returns another OK_ code and leaves *ok_out untouched; elements, fields and\n"
                                        " * file data written before that stay written. ok_n_ is a length in elements."
                              : " * returns another OK_ code and leaves *ok_out untouched; elements and file\n"
                              " * data written before that stay written. ok_n_ is a length in elements."
                            : " * returns OK_OVERFLOW / OK_DIV_ZERO and leaves *ok_out untouched.", no_result_note(false));
    for (int i = 0; i < fns.count; i++) {
        if (fn_at(i)->host || fn_at(i)->external) continue;
        if (i > 0) puts("");
        print_function(fn_at(i));
    }
    if (has_host())
        puts("\n/* No command-line wrapper: only native code can define the host functions. */");
    else if (nexternal > 0)
        puts("\n/* No command-line wrapper: only native code has the C functions that the program calls. */");
    else if (has_handle(fn, true))
        puts("\n/* No command-line wrapper: only native code can pass handles. */");
    else if (has_state(fn))
        puts("\n/* No command-line wrapper: only native code can pass states. */");
    else if (has_typed_buffer(fn))
        puts("\n/* No command-line wrapper: only native code can pass buffers. */");
    else if (has_borrowed(fn))
        puts("\n/* No command-line wrapper: only native code can pass Bytes, Samples and File. */");
    else if (has_record(fn))
        puts("\n/* No command-line wrapper: only native code can pass and receive records. */");
    else if (has_float(&fn->params) || is_float(fn->ret))
        puts("\n/* No command-line wrapper: only native code can pass and receive F32 and F64. */");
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
