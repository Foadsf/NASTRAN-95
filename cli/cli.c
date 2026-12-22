/* Command line driver for NASTRAN-95.
 *
 * The Fortran main program hands its arguments to nasarg_() and calls nascli_().
 * nascli_() sets up a private scratch directory, writes the embedded rigid
 * formats and the cleaned-up input deck into it, and starts this same
 * executable again as a worker whose stdout it relays. Only in the worker does
 * nascli_() return, and the solver runs. Supervising a separate process is what
 * allows a correct exit status, removal of the scratch files and a readable
 * message even when the solver stops in one of its many STOP statements,
 * crashes or is interrupted.
 */
#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#include "cli.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <io.h>
#include <process.h>
#define isatty _isatty
#define fileno _fileno
#define mkdir1(p) _mkdir(p)
#define rmdir _rmdir
#define getpid _getpid
#else
#include <dirent.h>
#include <sys/wait.h>
#include <unistd.h>
#define mkdir1(p) mkdir(p, 0700)
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#ifdef __linux__
#include <sys/prctl.h>
#endif
#endif

#ifndef NASTRAN_VERSION
#define NASTRAN_VERSION "dev"
#endif
#ifndef NASTRAN_PLATFORM
#define NASTRAN_PLATFORM "unknown"
#endif

#define WORKER_ENV "NASTRAN95_WORKER"
#define WORKER_DONE 64 /* status with which PEXIT ends an orderly run */
#define PATH_LIMIT 1000 /* the Fortran side keeps file names in CHARACTER*1024 */
#define FIRST_UNIT 11
#define LAST_UNIT 23

static char **g_argv;
static int g_argc;
static int g_quiet;
static char g_scratch[PATH_LIMIT + 64]; /* directory to delete, "" if none */
static int g_keep;

/* ------------------------------------------------------------------ utility */

static void vsay(const char *kind, const char *fmt, va_list ap)
{
    fflush(stdout);
    fprintf(stderr, "nastran: %s", kind);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
}

void note(const char *fmt, ...)
{
    va_list ap;
    if (g_quiet) return;
    va_start(ap, fmt);
    vsay("", fmt, ap);
    va_end(ap);
}

static void remove_scratch(void);

_Noreturn void die(int status, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsay("error: ", fmt, ap);
    va_end(ap);
    remove_scratch();
    exit(status);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) die(EXIT_INTERNAL, "out of memory");
    return p;
}

unsigned char *read_all(FILE *f, size_t *len)
{
    size_t cap = 1 << 16, n = 0, k;
    unsigned char *b = xmalloc(cap);
    while ((k = fread(b + n, 1, cap - n - 1, f)) > 0) {
        n += k;
        if (n + 1 == cap) {
            b = realloc(b, cap *= 2);
            if (!b) die(EXIT_INTERNAL, "out of memory");
        }
    }
    if (ferror(f)) die(EXIT_USAGE, "read error: %s", strerror(errno));
    b[n] = 0;
    *len = n;
    return b;
}

static void set_env(const char *k, const char *v)
{
#ifdef _WIN32
    char *s = xmalloc(strlen(k) + strlen(v) + 2);
    sprintf(s, "%s=%s", k, v);
    _putenv(s);
    free(s);
#else
    setenv(k, v, 1);
#endif
}

static void join(char *out, const char *dir, const char *name)
{
    int n = snprintf(out, PATH_LIMIT + 64, "%s/%s", dir, name);
    if (n < 0 || n >= PATH_LIMIT + 64) die(EXIT_USAGE, "file name is too long: %s/%s", dir, name);
}

static int file_size_positive(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && st.st_size > 0;
}

/* The scratch directory holds only plain files and the "rf" subdirectory. */
static void remove_tree(const char *dir, int depth)
{
    char path[PATH_LIMIT + 64];
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    HANDLE h;
    snprintf(path, sizeof path, "%s/*", dir);
    h = FindFirstFileA(path, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            snprintf(path, sizeof path, "%s/%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (depth < 2) remove_tree(path, depth + 1);
            } else {
                DeleteFileA(path);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d = opendir(dir);
    struct dirent *e;
    struct stat st;
    if (d) {
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
            if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
                if (depth < 2) remove_tree(path, depth + 1);
            } else {
                unlink(path);
            }
        }
        closedir(d);
    }
#endif
    rmdir(dir);
}

