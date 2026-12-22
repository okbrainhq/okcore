/* Differential tests and paired timings for the systems tasks. See MEASURE.md.
 *   runner test TASK c|ok DIR SEED
 *   runner perf TASK DIR RAWFILE ROUNDS CPU
 * TASK: audio, image, disk. DIR: an existing private directory for scratch files.
 * Exit: 0 pass, 1 a check failed, 2 setup problem.
 *
 * The code under test always runs in a forked child that holds no file
 * descriptors except the task's scratch files and may make no system calls
 * except positional reads/writes and syncs on them. Results come back through
 * shared memory and are judged by the parent. */
#ifdef OK_PROTOS
/* Forced in front of emitted C by run.sh: a wrong ABI is then a compile error.
 * No #include here, so the emitted file's own feature macros still apply. */
int ok_fn_mix(__INT16_TYPE__ *, __INT64_TYPE__, __INT16_TYPE__ *, __INT64_TYPE__,
              __INT16_TYPE__ *, __INT64_TYPE__, __INT64_TYPE__ *);
int ok_fn_shrink(__UINT8_TYPE__ *, __INT64_TYPE__, __UINT8_TYPE__ *, __INT64_TYPE__,
                 __INT64_TYPE__, __INT64_TYPE__, __INT64_TYPE__ *);
int ok_fn_copy(int, int, __UINT8_TYPE__ *, __INT64_TYPE__, __INT64_TYPE__, __INT64_TYPE__,
               __INT64_TYPE__ *);
#else
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef int mix_fn(int16_t *, int64_t, int16_t *, int64_t, int16_t *, int64_t, int64_t *);
typedef int shrink_fn(uint8_t *, int64_t, uint8_t *, int64_t, int64_t, int64_t, int64_t *);
typedef int copy_fn(int, int, uint8_t *, int64_t, int64_t, int64_t, int64_t *);
/* Weak: each task is linked and run separately. c2_* is a second copy of the
 * C reference, timed as a control. */
extern mix_fn c_fn_mix __attribute__((weak)), c2_fn_mix __attribute__((weak)), ok_fn_mix __attribute__((weak));
extern shrink_fn c_fn_shrink __attribute__((weak)), c2_fn_shrink __attribute__((weak)), ok_fn_shrink __attribute__((weak));
extern copy_fn c_fn_copy __attribute__((weak)), c2_fn_copy __attribute__((weak)), ok_fn_copy __attribute__((weak));

static mix_fn *mix;
static shrink_fn *shrink;
static copy_fn *copy;
static const char *dir;

static _Noreturn void die(const char *what) {
    fprintf(stderr, "runner: %s: %s\n", what, strerror(errno));
    exit(2);
}

static uint64_t rng;
static uint64_t rnd(void) { /* splitmix64 */
    uint64_t z = (rng += 0x9E3779B97F4A7C15u);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
    return z ^ (z >> 31);
}
static int64_t below(int64_t n) { return (int64_t)(rnd() % (uint64_t)n); }

/* ---- I/O interposer: the linked code's pread/pwrite/fsync land here ---- */

enum { NONE, FAIL_IO, SHORT, INTR };
struct op { char op; int fd; int64_t off, n; };
#define MAXOPS 8192
struct shared {
    int done, rc;
    int64_t out;
    /* fault plan: the at-th read ('R') or write ('W'), or the sync ('S') */
    char fop;
    int kind, at, arg, fake_sync, seen[2];
    int nops;
    struct op ops[MAXOPS];
    /* perf */
    long reps;
    int bad;
    int64_t ns[256][3];
};
static struct shared *sh;
static struct shared *plan; /* non-NULL only inside a disk test child */
static int sync_off;        /* perf only: time the copy without the device */

static void record(char op, int fd, int64_t off, int64_t n) {
    if (plan->nops < MAXOPS) plan->ops[plan->nops] = (struct op){op, fd, off, n};
    plan->nops++;
}
static ssize_t xfer(char op, int fd, void *buf, size_t n, off_t off) {
    long nr = op == 'R' ? SYS_pread64 : SYS_pwrite64;
    if (!plan) return syscall(nr, fd, buf, n, off);
    int *seen = &plan->seen[op == 'W'], hit = plan->fop == op && plan->at == *seen;
    if (hit && plan->kind == INTR && plan->arg > 0) {
        plan->arg--;
        errno = EINTR;
        return -1;
    }
    ++*seen;
    record(op, fd, off, (int64_t)n);
    if (hit && plan->kind == FAIL_IO) {
        errno = op == 'R' ? EIO : ENOSPC;
        return -1;
    }
    if (hit && plan->kind == SHORT && (size_t)plan->arg < n) n = (size_t)plan->arg;
    return syscall(nr, fd, buf, n, off);
}
static int flush(long nr, int fd) {
    if (!plan) return sync_off ? 0 : (int)syscall(nr, fd);
    record('S', fd, 0, 0);
    if (plan->fop == 'S') {
        errno = EIO;
        return -1;
    }
    return plan->fake_sync && fd >= 0 ? 0 : (int)syscall(nr, fd);
}
ssize_t pread(int fd, void *b, size_t n, off_t o) { return xfer('R', fd, b, n, o); }
ssize_t pread64(int fd, void *b, size_t n, off64_t o) { return xfer('R', fd, b, n, o); }
ssize_t pwrite(int fd, const void *b, size_t n, off_t o) { return xfer('W', fd, (void *)(uintptr_t)b, n, o); }
ssize_t pwrite64(int fd, const void *b, size_t n, off64_t o) { return xfer('W', fd, (void *)(uintptr_t)b, n, o); }
int fsync(int fd) { return flush(SYS_fsync, fd); }
int fdatasync(int fd) { return flush(SYS_fdatasync, fd); }

/* ---- child isolation ---- */

