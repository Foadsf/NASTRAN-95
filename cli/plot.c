/* "nastran plot": convert a NASTRAN general purpose plotter file to SVG or
 * PostScript.
 *
 * PLT2 files hold 3000-byte records, each followed by a line end. A record is
 * 100 commands of 30 bytes; the solver packs four bytes into a word, so on a
 * little-endian host they come out reversed within each word. A command is
 *     P  C  R(5)  S(5)  T(5)  U(5)  unused(8)
 * with decimal digits stored as binary values. PLT1 files hold the same six
 * numbers as text, five commands per line in the format 5(2I3,4I5).
 *     P = 0 padding, 1 new plot (R number, S by T size), 2 3 camera control,
 *         4 type character C at (R,S) with size T, 5 line, 6 axis from (R,S)
 *         to (T,U) with pen C; 14 15 16 begin a series of 4 5 6.
 */
#include "cli.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#define CMD_BYTES 30
#define REC_BYTES 3000

static const char USAGE[] =
    "usage: nastran plot [options] [FILE]\n"
    "\n"
    "Convert a NASTRAN plot file (PLT2 or PLT1; '-' or none reads stdin) to a vector\n"
    "graphic on stdout.\n"
    "\n"
    "  -f, --format svg|ps   output format (default: svg)\n"
    "  -n, --frame N         only the N-th frame (default: all; stacked in SVG, one\n"
    "                        page each in PostScript)\n"
    "  -l, --list            list the frames instead of drawing them\n"
    "  -o, --output FILE     write to FILE instead of stdout\n";

struct cmd { int p, c, r, s, t, u; };
struct frame { size_t first, last; int w, h, id; };

static struct cmd *cmds;
static size_t ncmds, cap;

static void add(const struct cmd *c)
{
    if (ncmds == cap) {
        cmds = realloc(cmds, sizeof *cmds * (cap = cap ? 2 * cap : 4096));
        if (!cmds) die(EXIT_INTERNAL, "out of memory");
    }
    cmds[ncmds++] = *c;
}

static int digits(const unsigned char *b)
{
    int i, v = 0;
    for (i = 0; i < 5; i++) v = v * 10 + b[i];
    return v;
}

static void read_plt2(const unsigned char *b, size_t n)
{
    size_t pos = 0, i, k;
    int swapped = -1;
    while (pos + REC_BYTES <= n) {
        unsigned char r[REC_BYTES];
        /* The first command is "new plot": 1 0 ... in either byte order. */
        if (swapped < 0) swapped = b[pos] != 1;
        for (i = 0; i < REC_BYTES; i++) r[i] = b[pos + (swapped ? i ^ 3 : i)];
        for (k = 0; k < REC_BYTES; k += CMD_BYTES) {
            struct cmd c = {r[k], r[k + 1], digits(r + k + 2), digits(r + k + 7),
                            digits(r + k + 12), digits(r + k + 17)};
            if (c.p > 16) die(EXIT_USAGE, "this is not a NASTRAN plot file");
            if (c.p) add(&c);
        }
        pos += REC_BYTES;
        if (pos < n && b[pos] == '\r') pos++;
        if (pos < n && b[pos] == '\n') pos++;
    }
}

static int number(const char *s, int width)
{
    char t[8];
    memcpy(t, s, (size_t)width);
    t[width] = 0;
    return atoi(t);
}

static void read_plt1(const char *b)
{
    while (*b) {
        size_t n = strcspn(b, "\r\n"), k;
        for (k = 0; k + 26 <= n; k += 26) {
            const char *s = b + k;
            struct cmd c = {number(s, 3), number(s + 3, 3), number(s + 6, 5), number(s + 11, 5),
                            number(s + 16, 5), number(s + 21, 5)};
            if (c.p) add(&c);
        }
        b += n;
        b += strspn(b, "\r\n");
    }
}

/* Characters 1-48 from the table on page 4.4-5 of the User's Manual; 49-52 are
 * the symbols small circle, square, diamond and triangle. */