static void remove_scratch(void)
{
    if (!g_scratch[0] || g_keep) return;
    remove_tree(g_scratch, 0);
    g_scratch[0] = 0;
}

static void make_scratch(const char *parent)
{
    char base[PATH_LIMIT + 64];
    int i;
    if (parent) {
        snprintf(base, sizeof base, "%s", parent);
    } else {
#ifdef _WIN32
        DWORD n = GetTempPathA(sizeof base, base);
        if (n == 0 || n >= sizeof base) strcpy(base, ".");
#else
        const char *t = getenv("TMPDIR");
        snprintf(base, sizeof base, "%s", t && *t ? t : "/tmp");
#endif
    }
    for (i = (int)strlen(base) - 1; i > 0 && (base[i] == '/' || base[i] == '\\'); i--) base[i] = 0;
    if (strlen(base) > PATH_LIMIT - 64)
        die(EXIT_USAGE, "scratch directory name is too long: %s", base);
    for (i = 0; i < 1000; i++) {
        snprintf(g_scratch, sizeof g_scratch, "%s/nastran-%ld-%d", base, (long)getpid(), i);
        if (mkdir1(g_scratch) == 0) return;
        if (errno != EEXIST) break;
    }
    i = errno;
    g_scratch[0] = 0;
    die(EXIT_USAGE, "cannot create a scratch directory in '%s': %s", base, strerror(i));
}

/* ------------------------------------------------------------- command line */

static const char USAGE[] =
    "NASTRAN-95: finite element structural analysis (NASA/COSMIC NASTRAN, 1995 release)\n"
    "\n"
    "usage: nastran [options] [DECK]        solve a deck; DECK '-' or none reads stdin\n"
    "       nastran plot [options] [FILE]   convert a plot file to SVG or PostScript\n"
    "       nastran doc [TOPIC]             print the User's Manual entry for a card,\n"
    "                                       command, module or message number\n"
    "\n"
    "The printed results go to stdout, diagnostics to stderr:\n"
    "\n"
    "    nastran < deck.inp > deck.out\n"
    "    nastran --plot - deck.inp -o deck.out | nastran plot > deck.svg\n"
    "\n"
    "Output files (each accepts '-' for stdout when the results go elsewhere):\n"
    "  -o, --output FILE       print file (default: stdout)\n"
    "      --punch FILE        punched cards\n"
    "      --plot FILE         plot file (decks with NASTRAN FILES=PLT2)\n"
    "\n"
    "Checkpoint and restart (decks with NASTRAN FILES=NPTP or OPTP):\n"
    "      --checkpoint FILE   write the new problem tape (NPTP)\n"
    "      --dict FILE         write the checkpoint dictionary\n"
    "      --restart FILE      read an old problem tape (OPTP); the deck must contain\n"
    "                          the dictionary, e.g. through a READFILE card\n"
    "\n"
    "Other files:\n"
    "      --sof FILE          substructure operating file; repeat for SOF2, SOF3, ...\n"
    "      --unit N=FILE       attach FILE to Fortran unit N, 11 to 23 (UT1=11, UT2=12,\n"
    "                          INPT=14, INP1=15, INP2=16, ...)\n"
    "      --log FILE          module timing log\n"
    "\n"
    "Execution:\n"
    "      --memory WORDS      open core in 4-byte words, suffix K or M (default: 16M)\n"
    "      --scratch DIR       put the scratch directory in DIR (default: $TMPDIR or /tmp,\n"
    "                          %TEMP% on Windows)\n"
    "      --keep-scratch      do not delete the scratch directory\n"
    "      --rfdir DIR         use rigid formats from DIR instead of the built-in ones\n"
    "  -q, --quiet             no notes on stderr; errors are still reported\n"
    "  -h, --help              show this help\n"
    "  -V, --version           show the version\n"
    "\n"
    "exit status: 0 success, 1 NASTRAN reported a fatal error, 2 usage or input file\n"
    "error, 3 internal failure.\n";