#if defined __x86_64__
#define ARCH AUDIT_ARCH_X86_64
#elif defined __aarch64__
#define ARCH AUDIT_ARCH_AARCH64
#else
#error "add the seccomp architecture"
#endif

/* Drop every descriptor except two, then every system call except these. */
static void lockdown(int a, int b) {
    if (a > b) { int t = a; a = b; b = t; }
    int from = 0, bad = 0;
    for (int i = 0; i < 2; i++) {
        int keep = i ? b : a;
        if (keep < from) continue;
        if (keep > from) bad |= close_range((unsigned)from, (unsigned)keep - 1, 0);
        from = keep + 1;
    }
    bad |= close_range((unsigned)from, ~0u, 0);
    static const int allowed[] = {SYS_pread64, SYS_pwrite64, SYS_fsync, SYS_fdatasync,
                                  SYS_clock_gettime, SYS_exit_group};
    enum { N = sizeof allowed / sizeof *allowed };
    struct sock_filter f[N + 5];
    int n = 0;
    f[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
    f[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, ARCH, 0, N + 1);
    f[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
    for (int i = 0; i < N; i++)
        f[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)allowed[i],
                                              (unsigned char)(N - i), 0);
    f[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
    f[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    struct sock_fprog p = {(unsigned short)n, f};
    if (bad || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p))
        _exit(99);
}

/* Run body in a child. Returns 0, or -1 with a reason in why. */
static char why[160];
static int timeouts;
static int in_child(void (*body)(void *), void *arg, int seconds) {
    sh->done = 0;
    fflush(NULL);
    pid_t parent = getpid(), pid = fork();
    if (pid < 0) die("fork");
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) _exit(99);
        struct rlimit none = {0, 0}, cpu = {(rlim_t)seconds + 1, (rlim_t)seconds + 1}, file = {1 << 26, 1 << 26};
        setrlimit(RLIMIT_CORE, &none);
        setrlimit(RLIMIT_CPU, &cpu);
        /* The sparse test file is larger, but it is only read. */
        setrlimit(RLIMIT_FSIZE, &file);
        body(arg);
        sh->done = 1;
        _exit(0);
    }
    int st, late = 0, fd = (int)syscall(SYS_pidfd_open, pid, 0);
    struct pollfd p = {fd, POLLIN, 0};
    if (fd < 0) { kill(pid, SIGKILL); die("pidfd_open"); }
    int r;
    while ((r = poll(&p, 1, seconds * 1000)) < 0 && errno == EINTR) {}
    if (r <= 0) { late = 1; kill(pid, SIGKILL); }
    close(fd);
    while (waitpid(pid, &st, 0) < 0) if (errno != EINTR) die("waitpid");
    if (late) { timeouts++; snprintf(why, sizeof why, "timeout after %d s", seconds); return -1; }
    if (WIFEXITED(st) && WEXITSTATUS(st) == 99) { errno = 0; die("could not isolate the child"); }
    if (WIFSIGNALED(st)) {
        int s = WTERMSIG(st);
        snprintf(why, sizeof why, "killed by signal %d (%s)", s,
                 s == SIGSYS ? "forbidden system call" : s == SIGSEGV || s == SIGBUS ? "access outside its buffers"
                                                                                    : strsignal(s));
        return -1;
    }
    if (!sh->done) { snprintf(why, sizeof why, "exited early"); return -1; }
    return 0;
}

/* ---- guarded buffers: a no-access page on both sides, canaries in the slack ---- */

struct buf { uint8_t *map, *p, *orig; size_t room, n; };
#define PAGE 4096u
static uint8_t canary(size_t i) { return (uint8_t)(0xA5 ^ (i * 29)); }