static const char GLYPHS[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ()+-*/=.,$\" ";
static const char *const SYMBOLS[] = {"&#9675;", "&#9633;", "&#9671;", "&#9651;"};

static const char *const PENS[] = {"#000000", "#c0392b", "#1f618d", "#1e8449",
                                   "#af601a", "#6c3483", "#117a65", "#7b241c"};

static const char *pen(int c)
{
    return PENS[c > 0 ? (c - 1) % 8 : 0];
}

static void svg(FILE *o, const struct frame *f, size_t n)
{
    size_t i, k;
    int w = 1, h = 0, y = 0;
    const int gap = 40;
    for (i = 0; i < n; i++) {
        if (f[i].w > w) w = f[i].w;
        h += f[i].h + (i ? gap : 0);
    }
    fprintf(o, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
               "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%d\" height=\"%d\" viewBox=\"0 0 %d %d\" "
               "fill=\"none\" stroke-linecap=\"round\" font-family=\"monospace\">\n"
               "<rect width=\"%d\" height=\"%d\" fill=\"white\"/>\n", w, h, w, h, w, h);
    for (i = 0; i < n; i++) {
        const char *open = NULL;
        fprintf(o, "<g id=\"frame%d\" transform=\"translate(0 %d)\">\n", f[i].id, y);
        for (k = f[i].first; k < f[i].last; k++) {
            const struct cmd *c = &cmds[k];
            int p = c->p > 13 ? c->p - 10 : c->p;
            if (p == 5 || p == 6) {
                const char *col = pen(c->c);
                if (open != col) {
                    if (open) fputs("\"/>\n", o);
                    fprintf(o, "<path stroke=\"%s\" d=\"", col);
                    open = col;
                }
                fprintf(o, "M%d %dL%d %d", c->r, f[i].h - c->s, c->t, f[i].h - c->u);
            } else if (p == 4 && c->c >= 1 && c->c <= 52 && c->c != 48) {
                double size = 8.0 * (c->t > 0 ? c->t : 1) * 1.5;
                if (open) { fputs("\"/>\n", o); open = NULL; }
                fprintf(o, "<text x=\"%d\" y=\"%.1f\" font-size=\"%.0f\" fill=\"#000\" text-anchor=\"middle\">",
                        c->r, f[i].h - c->s + size * 0.35, size);
                if (c->c > 48) fputs(SYMBOLS[c->c - 49], o);
                else if (GLYPHS[c->c - 1] == '"') fputs("&quot;", o);
                else fputc(GLYPHS[c->c - 1], o);
                fputs("</text>\n", o);
            }
        }
        if (open) fputs("\"/>\n", o);
        fputs("</g>\n", o);
        y += f[i].h + gap;
    }
    fputs("</svg>\n", o);
}

static void postscript(FILE *o, const struct frame *f, size_t n)
{
    size_t i, k;
    fprintf(o, "%%!PS-Adobe-3.0\n%%%%Pages: %lu\n%%%%BoundingBox: 0 0 595 842\n%%%%EndComments\n"
               "/L {newpath moveto lineto stroke} bind def\n"
               "/C {gsave translate dup scale dup stringwidth pop 2 div neg -0.35 moveto show grestore} bind def\n",
            (unsigned long)n);
    for (i = 0; i < n; i++) {
        double s = 540.0 / (f[i].w > f[i].h ? f[i].w : f[i].h);
        fprintf(o, "%%%%Page: %d %lu\ngsave 27 %.1f translate %.5f dup scale 1 setlinewidth 1 setlinecap\n"
                   "/Courier findfont 1 scalefont setfont\n",
                f[i].id, (unsigned long)i + 1, (842 - f[i].h * s) / 2, s);
        for (k = f[i].first; k < f[i].last; k++) {
            const struct cmd *c = &cmds[k];
            int p = c->p > 13 ? c->p - 10 : c->p;
            if (p == 5 || p == 6) {
                fprintf(o, "%d %d %d %d L\n", c->t, c->u, c->r, c->s);
            } else if (p == 4 && c->c >= 1 && c->c <= 52 && c->c != 48) {
                char g = c->c <= 48 ? GLYPHS[c->c - 1] : "o#^v"[c->c - 49];
                fprintf(o, "(%s%c) %.0f %d %d C\n", strchr("()", g) ? "\\" : "", g,
                        8.0 * (c->t > 0 ? c->t : 1) * 1.5, c->r, c->s);
            }
        }
        fputs("grestore showpage\n", o);
    }
    fputs("%%EOF\n", o);
}

int plot_main(int argc, char **argv)
{
    const char *file = NULL, *format = "svg", *output = NULL;
    long only = 0;
    int list = 0, i;
    unsigned char *b;
    size_t n, k, nf = 0;
    struct frame *f = NULL;
    FILE *in = stdin, *out = stdout;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i], *v = NULL;
        char opt;
        if (a[0] != '-' || !a[1]) {
            if (file) die(EXIT_USAGE, "more than one plot file");
            file = a;
            continue;
        }
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) { fputs(USAGE, stdout); return EXIT_OK; }
        if (!strcmp(a, "-l") || !strcmp(a, "--list")) { list = 1; continue; }
        if (!strncmp(a, "--", 2)) {
            const char *eq = strchr(a, '=');
            size_t len = eq ? (size_t)(eq - a) : strlen(a);
            if (len == 8 && !strncmp(a, "--format", 8)) opt = 'f';
            else if (len == 7 && !strncmp(a, "--frame", 7)) opt = 'n';
            else if (len == 8 && !strncmp(a, "--output", 8)) opt = 'o';
            else die(EXIT_USAGE, "unknown option '%s' (see nastran plot --help)", a);
            if (eq) v = eq + 1;
        } else {
            opt = a[1];
            if (!strchr("fno", opt)) die(EXIT_USAGE, "unknown option '%s' (see nastran plot --help)", a);
            if (a[2]) v = a + 2;
        }
        if (!v) {
            if (++i >= argc) die(EXIT_USAGE, "option %s needs a value", a);
            v = argv[i];
        }
        if (opt == 'f') {
            format = v;
            if (strcmp(v, "svg") && strcmp(v, "ps")) die(EXIT_USAGE, "unknown format '%s' (svg or ps)", v);
        } else if (opt == 'n') {
            char *e;
            only = strtol(v, &e, 10);
            if (e == v || *e || only < 1) die(EXIT_USAGE, "invalid frame number '%s'", v);
        } else {
            output = strcmp(v, "-") ? v : NULL;
        }
    }

    if (file && strcmp(file, "-") && !(in = fopen(file, "rb")))
        die(EXIT_USAGE, "cannot open '%s': %s", file, strerror(errno));
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    b = read_all(in, &n);
    if (n == 0) die(EXIT_USAGE, "the plot file is empty");
    if (memchr(b, 0, n < 64 ? n : 64)) read_plt2(b, n);
    else if (isdigit(b[2]) || b[0] == ' ') read_plt1((char *)b);
    free(b);

    for (k = 0; k < ncmds; k++) {
        if (cmds[k].p == 1) {
            if (nf) f[nf - 1].last = k;
            f = realloc(f, sizeof *f * (nf + 1));
            if (!f) die(EXIT_INTERNAL, "out of memory");
            f[nf].first = k + 1;
            f[nf].last = ncmds;
            f[nf].w = cmds[k].s > 0 ? cmds[k].s : 1023;
            f[nf].h = cmds[k].t > 0 ? cmds[k].t : 1023;
            f[nf].id = (int)nf + 1;
            nf++;
        }
    }
    if (!nf) die(EXIT_USAGE, "this is not a NASTRAN plot file");
    if (list) {
        for (k = 0; k < nf; k++)
            printf("frame %d: %d x %d, %lu strokes and characters\n", f[k].id, f[k].w, f[k].h,
                   (unsigned long)(f[k].last - f[k].first));
        return fflush(stdout) ? EXIT_INTERNAL : EXIT_OK;
    }
    if (only) {
        if ((size_t)only > nf) die(EXIT_USAGE, "there is no frame %ld; the file has %lu", only, (unsigned long)nf);
        f[0] = f[only - 1];
        nf = 1;
    }
    if (output && !(out = fopen(output, "wb")))
        die(EXIT_USAGE, "cannot write '%s': %s", output, strerror(errno));
    (strcmp(format, "ps") ? svg : postscript)(out, f, nf);
    if (fflush(out) || ferror(out)) die(EXIT_INTERNAL, "cannot write the graphic: %s", strerror(errno));
    return EXIT_OK;
}