struct options {
    const char *deck, *output, *punch, *plot, *nptp, *dict, *optp, *log;
    const char *scratch, *rfdir, *sof[10], *unit[LAST_UNIT + 1];
    int nsof;
    long memory;
};

static void need_name(const char *opt, const char *v)
{
    if (!*v) die(EXIT_USAGE, "option %s needs a file name", opt);
    if (strlen(v) > PATH_LIMIT) die(EXIT_USAGE, "file name is too long: %s", v);
}

static long parse_words(const char *s)
{
    char *e;
    double v = strtod(s, &e);
    if (e != s && (*e == 'k' || *e == 'K')) v *= 1e3, e++;
    else if (e != s && (*e == 'm' || *e == 'M')) v *= 1e6, e++;
    /* The Fortran side reserves 2**27 words for open core and in-memory files. */
    if (e == s || *e || !(v >= 1e5 && v <= 134e6))
        die(EXIT_USAGE, "invalid --memory value '%s' (100K to 134M words)", s);
    return (long)v;
}

static void parse(int argc, char **argv, struct options *o)
{
    static const char *const with_arg[] = {
        "--output", "--punch", "--plot", "--checkpoint", "--dict", "--restart", "--log",
        "--scratch", "--rfdir", "--sof", "--unit", "--memory", NULL};
    int i, k, only_files = 0;
    memset(o, 0, sizeof *o);
    for (i = 1; i < argc; i++) {
        char *a = argv[i], name[32];
        const char *v = NULL;
        if (only_files || a[0] != '-' || !strcmp(a, "-")) {
            if (o->deck) die(EXIT_USAGE, "more than one input deck: '%s' and '%s'", o->deck, a);
            o->deck = a;
            continue;
        }
        if (!strcmp(a, "--")) { only_files = 1; continue; }
        if (!strcmp(a, "-h") || !strcmp(a, "--help") || !strcmp(a, "-?")) {
            fputs(USAGE, stdout);
            exit(fflush(stdout) ? EXIT_INTERNAL : EXIT_OK);
        }
        if (!strcmp(a, "-V") || !strcmp(a, "-v") || !strcmp(a, "--version")) {
            puts("nastran (NASTRAN-95) " NASTRAN_VERSION " [" NASTRAN_PLATFORM "]");
            exit(fflush(stdout) ? EXIT_INTERNAL : EXIT_OK);
        }
        if (!strcmp(a, "-q") || !strcmp(a, "--quiet")) { g_quiet = 1; continue; }
        if (!strcmp(a, "--keep-scratch")) { g_keep = 1; continue; }

        if (!strncmp(a, "-o", 2)) {
            strcpy(name, "--output");
            if (a[2]) v = a + 2;
        } else {
            char *eq = strchr(a, '=');
            size_t n = eq ? (size_t)(eq - a) : strlen(a);
            if (n >= sizeof name) die(EXIT_USAGE, "unknown option '%s' (see nastran --help)", a);
            memcpy(name, a, n);
            name[n] = 0;
            if (eq) v = eq + 1;
        }
        for (k = 0; with_arg[k] && strcmp(with_arg[k], name); k++) {}
        if (!with_arg[k]) die(EXIT_USAGE, "unknown option '%s' (see nastran --help)", a);
        if (!v) {
            if (++i >= argc) die(EXIT_USAGE, "option %s needs a value", name);
            v = argv[i];
        }
        if (!strcmp(name, "--memory")) { o->memory = parse_words(v); continue; }
        need_name(name, v);
        switch (k) {
        case 0: o->output = v; break;
        case 1: o->punch = v; break;
        case 2: o->plot = v; break;
        case 3: o->nptp = v; break;
        case 4: o->dict = v; break;
        case 5: o->optp = v; break;
        case 6: o->log = v; break;
        case 7: o->scratch = v; break;
        case 8: o->rfdir = v; break;
        case 9:
            if (o->nsof == 10) die(EXIT_USAGE, "at most 10 --sof files are supported");
            o->sof[o->nsof++] = v;
            break;
        case 10: {
            char *e;
            long n = strtol(v, &e, 10);
            if (e == v || *e != '=' || n < FIRST_UNIT || n > LAST_UNIT)
                die(EXIT_USAGE, "--unit expects N=FILE with N from %d to %d, not '%s'",
                    FIRST_UNIT, LAST_UNIT, v);
            need_name("--unit", e + 1);
            o->unit[n] = e + 1;
            break;
        }
        }
    }
    if (o->output && !strcmp(o->output, "-")) o->output = NULL;
    if (o->deck && !strcmp(o->deck, "-")) o->deck = NULL;
}

