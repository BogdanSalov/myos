/*
 * Mathematical functions (lib/libc/include/math.h): the x87 unit does the hard work
 * (fsin, fpatan, fyl2x, f2xm1) with 80 bit precision
 */

#include <math.h>

double sqrt(double x) {
    double r;
    asm("sqrtsd %1, %0" : "=x" (r) : "x" (x));
    return r;
}

double fabs(double x) {
    return x < 0 ? -x : x;
}

int isnan(double x) {
    return x != x;
}

int isinf(double x) {
    return !isnan(x) && isnan(x - x);
}

// x87 rounding with the given mode (0 nearest, 1 down, 2 up, 3 toward zero)
static double rnd(double x, int mode) {
    unsigned short cw, ncw;
    double r;
    asm volatile("fnstcw %0" : "=m" (cw));
    ncw = (cw & ~0x0C00) | (mode << 10);
    asm volatile("fldcw %3\n\tfrndint\n\tfldcw %2" : "=t" (r) : "0" (x), "m" (cw), "m" (ncw));
    return r;
}

double floor(double x) {
    return rnd(x, 1);
}

double ceil(double x) {
    return rnd(x, 2);
}

double trunc(double x) {
    return rnd(x, 3);
}

double round(double x) {
    return x < 0 ? -floor(-x + 0.5) : floor(x + 0.5);
}

double fmod(double x, double y) {
    double r;
    asm("1: fprem\n\tfnstsw %%ax\n\ttestw $0x400, %%ax\n\tjnz 1b" : "=t" (r) : "0" (x), "u" (y) : "ax", "cc");
    return r;
}

// fsin/fcos/fptan need |x| < 2^63: reduce first
static double reduce(double x) {
    if(x > 1e15 || x < -1e15)
        return fmod(x, 2 * M_PI);
    return x;
}

double sin(double x) {
    double r;
    asm("fsin" : "=t" (r) : "0" (reduce(x)));
    return r;
}

double cos(double x) {
    double r;
    asm("fcos" : "=t" (r) : "0" (reduce(x)));
    return r;
}

double tan(double x) {
    double r, one;
    asm("fptan" : "=t" (one), "=u" (r) : "0" (reduce(x)));
    return r;
}

double atan2(double y, double x) {
    double r;
    asm("fpatan" : "=t" (r) : "0" (x), "u" (y) : "st(1)");
    return r;
}

double atan(double x) {
    return atan2(x, 1.0);
}

double asin(double x) {
    return atan2(x, sqrt(1 - x * x));
}

double acos(double x) {
    return atan2(sqrt(1 - x * x), x);
}

// y * log2(x)
static double yl2x(double y, double x) {
    double r;
    asm("fyl2x" : "=t" (r) : "0" (x), "u" (y) : "st(1)");
    return r;
}

double log2(double x) {
    if(x < 0)
        return NAN;
    return yl2x(1.0, x);
}

double log(double x) {
    if(x < 0)
        return NAN;
    return yl2x(0.69314718055994530942, x);     // ln 2 * log2 x
}

double log10(double x) {
    if(x < 0)
        return NAN;
    return yl2x(0.30102999566398119521, x);     // log10 2 * log2 x
}

// 2^x = 2^int * 2^frac (f2xm1 needs |frac| <= 1)
static double exp2(double x) {
    if(isnan(x))
        return x;
    if(x > 1024)
        return INFINITY;
    if(x < -1100)
        return 0;
    double i = round(x);
    double f = x - i, r;
    asm("f2xm1" : "=t" (r) : "0" (f));
    r += 1;
    asm("fscale" : "=t" (r) : "0" (r), "u" (i));
    return r;
}

double exp(double x) {
    return exp2(x * 1.44269504088896340736);    // x * log2 e
}

double pow(double x, double y) {
    if(y == 0)
        return 1;
    if(x == 0)
        return y > 0 ? 0 : INFINITY;
    if(x < 0) {
        // Only whole exponents
        if(y != floor(y))
            return NAN;
        double r = exp2(y * log2(-x));
        return (fmod(y, 2) != 0) ? -r : r;
    }
    return exp2(y * log2(x));
}

double hypot(double x, double y) {
    return sqrt(x * x + y * y);
}
