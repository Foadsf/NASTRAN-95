/* Single-precision elementary functions, evaluated in double precision.
 *
 * Each C library rounds sinf(), atan2f(), ... a little differently, and some
 * NASTRAN results (stresses that are small differences of large terms, flutter
 * roots) magnify a change of the last bit to a visible one. Rounding a
 * double-precision value once gives the same single-precision number
 * everywhere, so that all platforms print the same results. The definitions
 * here take precedence over those in the C library.
 *
 * Compile with -fno-builtin: the compiler must not turn these back into calls
 * of themselves.
 */
#include <complex.h>
#include <math.h>

#define F1(name) float name##f(float x) { return (float)name((double)x); }
F1(tan) F1(asin) F1(acos) F1(atan)
F1(sinh) F1(cosh) F1(tanh) F1(exp) F1(log) F1(log10)

/* sinf and cosf use the double-precision polynomials of the ARM optimized
 * routines (Copyright (c) 2018 Arm Limited, MIT licence), which glibc uses too.
 * A few demonstration problems depend on how sines that lie halfway between two
 * floats are rounded; with these, all of them reproduce the SUN results of 1995. */
static double poly(double x, double x2, int cosine)
{
    if (!cosine) {
        double x3 = x * x2;
        double s1 = 0x1.1107605230bc4p-7 + x2 * -0x1.994eb3774cf24p-13;
        double x7 = x3 * x2;
        double s = x + x3 * -0x1.555545995a603p-3;
        return s + x7 * s1;
    } else {
        double x4 = x2 * x2;
        double c2 = -0x1.6c087e89a359dp-10 + x2 * 0x1.99343027bf8c3p-16;
        double c1 = 1.0 + x2 * -0x1.ffffffd0c621cp-2;
        double x6 = x4 * x2;
        double c = c1 + x4 * 0x1.55553e1068f19p-5;
        return c + x6 * c2;
    }
}

static float sincos1(float y, int cosine)
{
    double x = y, v;
    int n = 0;
    if (!(fabs(x) < 120.0)) return (float)(cosine ? cos(x) : sin(x));
    if (fabs(x) < 0x1p-12) return cosine ? 1.0f : y;
    if (fabs(x) >= 0x1.92p-1) { /* the same limit on the leading bits as in glibc */
        n = (int)floor(x * 0x1.45F306DC9C883p-1 + 0.5);
        x -= n * 0x1.921FB54442D18p0;
    }
    n += cosine; /* cos x = sin(x + pi/2) */
    v = poly(x, x * x, n & 1);
    return (float)(n & 2 ? -v : v);
}

float sinf(float x) { return sincos1(x, 0); }
float cosf(float x) { return sincos1(x, 1); }

float atan2f(float y, float x) { return (float)atan2((double)y, (double)x); }
float powf(float x, float y) { return (float)pow((double)x, (double)y); }
float hypotf(float x, float y) { return (float)sqrt((double)x * x + (double)y * y); }

float cabsf(float complex z) { return hypotf(crealf(z), cimagf(z)); }

float complex cexpf(float complex z)
{
    double r = exp((double)crealf(z)), y = cimagf(z);
    float p[2] = {(float)(r * cos(y)), (float)(r * sin(y))};
    float complex w;
    __builtin_memcpy(&w, p, sizeof w);
    return w;
}

float complex csqrtf(float complex z)
{
    double complex w = csqrt((double complex)z);
    float p[2] = {(float)creal(w), (float)cimag(w)};
    float complex v;
    __builtin_memcpy(&v, p, sizeof v);
    return v;
}