/* Do two names refer to the same existing file? */
static int same_file(const char *a, const char *b)
{
#ifdef _WIN32
    char x[4096], y[4096];
    return _fullpath(x, a, sizeof x) && _fullpath(y, b, sizeof y) && !_stricmp(x, y);
#else
    struct stat s, t;
    if (!strcmp(a, b)) return 1;
    return stat(a, &s) == 0 && stat(b, &t) == 0 && s.st_dev == t.st_dev && s.st_ino == t.st_ino;
#endif
}

/* ------------------------------------------------------------ input deck */

static unsigned char *read_deck(const char *name, size_t *n)
{
    unsigned char *b;
    size_t i;
    FILE *in = stdin;
    if (name) {
        struct stat st;
        if (stat(name, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR)
            die(EXIT_USAGE, "'%s' is a directory", name);
        in = fopen(name, "rb");
        if (!in) die(EXIT_USAGE, "cannot open '%s': %s", name, strerror(errno));
    } else {
        if (isatty(fileno(stdin)) && g_argc < 2) {
            fputs("nastran: no input deck\n"
                  "usage: nastran [options] [DECK]   (or: nastran < DECK > OUTPUT)\n"
                  "Try 'nastran --help'.\n", stderr);
            exit(EXIT_USAGE);
        }
#ifdef _WIN32
        _setmode(_fileno(stdin), _O_BINARY);
#endif
    }
    b = read_all(in, n);
    if (name) fclose(in);
    for (i = 0; i < *n && isspace(b[i]); i++) {}
    if (i == *n) die(EXIT_USAGE, "the input deck is empty");
    if (memchr(b, 0, *n)) die(EXIT_USAGE, "the input deck is not a text file");
    return b;
}

/* NASTRAN takes lower-case letters only in free-field bulk data. Convert a card
 * to upper case, but not comments, the text of titles, or the name of a file. */
static void upper_case(char *s)
{
    static const char *const text[] = {"TITLE", "LABEL", "CURVE", NULL};
    char key[32], *eq = strchr(s, '=');
    size_t n = 0, i;
    char *p = s;
    while (*p == ' ') p++;
    if (*p == '$') return;
    for (i = 0; p[i] && (isalpha((unsigned char)p[i]) || p[i] == ' ') && n < sizeof key - 1; i++)
        if (p[i] != ' ') key[n++] = (char)toupper((unsigned char)p[i]);
        else if (!strncmp(key, "READFILE", n) && n == 8) break;
    key[n] = 0;
    if (!strncmp(key, "READFILE", 8)) {
        for (i = 0; i < 8; i++) p[i] = (char)toupper((unsigned char)p[i]);
        return;
    }
    if (eq && p + i == eq)
        for (i = 0; text[i]; i++)
            if (n >= strlen(text[i]) && !strcmp(key + n - strlen(text[i]), text[i])) *eq = 0;
    for (; *s; s++) *s = (char)toupper((unsigned char)*s);
    if (eq) *eq = '=';
}

/* Write the deck as clean card images: any line ending is accepted, tabs
 * advance to the next 8-column field, letters become upper case, and a UTF-8
 * byte order mark or a DOS end-of-file character is dropped. */
static void write_deck(const char *path, const unsigned char *b, size_t n)
{
    size_t i = 0, col = 0;
    char *line = xmalloc(8 * n + 16);
    FILE *out = fopen(path, "wb");
    if (!out) die(EXIT_INTERNAL, "cannot write '%s': %s", path, strerror(errno));
    if (n >= 3 && !memcmp(b, "\xEF\xBB\xBF", 3)) i = 3;
    for (; i <= n; i++) {
        int c = i < n ? b[i] : '\n';
        if (c == '\r') {
            if (i + 1 < n && b[i + 1] == '\n') continue;
            c = '\n';
        }
        if (c == 0x1A) continue;
        if (c == '\n') {
            if (i == n && !col) break;
            line[col] = 0;
            upper_case(line);
            fprintf(out, "%s\n", line);
            col = 0;
        } else if (c == '\t') {
            do line[col] = ' '; while (++col % 8);
        } else {
            line[col++] = (char)c;
        }
    }
    free(line);
    if (ferror(out) | fclose(out))
        die(EXIT_INTERNAL, "cannot write to the scratch directory: %s", strerror(errno));
}

static void write_rigid_formats(const char *dir)
{
    char path[PATH_LIMIT + 64];
    size_t i;
    if (mkdir1(dir)) die(EXIT_INTERNAL, "cannot create '%s': %s", dir, strerror(errno));
    for (i = 0; i < nas_embedded_count; i++) {
        const struct embedded *e = &nas_embedded[i];
        const unsigned char *p;
        FILE *f;
        if (strncmp(e->name, "rf/", 3)) continue;
        join(path, dir, e->name + 3);
        f = fopen(path, "wb");
        if (!f) die(EXIT_INTERNAL, "cannot write '%s': %s", path, strerror(errno));
        for (p = e->data; p < e->end; p++)
            if (*p != '\r') fputc(*p, f);
        if (ferror(f) | fclose(f))
            die(EXIT_INTERNAL, "cannot write to the scratch directory: %s", strerror(errno));
    }
}

/* ------------------------------------------------ relaying the print file */

struct scan {
    char line[200];
    size_t len;
    int fatal;    /* number of fatal messages seen */
    int report;   /* lines of the current message still to copy to stderr */
    int ended;    /* END OF JOB seen */
};

/* Every fatal message starts with "*** " after the carriage control column:
 * "0*** USER FATAL MESSAGE 2025, ...", " *** SYSTEM FATAL ERROR ...". */
static int is_fatal(const char *s)
{
    const char *f;
    while (*s == ' ' || *s == '0' || *s == '1' || *s == '+' || *s == '-') s++;
    if (strncmp(s, "***", 3)) return 0;
    f = strstr(s, "FATAL");
    return f && f - s < 24 && !strstr(s, "POTENTIAL");
}

static void end_line(struct scan *s)
{
    char *p = s->line, *e;
    s->line[s->len] = 0;
    for (e = p + s->len; e > p && isspace((unsigned char)e[-1]);) *--e = 0;
    if (strstr(p, "* * * END OF JOB * * *")) s->ended = 1;
    if (is_fatal(p)) {
        s->fatal++;
        s->report = s->fatal <= 5 ? 2 : 0;
    }
    if (s->report > 0) {
        s->report--;
        if (*p == '0' || *p == '1' || *p == '+') p++;
        while (*p == ' ') p++;
        if (*p) {
            fflush(stdout);
            fprintf(stderr, "nastran: %s\n", p);
        } else {
            s->report = 0;
        }
    }
    s->len = 0;
}

static void scan_output(struct scan *s, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (b[i] == '\n') end_line(s);
        else if (s->len < sizeof s->line - 1) s->line[s->len++] = b[i];
    }
}

