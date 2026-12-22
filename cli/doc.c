/* "nastran doc": look things up in the embedded User's Manual (um/). */
#include "cli.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define PAGE_MARK "=PAGE="

static const char USAGE[] =
    "usage: nastran doc              list the manual's sections\n"
    "       nastran doc SECTION      list the entries of a section (bulk, case, exec, ...)\n"
    "       nastran doc TOPIC        print an entry: a bulk data card (CBAR), a case control\n"
    "                                command (DISPLACEMENT), a DMAP module (SMPYAD), a rigid\n"
    "                                format (DISP1) or a message number (3017)\n"
    "       nastran doc -k WORD      list the entries that mention WORD\n";

static const struct { const char *file, *name, *what; } SECTIONS[] = {
    {"um/INTR.TXT", "intro", "introduction, modelling, solution methods"},
    {"um/EXEC.TXT", "exec", "executive control deck"},
    {"um/SUBS.TXT", "substructure", "substructure control deck"},
    {"um/CASE.TXT", "case", "case control deck"},
    {"um/BULK.TXT", "bulk", "bulk data cards"},
    {"um/UMFL.TXT", "umf", "user's master file"},
    {"um/RFMT.TXT", "rigid", "rigid formats"},
    {"um/PLOT.TXT", "plot", "structure and XY plotting"},
    {"um/DMAP.TXT", "dmap", "direct matrix abstraction (DMAP) modules"},
    {"um/MSSG.TXT", "messages", "diagnostic messages"},
    {"um/DICT.TXT", "dictionary", "dictionary of mnemonics and terms"},
};
#define NSEC (sizeof SECTIONS / sizeof *SECTIONS)

struct page { const char *text, *end; };

/* The manual was typeset in IBM code page 437; print it as UTF-8. */
static const unsigned short CP437[128] = {
    0x00C7,0x00FC,0x00E9,0x00E2,0x00E4,0x00E0,0x00E5,0x00E7,0x00EA,0x00EB,0x00E8,0x00EF,0x00EE,0x00EC,0x00C4,0x00C5,
    0x00C9,0x00E6,0x00C6,0x00F4,0x00F6,0x00F2,0x00FB,0x00F9,0x00FF,0x00D6,0x00DC,0x00A2,0x00A3,0x00A5,0x20A7,0x0192,
    0x00E1,0x00ED,0x00F3,0x00FA,0x00F1,0x00D1,0x00AA,0x00BA,0x00BF,0x2310,0x00AC,0x00BD,0x00BC,0x00A1,0x00AB,0x00BB,
    0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
    0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,
    0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
    0x03B1,0x00DF,0x0393,0x03C0,0x03A3,0x03C3,0x00B5,0x03C4,0x03A6,0x0398,0x03A9,0x03B4,0x221E,0x03C6,0x03B5,0x2229,
    0x2261,0x00B1,0x2265,0x2264,0x2320,0x2321,0x00F7,0x2248,0x00B0,0x2219,0x00B7,0x221A,0x207F,0x00B2,0x25A0,0x00A0};

static void put(const char *p, const char *end)
{
    for (; p < end; p++) {
        unsigned c = (unsigned char)*p;
        if (c == '\r') continue;
        if (c < 0x80) { putchar((int)c); continue; }
        c = CP437[c - 0x80];
        if (c >= 0x800) {
            putchar((int)(0xE0 | c >> 12));
            putchar((int)(0x80 | (c >> 6 & 0x3F)));
        } else {
            putchar((int)(0xC0 | c >> 6));
        }
        putchar((int)(0x80 | (c & 0x3F)));
    }
}

static const char *line_end(const char *p, const char *end)
{
    const char *e = memchr(p, '\n', (size_t)(end - p));
    return e ? e : end;
}

/* Trimmed first non-blank line of a page. */
static void title(const struct page *pg, char *out, size_t cap)
{
    const char *p = pg->text;
    size_t n;
    while (p < pg->end && isspace((unsigned char)*p)) p++;
    n = (size_t)(line_end(p, pg->end) - p);
    while (n && isspace((unsigned char)p[n - 1])) n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, p, n);
    out[n] = 0;
}

static const struct embedded *find_file(const char *name)
{
    size_t i;
    for (i = 0; i < nas_embedded_count; i++)
        if (!strcmp(nas_embedded[i].name, name)) return &nas_embedded[i];
    die(EXIT_INTERNAL, "%s is missing from this build", name);
}

/* Iterate over the pages of a section. */
static int next_page(const struct embedded *f, const char **pos, struct page *pg)
{
    const char *end = (const char *)f->end, *p = *pos ? *pos : (const char *)f->data, *q;
    size_t m = strlen(PAGE_MARK);
    if (p >= end) return 0;
    if ((size_t)(end - p) >= m && !memcmp(p, PAGE_MARK, m)) p = line_end(p, end);
    if (p < end) p++;
    pg->text = p;
    for (q = p; q < end; q = line_end(q, end) + 1)
        if ((size_t)(end - q) > m && !memcmp(q, PAGE_MARK, m)) break;
    pg->end = q < end ? q : end;
    *pos = pg->end;
    return 1;
}