static struct buf guarded(int64_t bytes, int at_end) {
    struct buf b = {.n = (size_t)bytes};
    b.room = (b.n + PAGE + PAGE - 1) / PAGE * PAGE; /* always at least 1 page of slack */
    b.map = mmap(NULL, b.room + 2 * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    b.orig = malloc(b.n + 1);
    if (b.map == MAP_FAILED || !b.orig || mprotect(b.map, PAGE, PROT_NONE) ||
        mprotect(b.map + PAGE + b.room, PAGE, PROT_NONE)) die("mmap");
    for (size_t i = 0; i < b.room; i++) b.map[PAGE + i] = canary(i);
    b.p = b.map + PAGE + (at_end ? b.room - b.n : 0);
    return b;
}
static void keep(struct buf *b) { memcpy(b->orig, b->p, b->n); }
static int slack_ok(const struct buf *b) {
    const uint8_t *base = b->map + PAGE;
    size_t lo = (size_t)(b->p - base);
    for (size_t i = 0; i < b->room; i++)
        if ((i < lo || i >= lo + b->n) && base[i] != canary(i)) return 0;
    return 1;
}
static void drop(struct buf *b) { munmap(b->map, b->room + 2 * PAGE); free(b->orig); }

/* ---- verdicts ---- */

static int passed, total, shown;
static void verdict(const char *name, const char *problem) {
    total++;
    if (!problem) { passed++; return; }
    if (shown++ < 8) printf("  FAIL %s: %s\n", name, problem);
}
static int stop(void) { return timeouts >= 3; } /* a hanging function gets three chances */

static const char *check_result(int64_t want) {
    static char m[200];
    if (sh->rc != 0) snprintf(m, sizeof m, "runtime trap %d, expected result %" PRId64, sh->rc, want);
    else if (sh->out != want) snprintf(m, sizeof m, "result %" PRId64 ", expected %" PRId64, sh->out, want);
    else return NULL;
    return m;
}
static const char *first_diff(const char *what, const uint8_t *got, const uint8_t *want, size_t n, int width) {
    static char m[200];
    for (size_t i = 0; i < n; i++) {
        if (got[i] == want[i]) continue;
        size_t e = i / (size_t)width;
        int g = got[i], w = want[i];
        if (width == 2) {
            int16_t a, b;
            memcpy(&a, got + 2 * e, 2);
            memcpy(&b, want + 2 * e, 2);
            g = a; w = b;
        }
        snprintf(m, sizeof m, "%s[%zu] is %d, expected %d", what, e, g, w);
        return m;
    }
    return NULL;
}

/* ---- audio ---- */

struct mix_case { struct buf a, b, d; };
static void mix_body(void *arg) {
    struct mix_case *c = arg;
    lockdown(-1, -1);
    sh->rc = mix((int16_t *)(void *)c->a.p, (int64_t)c->a.n / 2, (int16_t *)(void *)c->b.p, (int64_t)c->b.n / 2,
                 (int16_t *)(void *)c->d.p, (int64_t)c->d.n / 2, &sh->out);
}
static int16_t mix_one(int64_t a, int64_t b) {
    int64_t s = 3 * a + 2 * b, q = s < 0 ? -(-s / 4) : s / 4;
    return (int16_t)(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
}
enum { RANDOM, EXTREME, SMALL, EVERY_SUM };
static const int16_t extremes[] = {-32768, -32767, -2, -1, 0, 1, 2, 32766, 32767};
#define SUMS (5 * 65535 + 1) /* 3a+2b spans -163840..163835 */
static void test_mix(const char *name, int64_t na, int64_t nb, int64_t nd, int fill, int at_end) {
    if (stop()) return;
    struct mix_case c = {guarded(2 * na, at_end), guarded(2 * nb, at_end), guarded(2 * nd, at_end)};
    int16_t *a = (void *)c.a.p, *b = (void *)c.b.p, *d = (void *)c.d.p;
    for (int64_t i = 0; i < na || i < nb; i++) {
        int64_t x, y;
        if (fill == EVERY_SUM) { /* some a, b in range with 3a+2b == s, for every such s */
            int64_t s = -163840 + i;
            x = s / 5;
            if ((s - 3 * x) & 1) x += x > 0 ? -1 : 1;
            y = (s - 3 * x) / 2;
            if (y > 32767) { x += 2; y -= 3; }
            if (y < -32768) { x -= 2; y += 3; }
            if (x < -32768 || x > 32767 || y < -32768 || y > 32767) x = y = 0; /* s is unreachable */
        } else if (fill == EXTREME) {
            x = extremes[below(9)]; y = extremes[below(9)];
        } else if (fill == SMALL) {
            x = below(17) - 8; y = below(17) - 8;
        } else {
            x = (int16_t)rnd(); y = (int16_t)rnd();
        }
        if (i < na) a[i] = (int16_t)x;
        if (i < nb) b[i] = (int16_t)y;
    }
    for (int64_t i = 0; i < nd; i++) d[i] = (int16_t)rnd();
    keep(&c.a); keep(&c.b); keep(&c.d);
    int64_t want = na == nb && nb == nd ? na : -1;
    if (want > 0)
        for (int64_t i = 0; i < na; i++) {
            int16_t v = mix_one(a[i], b[i]);
            memcpy(c.d.orig + 2 * i, &v, 2);
        }
    const char *bad = in_child(mix_body, &c, 10) ? why : check_result(want);
    if (!bad) bad = first_diff("dst", c.d.p, c.d.orig, c.d.n, 2);
    if (!bad) bad = first_diff("a (input)", c.a.p, c.a.orig, c.a.n, 2);
    if (!bad) bad = first_diff("b (input)", c.b.p, c.b.orig, c.b.n, 2);
    if (!bad && !(slack_ok(&c.a) && slack_ok(&c.b) && slack_ok(&c.d))) bad = "wrote outside a buffer";
    char full[200];
    snprintf(full, sizeof full, "%s (a %" PRId64 ", b %" PRId64 ", dst %" PRId64 " samples)", name, na, nb, nd);
    verdict(full, bad);
    drop(&c.a); drop(&c.b); drop(&c.d);
}
static void test_audio(void) {
    test_mix("empty", 0, 0, 0, RANDOM, 1);
    static const int8_t bad[][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {8, 8, 7}, {8, 8, 9}, {8, 7, 8},
                                    {8, 9, 8}, {7, 8, 8}, {9, 8, 8}, {8, 8, 0}, {1, 2, 3}, {7, 8, 7}};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        for (int e = 0; e < 2; e++) test_mix("unequal lengths", bad[i][0], bad[i][1], bad[i][2], RANDOM, e);
    for (int64_t n = 1; n <= 35; n++) test_mix("short", n, n, n, n % 3 ? EXTREME : RANDOM, n & 1);
    test_mix("every value of 3a+2b", SUMS, SUMS, SUMS, EVERY_SUM, 1);
    test_mix("rounding near zero", 4096, 4096, 4096, SMALL, 0);
    test_mix("saturation", 4096, 4096, 4096, EXTREME, 1);
    test_mix("large", 300000, 300000, 300000, RANDOM, 0);
    for (int i = 0; i < 200; i++) {
        int64_t n = below(3000), x[3] = {n, n, n};
        if (i % 8 == 0) x[below(3)] = below(3000);
        test_mix("random", x[0], x[1], x[2], (int)below(3), i & 1);
    }
}

/* ---- image ---- */

struct shrink_case { struct buf s, d; int64_t w, h; };
static void shrink_body(void *arg) {
    struct shrink_case *c = arg;
    lockdown(-1, -1);
    sh->rc = shrink(c->s.p, (int64_t)c->s.n, c->d.p, (int64_t)c->d.n, c->w, c->h, &sh->out);
}
static void shrink_model(const uint8_t *s, uint8_t *d, int64_t w, int64_t h) {
    for (int64_t y = 0; y < h / 2; y++)
        for (int64_t x = 0; x < w / 2; x++)
            for (int64_t k = 0; k < 3; k++) {
                int sum = 0;
                for (int64_t j = 0; j < 2; j++)
                    for (int64_t i = 0; i < 2; i++) sum += s[((2 * y + j) * w + 2 * x + i) * 3 + k];
                d[(y * (w / 2) + x) * 3 + k] = (uint8_t)((sum + 2) / 4);
            }
}
/* ns, nd < 0: use the exact length for w x h. */
static void test_shrink(const char *name, int64_t w, int64_t h, int64_t ns, int64_t nd, int fill, int at_end) {
    if (stop()) return;
    int dims = w >= 0 && h >= 0 && w <= 32768 && h <= 32768;
    int64_t es = dims ? w * h * 3 : 0, ed = dims ? (w / 2) * (h / 2) * 3 : 0;
    if (ns < 0) ns = es;
    if (nd < 0) nd = ed;
    struct shrink_case c = {guarded(ns, at_end), guarded(nd, at_end), w, h};
    for (int64_t i = 0; i < ns; i++) c.s.p[i] = (uint8_t)(fill == EXTREME ? (rnd() & 1 ? 255 : 0) : fill == SMALL ? below(4) : (int64_t)rnd());
    for (int64_t i = 0; i < nd; i++) c.d.p[i] = (uint8_t)rnd();
    if (fill == EVERY_SUM) /* w x 2: tile x sums to x % 1021 in every channel */
        for (int64_t x = 0; x < w / 2; x++)
            for (int t = 0; t < 4; t++)
                for (int k = 0; k < 3; k++) {
                    int64_t left = (x + 340 * k) % 1021 - 255 * t;
                    c.s.p[((t / 2) * w + 2 * x + t % 2) * 3 + k] = (uint8_t)(left < 0 ? 0 : left > 255 ? 255 : left);
                }
    keep(&c.s); keep(&c.d);
    int64_t want = dims && ns == es && nd == ed ? ed : -1;
    if (want > 0) shrink_model(c.s.p, c.d.orig, w, h);
    const char *bad = in_child(shrink_body, &c, 10) ? why : check_result(want);
    if (!bad) bad = first_diff("dst", c.d.p, c.d.orig, c.d.n, 1);
    if (!bad) bad = first_diff("src (input)", c.s.p, c.s.orig, c.s.n, 1);
    if (!bad && !(slack_ok(&c.s) && slack_ok(&c.d))) bad = "wrote outside a buffer";
    char full[200];
    snprintf(full, sizeof full, "%s (%" PRId64 " x %" PRId64 ", src %" PRId64 ", dst %" PRId64 " bytes)", name, w, h, ns, nd);
    verdict(full, bad);
    drop(&c.s); drop(&c.d);
}
static void test_image(void) {
    for (int64_t w = 0; w <= 7; w++)
        for (int64_t h = 0; h <= 7; h++) test_shrink("tiny", w, h, -1, -1, w & 1 ? EXTREME : RANDOM, (int)((w + h) & 1));
    test_shrink("every tile sum", 2042, 2, -1, -1, EVERY_SUM, 1);
    static const int64_t wide[][2] = {{32768, 2}, {2, 32768}, {32767, 3}, {3, 32767}, {32768, 1}, {1, 32768}, {32768, 0}, {0, 32768}};
    for (size_t i = 0; i < 8; i++) test_shrink("largest dimension", wide[i][0], wide[i][1], -1, -1, RANDOM, 1);
    /* Out of range. Zero lengths, or lengths equal to the (wrapped) products, must not be accepted. */
    static const int64_t big[][4] = {
        {32769, 0, 0, 0}, {0, 32769, 0, 0}, {32769, 1, 98307, 0}, {1, 32769, 98307, 0}, {32770, 2, 196620, 49155},
        {-1, 0, 0, 0}, {0, -1, 0, 0}, {-2, -2, 12, 3}, {-2, 2, 0, 0}, {2, -2, 0, 0}, {-1, -1, 3, 0},
        {INT64_C(1) << 62, 4, 0, 0}, {4, INT64_C(1) << 62, 0, 0}, {INT64_C(1) << 32, INT64_C(1) << 32, 0, 0},
        {INT64_MAX, INT64_MAX, 3, 3}, {INT64_MAX, 1, 0, 0}, {INT64_MAX, 0, 0, 0}, {INT64_MIN, INT64_MIN, 0, 0},
        {INT64_MIN, 0, 0, 0}, {0, INT64_MIN, 0, 0}, {INT64_MIN, -1, 0, 0}};
    for (size_t i = 0; i < sizeof big / sizeof *big; i++)
        test_shrink("dimension out of range", big[i][0], big[i][1], big[i][2], big[i][3], RANDOM, 1);
    static const int64_t len[][4] = {
        {4, 4, 47, 12}, {4, 4, 49, 12}, {4, 4, 48, 11}, {4, 4, 48, 13}, {4, 4, 0, 12}, {4, 4, 48, 0}, {4, 4, 48, 48},
        {4, 4, 16, 4}, {5, 5, 75, 27}, {5, 5, 48, 12}, {1, 1, 3, 3}, {1, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}, {3, 2, 18, 9}};
    for (size_t i = 0; i < sizeof len / sizeof *len; i++)
        test_shrink("wrong length", len[i][0], len[i][1], len[i][2], len[i][3], RANDOM, (int)(i & 1));
    test_shrink("large", 1201, 803, -1, -1, RANDOM, 0);
    for (int i = 0; i < 200; i++) {
        int64_t w = below(90), h = below(90), ns = -1, nd = -1;
        if (i % 8 == 0) ns = below(w * h * 3 + 9);
        if (i % 8 == 4) nd = below(w * h + 9);
        test_shrink("random", w, h, ns, nd, (int)below(3), i & 1);
    }
}

/* ---- disk ---- */

struct copy_case {
    const char *name;
    int64_t in_base, in_len;          /* input: a hole of in_base bytes, then in_len random bytes */
    int64_t out_len, scratch, start, count;
    char fop; int kind, at, arg;      /* injected fault */
    char bad_in, bad_out;             /* 0, 'x': fd -1, 'm': opened in the wrong mode */
    int fake_sync;
    int infd, outfd;
    struct buf s;
};
static int make(const char *name, const uint8_t *data, int64_t base, int64_t n) {
    char path[4096];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    int fd = open(path, O_CREAT | O_EXCL | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) die(path);
    if (ftruncate(fd, base + n)) die("ftruncate");
    for (int64_t k = 0; k < n;) {
        ssize_t r = pwrite(fd, data + k, (size_t)(n - k), base + k);
        if (r <= 0) die("write scratch file");
        k += r;
    }
    return fd;
}
/* A separate descriptor with only the access the task needs. */
static int reopen(const char *name, int flags) {
    char path[4096];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    int fd = open(path, flags | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) die(path);
    return fd;
}
static void unmake(const char *name) {
    char path[4096];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    if (unlink(path)) die(path);
}
static void copy_body(void *arg) {
    struct copy_case *c = arg;
    plan = sh;
    lockdown(c->infd, c->outfd);
    sh->rc = copy(c->infd, c->outfd, c->s.p, c->scratch, c->start, c->count, &sh->out);
}
static void test_copy(struct copy_case c) {
    if (stop()) return;
    uint8_t *in = malloc((size_t)c.in_len + 1), *out = malloc((size_t)(c.out_len + (c.count > 0 && c.count < 1 << 24 ? c.count : 0)) + 1);
    static struct op want_ops[MAXOPS];
    if (!in || !out) die("malloc");
    for (int64_t i = 0; i < c.in_len; i++) in[i] = (uint8_t)rnd();
    for (int64_t i = 0; i < c.out_len; i++) out[i] = (uint8_t)rnd();
    int inrw = make("in", in, c.in_base, c.in_len), outrw = make("out", out, 0, c.out_len);
    c.infd = c.bad_in == 'x' ? -1 : reopen("in", c.bad_in ? O_WRONLY : O_RDONLY);
    c.outfd = c.bad_out == 'x' ? -1 : reopen("out", c.bad_out ? O_RDONLY : O_WRONLY);
    c.s = guarded(c.scratch, (int)(rnd() & 1));

    /* Model: expected result, calls and output file. */
    int64_t want, size = c.out_len, in_size = c.in_base + c.in_len;
    int nops = 0;
    if (c.start < 0 || c.count < 0 || c.start > INT64_MAX - c.count || c.scratch == 0) {
        want = -1;
    } else {
        want = c.count;
        int k = 0;
        for (int64_t pos = 0; pos < c.count; k++) {
            int64_t n = c.count - pos < c.scratch ? c.count - pos : c.scratch, off = c.start + pos;
            int64_t got = off >= in_size ? 0 : in_size - off < n ? in_size - off : n;
            if (nops + 3 > MAXOPS) { errno = E2BIG; die("test case too long"); }
            want_ops[nops++] = (struct op){'R', c.infd, off, n};
            if (c.bad_in || (c.fop == 'R' && c.at == k && (c.kind == FAIL_IO || (c.kind == SHORT && c.arg < n)))) got = -1;
            if (got != n) { want = -2; break; }
            int64_t put = n;
            want_ops[nops++] = (struct op){'W', c.outfd, pos, n};
            if (c.bad_out || (c.fop == 'W' && c.at == k && c.kind == FAIL_IO)) put = 0;
            if (c.fop == 'W' && c.at == k && c.kind == SHORT && c.arg < n) put = c.arg;
            for (int64_t i = 0; i < put; i++) out[pos + i] = off + i < c.in_base ? 0 : in[off + i - c.in_base];
            if (pos + put > size) size = pos + put;
            if (put != n) { want = -2; break; }
            pos += n;
        }
        if (want >= 0) {
            want_ops[nops++] = (struct op){'S', c.outfd, 0, 0};
            if (c.fop == 'S' || c.bad_out == 'x') want = -3;
        }
    }

    sh->fop = c.fop; sh->kind = c.kind; sh->at = c.at; sh->arg = c.arg; sh->fake_sync = c.fake_sync;
    sh->seen[0] = sh->seen[1] = sh->nops = 0;
    static char m[300];
    const char *bad = in_child(copy_body, &c, 10) ? why : check_result(want);
    for (int i = 0; !bad && i < nops && i < sh->nops; i++) {
        struct op g = sh->ops[i], w = want_ops[i];
        if (g.op != w.op || g.fd != w.fd || g.off != w.off || g.n != w.n) {
            snprintf(m, sizeof m, "I/O call %d is %c %s offset %" PRId64 " count %" PRId64 ", expected %c %s offset %" PRId64 " count %" PRId64,
                     i, g.op, g.fd == c.infd ? "input" : "output", g.off, g.n, w.op, w.op == 'R' ? "input" : "output", w.off, w.n);
            bad = m;
        }
    }
    if (!bad && sh->nops != nops) {
        snprintf(m, sizeof m, "%d I/O calls, expected %d (R read, W write, S sync; last expected %c)", sh->nops, nops, nops ? want_ops[nops - 1].op : '-');
        bad = m;
    }
    if (!bad && !slack_ok(&c.s)) bad = "wrote outside scratch";
    if (!bad) {
        struct stat st;
        uint8_t *now = malloc((size_t)size + 1);
        if (fstat(outrw, &st) || !now) die("read back");
        if (st.st_size != size) {
            snprintf(m, sizeof m, "output file is %" PRId64 " bytes, expected %" PRId64, (int64_t)st.st_size, size);
            bad = m;
        } else {
            for (int64_t k = 0; k < size;) {
                ssize_t r = pread(outrw, now + k, (size_t)(size - k), k);
                if (r <= 0) die("read back");
                k += r;
            }
            bad = first_diff("output file", now, out, (size_t)size, 1);
        }
        free(now);
    }
    char full[300];
    snprintf(full, sizeof full, "%s (input %" PRId64 " bytes, scratch %" PRId64 ", start %" PRId64 ", count %" PRId64 "%s)", c.name,
             in_size, c.scratch, c.start, c.count, c.fop ? ", injected fault" : "");
    verdict(full, bad);
    drop(&c.s);
    close(inrw); close(outrw);
    if (c.infd >= 0) close(c.infd);
    if (c.outfd >= 0) close(c.outfd);
    unmake("in"); unmake("out");
    free(in); free(out);
}
#define COPY(...) test_copy((struct copy_case){__VA_ARGS__})
static void test_disk(void) {
    const int64_t G5 = INT64_C(5) << 30;
    COPY("whole file", .in_len = 10000, .scratch = 4096, .count = 10000);
    COPY("exact chunks", .in_len = 8192, .scratch = 4096, .count = 8192);
    COPY("scratch larger than count", .in_len = 100, .scratch = 4096, .count = 100);
    COPY("scratch of one byte", .in_len = 50, .out_len = 60, .scratch = 1, .start = 3, .count = 40);
    COPY("middle, output keeps its tail", .in_len = 9000, .out_len = 9999, .scratch = 1000, .start = 1234, .count = 5678);
    COPY("up to end of input", .in_len = 5000, .scratch = 512, .start = 4999, .count = 1);
    COPY("start beyond 4 GiB (sparse input)", .in_base = G5, .in_len = 9000, .scratch = 4096, .start = G5 - 100, .count = 9100);
    COPY("count 0 still syncs", .in_len = 10, .out_len = 20, .scratch = 8, .start = 5);
    COPY("count 0, empty files", .scratch = 1);
    COPY("count 0 at the largest start", .in_len = 10, .out_len = 5, .scratch = 8, .start = INT64_MAX);
    COPY("negative start", .in_len = 10, .out_len = 5, .scratch = 8, .start = -1, .count = 5);
    COPY("negative count", .in_len = 10, .out_len = 5, .scratch = 8, .count = -1);
    COPY("both negative", .in_len = 10, .out_len = 5, .scratch = 8, .start = INT64_MIN, .count = INT64_MIN);
    COPY("start+count overflows by 1", .in_len = 10, .out_len = 5, .scratch = 8, .start = INT64_MAX, .count = 1);
    COPY("start+count overflows", .in_len = 10, .out_len = 5, .scratch = 8, .start = INT64_MAX, .count = INT64_MAX);
    COPY("empty scratch", .in_len = 10, .out_len = 5, .count = 5);
    COPY("empty scratch, count 0", .in_len = 10, .out_len = 5);
    COPY("empty scratch, negative count", .in_len = 10, .out_len = 5, .count = -5);
    COPY("largest start+count", .in_len = 10, .out_len = 5, .scratch = 8, .start = INT64_MAX - 1, .count = 1);
    COPY("largest count", .in_len = 20, .out_len = 5, .scratch = 8, .start = 20, .count = INT64_MAX - 20);
    COPY("start at end of input", .in_len = 10, .out_len = 5, .scratch = 8, .start = 10, .count = 1);
    COPY("input ends in the first chunk", .in_len = 10, .out_len = 5, .scratch = 8, .start = 5, .count = 8);
    COPY("input ends in a later chunk", .in_len = 1000, .out_len = 2000, .scratch = 300, .count = 1001);
    COPY("input ends between chunks", .in_len = 900, .out_len = 2000, .scratch = 300, .count = 901);
    COPY("input fd -1", .in_len = 10, .out_len = 5, .scratch = 8, .count = 5, .bad_in = 'x');
    COPY("input fd not readable", .in_len = 10, .out_len = 5, .scratch = 8, .count = 5, .bad_in = 'm');
    COPY("output fd -1", .in_len = 10, .out_len = 5, .scratch = 8, .count = 5, .bad_out = 'x');
    COPY("output fd -1, count 0", .in_len = 10, .out_len = 5, .scratch = 8, .bad_out = 'x');
    COPY("output fd not writable", .in_len = 10, .out_len = 5, .scratch = 8, .count = 5, .bad_out = 'm');
    for (int at = 0; at < 3; at++) {
        COPY("read error", .in_len = 1000, .out_len = 40, .scratch = 300, .count = 900, .fop = 'R', .kind = FAIL_IO, .at = at);
        COPY("write error", .in_len = 1000, .out_len = 40, .scratch = 300, .count = 900, .fop = 'W', .kind = FAIL_IO, .at = at);
        COPY("interrupted read", .in_len = 1000, .out_len = 40, .scratch = 300, .count = 900, .fop = 'R', .kind = INTR, .at = at, .arg = 3);
        COPY("interrupted write", .in_len = 1000, .out_len = 40, .scratch = 300, .count = 900, .fop = 'W', .kind = INTR, .at = at, .arg = 3);
        for (int n = 0; n < 300; n += 299) {
            COPY("short read", .in_len = 1000, .out_len = 40, .scratch = 300, .count = 900, .fop = 'R', .kind = SHORT, .at = at, .arg = n);
            COPY("short write", .in_len = 1000, .out_len = 40, .scratch = 300, .count = 900, .fop = 'W', .kind = SHORT, .at = at, .arg = n);
        }
    }
    COPY("sync error", .in_len = 1000, .scratch = 300, .count = 900, .fop = 'S', .kind = FAIL_IO);
    COPY("sync error, count 0", .in_len = 1000, .scratch = 300, .fop = 'S', .kind = FAIL_IO);
    for (int i = 0; i < 200; i++) {
        static const int64_t sizes[] = {1, 2, 3, 7, 64, 511, 512, 4096};
        struct copy_case c = {.name = "random", .in_len = below(20000), .out_len = below(20000), .fake_sync = 1};
        c.scratch = i % 2 ? sizes[below(8)] : 1 + below(9000);
        c.start = below(c.in_len + 1);
        c.count = i % 10 == 0 ? below(20000) : below(c.in_len - c.start + 1);
        if (c.count > c.scratch * 1000) c.count = c.scratch * 1000;
        if (i % 3 == 0) {
            c.fop = "RW"[below(2)];
            c.kind = 1 + (int)below(3);
            c.at = (int)below(c.count / c.scratch + 1);
            c.arg = c.kind == INTR ? 1 + (int)below(4) : (int)below(c.scratch);
        }
        test_copy(c);
    }
}

/* ---- timing ---- */

enum { C, OK, C2 };
static const int orders[6][3] = {{C, OK, C2}, {OK, C, C2}, {C2, C, OK}, {C2, OK, C}, {C, C2, OK}, {OK, C2, C}};
struct work {
    const char *task, *name, *unit;
    int64_t x, y;  /* audio: samples; image: width, height; disk: bytes, scratch */
    int real_sync;
};
#define MIB (INT64_C(1) << 20)
static const struct work works[] = {
    {"audio", "mix 1024 samples (one block, L1)", "sample", 1024, 0, 0},
    {"audio", "mix 960000 samples (10 s stereo 48 kHz)", "sample", 960000, 0, 0},
    {"image", "shrink 640x480", "src pixel", 640, 480, 0},
    {"image", "shrink 4032x3024 (12 MP)", "src pixel", 4032, 3024, 0},
    {"disk", "copy 8 MiB, 4 KiB chunks, page cache, sync stubbed", "byte", 8 * MIB, 4096, 0},
    {"disk", "copy 8 MiB, 256 KiB chunks, page cache, sync stubbed", "byte", 8 * MIB, 256 * 1024, 0},
    {"disk", "copy 8 MiB, 256 KiB chunks, real sync", "byte", 8 * MIB, 256 * 1024, 1},
};
struct perf { const struct work *w; int rounds, infd, outfd; const uint8_t *image; };
#define STARTS 64 /* the input is this many pages longer than one copy */

static int64_t now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * INT64_C(1000000000) + t.tv_nsec;
}
/* Private, resident, 64-byte aligned, each at another page offset so that
 * buffers do not alias each other in the L1 cache. */
static uint8_t *room(int64_t n) {
    static int64_t calls;
    uint8_t *p = mmap(NULL, (size_t)n + PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (p == MAP_FAILED) _exit(98);
    return p + calls++ % 4 * 1088;
}
static void perf_body(void *arg) {
    static mix_fn *const mixes[] = {c_fn_mix, ok_fn_mix, c2_fn_mix};
    static shrink_fn *const shrinks[] = {c_fn_shrink, ok_fn_shrink, c2_fn_shrink};
    static copy_fn *const copies[] = {c_fn_copy, ok_fn_copy, c2_fn_copy};
    struct perf *p = arg;
    const struct work *w = p->w;
    uint8_t *s = NULL, *s2 = NULL, *d = NULL, *want = NULL;
    int64_t nd = 0, expect;
    if (*w->task == 'a') {
        nd = 2 * w->x; expect = w->x;
        s = room(nd); s2 = room(nd); d = room(nd); want = room(nd);
        /* Two triangle tones with noise; loud enough that a few percent of the output saturates. */
        int16_t *a = (void *)s, *b = (void *)s2, *e = (void *)want;
        for (int64_t i = 0; i < w->x; i++) {
            int64_t t = i % 218, u = i % 146;
            a[i] = (int16_t)((t < 109 ? t : 218 - t) * 480 - 26160 + below(4001) - 2000);
            b[i] = (int16_t)((u < 73 ? u : 146 - u) * 600 - 21900 + below(4001) - 2000);
            e[i] = mix_one(a[i], b[i]);
        }
    } else if (*w->task == 'i') {
        int64_t ns = w->x * w->y * 3;
        nd = expect = (w->x / 2) * (w->y / 2) * 3;
        s = room(ns); d = room(nd); want = room(nd);
        for (int64_t i = 0; i < ns; i++) s[i] = (uint8_t)(i / 96 + i / (w->x * 3) + below(24));
        shrink_model(s, want, w->x, w->y);
    } else {
        expect = w->x;
        s = room(w->y); d = room(w->x);
    }
    sync_off = !w->real_sync;
    lockdown(p->infd, p->outfd);
    long reps = 1, turn = 0;
    int64_t spent = 0;
    /* Rounds -8..-3 calibrate on C alone, -2..-1 warm up every variant, 0.. are kept. */
    for (int r = -8; r < p->rounds; r++)
        for (int k = 0; k < 3; k++) {
            int v = orders[(r + 12) % 6][k];
            if (r < -2 && (v != C || (w->real_sync && r < -3))) continue;
            /* Outputs start wrong, so a call that does nothing is caught: buffers are
             * poisoned; each copy starts at another input page than the one before. */
            if (d && *w->task != 'd') memset(d, 0x5A, (size_t)nd);
            int64_t start = 0, sum = 0, out = 0;
            int rc = 0;
            int64_t t0 = now();
            for (long i = 0; i < reps; i++) {
                if (*w->task == 'a') rc |= mixes[v]((void *)s, w->x, (void *)s2, w->x, (void *)d, w->x, &out);
                else if (*w->task == 'i') rc |= shrinks[v](s, w->x * w->y * 3, d, nd, w->x, w->y, &out);
                else rc |= copies[v](p->infd, p->outfd, s, w->y, start = turn++ % STARTS * PAGE, w->x, &out);
                sum += out;
            }
            int64_t t = now() - t0;
            if (rc || sum != expect * reps) sh->bad++;
            if (*w->task == 'd') {
                for (int64_t o = 0; o < w->x;) {
                    ssize_t g = pread(p->outfd, d + o, (size_t)(w->x - o), o);
                    if (g <= 0) { sh->bad++; break; }
                    o += g;
                }
                if (memcmp(d, p->image + start, (size_t)w->x)) sh->bad++;
            } else if (memcmp(d, want, (size_t)nd)) sh->bad++;
            if (r >= 0) sh->ns[r][v] = t;
            else if (r < -2) spent = t / reps;
            if (r == -3 || (r < -3 && t < 1000000))  /* aim for 20 ms samples */
                if (!w->real_sync && spent < 20000000) reps = 20000000 / (spent > 0 ? spent : 1) + 1;
        }
    sh->reps = reps;
}
static int by_value(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}
/* q in quarters; linear interpolation; sorts v. */
static double quartile(double *v, int n, int q) {
    qsort(v, (size_t)n, sizeof *v, by_value);
    double at = (n - 1) * q / 4.0;
    int i = (int)at;
    return i + 1 < n ? v[i] + (at - i) * (v[i + 1] - v[i]) : v[i];
}
static int perf(const char *task, FILE *raw, int rounds) {
    int failed = 0;
    printf("  %-54s %10s %10s  %-22s %s\n", "workload (time per call)", "C", "OkLang", "OkLang/C [quartiles]", "C copy/C [quartiles]");
    for (size_t i = 0; i < sizeof works / sizeof *works; i++) {
        const struct work *w = &works[i];
        if (strcmp(w->task, task)) continue;
        struct perf p = {w, rounds, -1, -1, NULL};
        uint8_t *image = NULL;
        int64_t units = *task == 'i' ? w->x * w->y : w->x;
        if (*task == 'd') {
            int64_t n = w->x + STARTS * PAGE;
            if (!(image = malloc((size_t)n))) die("malloc");
            for (int64_t k = 0; k < n; k++) image[k] = (uint8_t)rnd();
            close(make("in", image, 0, n));
            close(make("out", image, 0, w->x));
            p.image = image;
            p.infd = reopen("in", O_RDONLY);
            p.outfd = reopen("out", O_RDWR); /* read back to check each sample */
        }
        sh->bad = 0;
        int rc = in_child(perf_body, &p, 120);
        if (*task == 'd') {
            close(p.infd); close(p.outfd);
            unmake("in"); unmake("out");
            free(image);
        }
        if (rc || sh->bad) {
            printf("  %-54s FAILED: %s\n", w->name, rc ? why : "wrong output in a timed run");
            failed = 1;
            continue;
        }
        double t[3][256], q[2][256];
        for (int r = 0; r < rounds; r++) {
            for (int v = 0; v < 3; v++) {
                t[v][r] = (double)sh->ns[r][v] / (double)sh->reps;
                int pos = 0;
                while (orders[r % 6][pos] != v) pos++;
                fprintf(raw, "%s\t%s\t%s\t%" PRId64 "\t%ld\t%d\t%d\t%s\t%" PRId64 "\n", task, w->name, w->unit, units, sh->reps,
                        r, pos, v == C ? "c" : v == OK ? "ok" : "c2", sh->ns[r][v]);
            }
            q[0][r] = t[OK][r] / t[C][r];
            q[1][r] = t[C2][r] / t[C][r];
        }
        char cell[2][64];
        for (int k = 0; k < 2; k++)
            snprintf(cell[k], sizeof *cell, "%.3f [%.3f, %.3f]", quartile(q[k], rounds, 2), quartile(q[k], rounds, 1), quartile(q[k], rounds, 3));
        double c = quartile(t[C], rounds, 2), o = quartile(t[OK], rounds, 2), f = c < 1e6 ? 1e3 : 1e6;
        printf("  %-54s %7.3f %s %7.3f %s  %-22s %s\n", w->name, c / f, f < 1e6 ? "us" : "ms", o / f, f < 1e6 ? "us" : "ms", cell[0], cell[1]);
    }
    return failed;
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    int testing = argc == 6 && !strcmp(argv[1], "test"), timing = argc == 7 && !strcmp(argv[1], "perf");
    if (!testing && !timing) { fprintf(stderr, "usage: see runner.c\n"); return 2; }
    const char *task = argv[2];
    sh = mmap(NULL, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (sh == MAP_FAILED) die("mmap");
    dir = argv[testing ? 4 : 3];
    errno = 0;
    if (timing) {
        rng = 1;
        int rounds = atoi(argv[5]), cpu = atoi(argv[6]);
        cpu_set_t one;
        CPU_ZERO(&one);
        CPU_SET(cpu, &one);
        if (rounds < 9 || rounds > 256) { fprintf(stderr, "runner: rounds must be 9..256\n"); return 2; }
        if (sched_setaffinity(0, sizeof one, &one)) die("pin to cpu");
        FILE *raw = fopen(argv[4], "a");
        if (!raw) die(argv[4]);
        int failed = perf(task, raw, rounds);
        if (fclose(raw)) die(argv[4]);
        return failed;
    }
    int ok = !strcmp(argv[3], "ok");
    rng = strtoull(argv[5], NULL, 10);
    mix = ok ? ok_fn_mix : c_fn_mix;
    shrink = ok ? ok_fn_shrink : c_fn_shrink;
    copy = ok ? ok_fn_copy : c_fn_copy;
    if (!strcmp(task, "audio") && mix) test_audio();
    else if (!strcmp(task, "image") && shrink) test_image();
    else if (!strcmp(task, "disk") && copy) test_disk();
    else { fprintf(stderr, "runner: %s is not linked in\n", task); return 2; }
    if (shown > 8) printf("  ... %d more failures\n", shown - 8);
    if (stop()) printf("  stopped after 3 timeouts\n");
    printf("  passed %d/%d%s\n", passed, total, stop() ? " (incomplete)" : "");
    return passed == total && !stop() ? 0 : 1;
}
#endif