/* ------------------------------------------------------------------ worker */

static volatile sig_atomic_t g_interrupted;

/* Relay the worker's stdout. Returns 0 if our own output could not be written. */
static int relay(int fd, FILE *out, struct scan *s)
{
    char buf[65536];
    for (;;) {
#ifdef _WIN32
        int n = _read(fd, buf, sizeof buf);
#else
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR && !g_interrupted) continue;
#endif
        if (n <= 0) return 1;
        if (fwrite(buf, 1, (size_t)n, out) != (size_t)n || fflush(out)) return 0;
        scan_output(s, buf, (size_t)n);
    }
}

#ifdef _WIN32

static HANDLE g_child;

static BOOL WINAPI on_console_event(DWORD ev)
{
    (void)ev;
    g_interrupted = 1;
    if (g_child) TerminateProcess(g_child, 130);
    return TRUE; /* the main thread cleans up */
}

static int run_worker(const char *deck, FILE *out, struct scan *s, int *wrote)
{
    char self[4096], cmd[4200];
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
    HANDLE rd, wr, in, job;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    int fd;

    if (!GetModuleFileNameA(NULL, self, sizeof self)) die(EXIT_INTERNAL, "cannot find my own path");
    if (!CreatePipe(&rd, &wr, &sa, 1 << 16)) die(EXIT_INTERNAL, "cannot create a pipe");
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    in = CreateFileA(deck, GENERIC_READ, FILE_SHARE_READ, &sa, OPEN_EXISTING, 0, NULL);
    if (in == INVALID_HANDLE_VALUE) die(EXIT_INTERNAL, "cannot reopen the input deck");
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = wr;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    snprintf(cmd, sizeof cmd, "\"%s\"", self);
    SetConsoleCtrlHandler(on_console_event, TRUE);
    /* No "program has stopped working" dialog, in us or in the worker. */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    /* The worker dies with us, however we end. */
    job = CreateJobObjectA(NULL, NULL);
    memset(&lim, 0, sizeof lim);
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
    if (!CreateProcessA(self, cmd, NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &si, &pi))
        die(EXIT_INTERNAL, "cannot start the solver process (error %lu)", GetLastError());
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    g_child = pi.hProcess;
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    CloseHandle(wr);
    CloseHandle(in);
    fd = _open_osfhandle((intptr_t)rd, _O_RDONLY | _O_BINARY);
    *wrote = relay(fd, out, s);
    if (!*wrote) TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    g_child = NULL;
    CloseHandle(pi.hProcess);
    _close(fd);
    if (g_interrupted) return 1000 + 2;
    if (code >= 0xC0000000u) {
        note("the solver crashed (exception 0x%08lX)", code);
        return 1000;
    }
    return (int)code;
}