static int equal_ci(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (toupper((unsigned char)a[i]) != toupper((unsigned char)b[i])) return 0;
    return 1;
}

/* Does the page title name the topic? "CBAR - Simple Beam ...", "DISP1", and
 * families such as "CFLUIDi - ...", where i or j stands for a digit. */
static int names_topic(const char *t, const char *topic)
{
    const char *dash = strstr(t, " - ");
    size_t n = strlen(topic), len = dash ? (size_t)(dash - t) : strlen(t);
    while (len && t[len - 1] == ' ') len--;
    if (!n || n != len) return 0;
    if (equal_ci(t, topic, n)) return 1;
    return dash && n > 1 && (t[n - 1] == 'i' || t[n - 1] == 'j') &&
           isdigit((unsigned char)topic[n - 1]) && equal_ci(t, topic, n - 1);
}

static int message_starts(const char *p, const char *end)
{
    return end - p > 10 && isdigit((unsigned char)p[0]) && strchr("0123456789 ", p[1]) &&
           memchr(p, '*', 10) != NULL;
}

/* Entries of the message section start at column 1: "2025  ***  USER FATAL ..." */
static int print_message(const char *num)
{
    const struct embedded *f = find_file("um/MSSG.TXT");
    const char *p, *end = (const char *)f->end, *q;
    size_t n = strlen(num);
    int found = 0;
    for (p = (const char *)f->data; p < end; p = line_end(p, end) + 1) {
        if (!message_starts(p, end) || strncmp(p, num, n) || p[n] != ' ') continue;
        for (q = line_end(p, end) + 1; q < end; q = line_end(q, end) + 1)
            if (message_starts(q, end) || !strncmp(q, PAGE_MARK, 6)) break;
        put(p, q < end ? q : end);
        found = 1;
    }
    return found;
}

static int contains(const struct page *pg, const char *word)
{
    size_t n = strlen(word);
    const char *p;
    for (p = pg->text; p + n <= pg->end; p++)
        if (equal_ci(p, word, n) && (p == pg->text || !isalnum((unsigned char)p[-1])) &&
            (p + n == pg->end || !isalnum((unsigned char)p[n])))
            return 1;
    return 0;
}

int doc_main(int argc, char **argv)
{
    const struct embedded *f;
    struct page pg;
    const char *pos, *topic;
    char t[256];
    size_t i;
    int found = 0, keyword = 0;

    if (argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) {
        fputs(USAGE, stdout);
        return EXIT_OK;
    }
    if (argc < 2) {
        for (i = 0; i < NSEC; i++) printf("%-14s%s\n", SECTIONS[i].name, SECTIONS[i].what);
        puts("\nnastran doc SECTION lists a section, nastran doc TOPIC prints an entry.");
        return EXIT_OK;
    }
    topic = argv[1];
    if (!strcmp(topic, "-k")) {
        if (argc != 3 || !*argv[2]) die(EXIT_USAGE, "doc -k needs one word");
        topic = argv[2];
        keyword = 1;
    } else if (argc != 2 || topic[0] == '-' || !*topic) {
        fputs(USAGE, stderr);
        return EXIT_USAGE;
    }

    if (!keyword && strspn(topic, "0123456789") == strlen(topic)) {
        if (print_message(topic)) return EXIT_OK;
        die(EXIT_FATAL, "message %s is not in the manual", topic);
    }
    for (i = 0; i < NSEC && !keyword; i++) {
        size_t n = strlen(topic);
        if (n != strlen(SECTIONS[i].name) || !equal_ci(topic, SECTIONS[i].name, n)) continue;
        /* "plot" and "exec" are not card names, so sections win. */
        f = find_file(SECTIONS[i].file);
        for (pos = NULL; next_page(f, &pos, &pg);) {
            title(&pg, t, sizeof t);
            if (*t) { put(t, t + strlen(t)); putchar('\n'); }
        }
        return EXIT_OK;
    }
    for (i = 0; i < NSEC; i++) {
        int more = 0; /* long entries continue on pages whose title says so */
        f = find_file(SECTIONS[i].file);
        for (pos = NULL; next_page(f, &pos, &pg);) {
            title(&pg, t, sizeof t);
            if (keyword) {
                if (!contains(&pg, topic)) continue;
                printf("%-14s", SECTIONS[i].name);
                put(t, t + strlen(t));
                putchar('\n');
                found = 1;
            } else if (names_topic(t, topic) || (more && strstr(t, "ontinued"))) {
                put(pg.text, pg.end);
                found = more = 1;
            } else {
                more = 0;
            }
        }
    }
    if (!found)
        die(EXIT_FATAL, keyword ? "nothing in the manual mentions '%s'"
                                : "no manual entry for '%s'; try: nastran doc -k %s", topic, topic);
    return fflush(stdout) ? EXIT_INTERNAL : EXIT_OK;
}