#else

static volatile pid_t g_child;

static void on_signal(int sig)
{
    g_interrupted = sig;
    if (g_child > 0) kill(g_child, SIGKILL);
}

static void exec_self(void)
{
    char *args[2] = {g_argv[0], NULL};
#if defined(__APPLE__)
    char path[4096];
    uint32_t n = sizeof path;
    if (_NSGetExecutablePath(path, &n) == 0) execv(path, args);
#elif defined(__linux__)
    execv("/proc/self/exe", args);
#endif
    execvp(g_argv[0], args);
}

static int run_worker(const char *deck, FILE *out, struct scan *s, int *wrote)
{
    int p[2], st;
    pid_t pid, parent = getpid();
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    signal(SIGPIPE, SIG_IGN);
    if (pipe(p)) die(EXIT_INTERNAL, "cannot create a pipe: %s", strerror(errno));
    pid = fork();
    if (pid < 0) die(EXIT_INTERNAL, "cannot start the solver process: %s", strerror(errno));
    if (pid == 0) {
        int in = open(deck, O_RDONLY);
        signal(SIGPIPE, SIG_DFL);
#ifdef __linux__
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) _exit(127);
#else
        (void)parent;
#endif
        if (in < 0 || dup2(in, 0) < 0 || dup2(p[1], 1) < 0) _exit(127);
        close(in);
        close(p[0]);
        close(p[1]);
        exec_self();
        _exit(127);
    }
    g_child = pid;
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    close(p[1]);
    *wrote = relay(p[0], out, s);
    if (!*wrote || g_interrupted) kill(pid, SIGKILL);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    g_child = 0;
    close(p[0]);
    if (g_interrupted) return 1000 + g_interrupted;
    if (WIFSIGNALED(st)) {
        if (*wrote) note("the solver was stopped by signal %d (%s)", WTERMSIG(st), strsignal(WTERMSIG(st)));
        return 1000;
    }
    return WEXITSTATUS(st);
}

#endif

/* ------------------------------------------------------------------- files */

static FILE *g_out;      /* destination of the print file */
static const char *g_to_stdout[LAST_UNIT + 1]; /* scratch files to copy to stdout */
static int g_nto_stdout;

/* Name an output file for the solver. NASTRAN appends to or updates files that
 * exist, so an old one is removed first. Without a name, and with '-', the file
 * goes to the scratch directory. An environment variable set by the caller is
 * honoured, as in the original NASTRAN scripts. */
static void output_file(const char *env, const char *opt, const char *name, const char *scratch)
{
    char path[PATH_LIMIT + 64];
    const char *e = getenv(env);
    if (!name && e && *e && strcmp(e, "none")) return;
    if (name && strcmp(name, "-")) {
        FILE *f = fopen(name, "wb");
        if (!f) die(EXIT_USAGE, "cannot write %s file '%s': %s", opt, name, strerror(errno));
        fclose(f);
        remove(name);
        set_env(env, name);
        return;
    }
    join(path, g_scratch, scratch);
    set_env(env, path);
    if (name) g_to_stdout[g_nto_stdout++] = scratch;
}

static void copy_to_stdout(const char *name)
{
    char path[PATH_LIMIT + 64], buf[65536];
    size_t n;
    FILE *f;
    join(path, g_scratch, name);
    f = fopen(path, "rb");
    if (!f) return;
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) fwrite(buf, 1, n, stdout);
    fclose(f);
    if (fflush(stdout) || ferror(stdout))
        die(EXIT_INTERNAL, "cannot write to stdout: %s", strerror(errno));
}

static void set_up_files(const struct options *o)
{
    char env[16], path[PATH_LIMIT + 64], name[16];
    int i;

    set_env("DIRCTY", g_scratch);
    if (o->rfdir) {
        join(path, o->rfdir, "NASINFO");
        if (!file_size_positive(path)) die(EXIT_USAGE, "no rigid formats in '%s'", o->rfdir);
        set_env("RFDIR", o->rfdir);
    } else if (!getenv("RFDIR") || !*getenv("RFDIR")) {
        join(path, g_scratch, "rf");
        write_rigid_formats(path);
        set_env("RFDIR", path);
    }
    output_file("LOGNM", "--log", o->log, "log");
    output_file("PUNCHNM", "--punch", o->punch, "punch");
    output_file("PLTNM", "--plot", o->plot, "plot");
    output_file("NPTPNM", "--checkpoint", o->nptp, "nptp");
    output_file("DICTNM", "--dict", o->dict, "dict");
    if (o->optp) {
        if (!file_size_positive(o->optp)) die(EXIT_USAGE, "cannot read --restart file '%s'", o->optp);
        set_env("OPTPNM", o->optp);
    } else if (!getenv("OPTPNM")) {
        join(path, g_scratch, "optp");
        set_env("OPTPNM", path);
    }
    for (i = FIRST_UNIT; i <= LAST_UNIT; i++) {
        const char *e;
        sprintf(env, "FTN%d", i);
        sprintf(name, "ftn%d", i);
        e = getenv(env);
        if (o->unit[i]) {
            set_env(env, o->unit[i]);
        } else if (!e || !*e || !strcmp(e, "none")) {
            join(path, g_scratch, name);
            set_env(env, path);
        }
    }
    for (i = 0; i < 10; i++) {
        const char *e;
        sprintf(env, "SOF%d", i + 1);
        sprintf(name, "sof%d", i + 1);
        e = getenv(env);
        if (i < o->nsof) {
            set_env(env, o->sof[i]);
        } else if (!e || !*e || !strcmp(e, "none")) {
            join(path, g_scratch, name);
            set_env(env, path);
        }
    }
    if (o->memory) {
        sprintf(path, "%ld", o->memory);
        set_env("OCMEM", path);
    }
}

/* Tell the user about output that is about to be thrown away. */
static void mention_unsaved(void)
{
    static const struct { const char *file, *what, *opt; } t[] = {
        {"punch", "punched cards", "--punch FILE"},
        {"plot", "plots", "--plot FILE"},
        {"dict", "a checkpoint", "--checkpoint FILE and --dict FILE"},
    };
    char path[PATH_LIMIT + 64];
    size_t i;
    int k;
    for (i = 0; i < sizeof t / sizeof *t; i++) {
        for (k = 0; k < g_nto_stdout && strcmp(g_to_stdout[k], t[i].file); k++) {}
        if (k < g_nto_stdout) continue;
        join(path, g_scratch, t[i].file);
        if (file_size_positive(path)) note("this run produced %s; use %s to keep it", t[i].what, t[i].opt);
    }
}

static int solve(int argc, char **argv)
{
    struct options o;
    struct scan s;
    unsigned char *deck;
    size_t n;
    char path[PATH_LIMIT + 64];
    int code, wrote = 1, i;

    parse(argc, argv, &o);
    if (!o.output) {
        const char *dash[] = {o.punch, o.plot};
        for (i = 0; i < 2; i++)
            if (dash[i] && !strcmp(dash[i], "-"))
                die(EXIT_USAGE, "stdout already carries the print file; send that to a file with -o");
    } else if (o.punch && o.plot && !strcmp(o.punch, "-") && !strcmp(o.plot, "-")) {
        die(EXIT_USAGE, "only one of --punch and --plot can go to stdout");
    }
    if (o.nptp && o.optp && same_file(o.nptp, o.optp))
        die(EXIT_USAGE, "--checkpoint and --restart must be different files");
    if (o.deck) {
        const char *outs[] = {o.output, o.punch, o.plot, o.nptp, o.dict, o.log};
        for (i = 0; i < 6; i++)
            if (outs[i] && same_file(outs[i], o.deck))
                die(EXIT_USAGE, "'%s' is the input deck; refusing to overwrite it", outs[i]);
    }

    deck = read_deck(o.deck, &n);
    make_scratch(o.scratch);
    set_up_files(&o);
    join(path, g_scratch, "deck");
    write_deck(path, deck, n);
    free(deck);

    g_out = stdout;
    if (o.output && !(g_out = fopen(o.output, "wb")))
        die(EXIT_USAGE, "cannot write '%s': %s", o.output, strerror(errno));

    set_env(WORKER_ENV, "1");
    memset(&s, 0, sizeof s);
    code = run_worker(path, g_out, &s, &wrote);
    if (s.len) end_line(&s);
    if (g_out != stdout && fclose(g_out)) wrote = 0;

    if (code > 1000) {
        remove_scratch();
        exit(128 + (code - 1000));
    }
    if (!wrote) {
        if (errno == EPIPE) { /* the reader has seen enough, as with "| head" */
            remove_scratch();
            exit(128 + 13);
        }
        die(EXIT_INTERNAL, "cannot write the results: %s", strerror(errno));
    }
    for (i = 0; i < g_nto_stdout; i++) copy_to_stdout(g_to_stdout[i]);
    mention_unsaved();
    if (g_keep) note("scratch files are in %s", g_scratch);
    remove_scratch();
    if (s.fatal > 5) fprintf(stderr, "nastran: ... and %d more fatal messages\n", s.fatal - 5);
    if (s.fatal) return EXIT_FATAL;
    if (code == 1000) {
        fputs("nastran: error: the solver ended abnormally; the results are incomplete\n", stderr);
        return EXIT_INTERNAL;
    }
    if (code != WORKER_DONE) {
        fputs("nastran: error: the analysis stopped before the end of the job; see the end of the print file\n",
              stderr);
        return EXIT_FATAL;
    }
    return EXIT_OK;
}

/* ------------------------------------------------------ called from Fortran */

void nasarg_(const char *s, const int *len)
{
    static int cap;
    char *a;
    if (g_argc + 2 > cap) {
        g_argv = realloc(g_argv, sizeof *g_argv * (size_t)(cap = cap * 2 + 16));
        if (!g_argv) die(EXIT_INTERNAL, "out of memory");
    }
    a = xmalloc((size_t)*len + 1);
    memcpy(a, s, (size_t)*len);
    a[*len] = 0;
    g_argv[g_argc++] = a;
    g_argv[g_argc] = NULL;
}

/* Returns only in the worker process, where the solver is to run. */
void nascli_(void)
{
    const char *w = getenv(WORKER_ENV);
    if (w && *w) return;
    if (g_argc > 1 && !strcmp(g_argv[1], "plot")) exit(plot_main(g_argc - 1, g_argv + 1));
    if (g_argc > 1 && !strcmp(g_argv[1], "doc")) exit(doc_main(g_argc - 1, g_argv + 1));
    exit(solve(g_argc, g_argv));
}
