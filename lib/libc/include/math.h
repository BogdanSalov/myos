#ifndef MATH_H
#define MATH_H

/*
 * Mathematical functions of the C library (lib/libc/math.c, x87 and SSE instructions).
 * Programs can use float and double: the kernel saves the FPU/SSE registers
 * of every program when it switches between them
 */

#define M_PI        3.14159265358979323846
#define M_E         2.7182818284590452354
#define M_SQRT2     1.41421356237309504880
#define HUGE_VAL    __builtin_huge_val()
#define INFINITY    __builtin_inff()
#define NAN         __builtin_nanf("")

double sqrt(double x);
double fabs(double x);
double floor(double x);
double ceil(double x);
double round(double x);
double trunc(double x);
double fmod(double x, double y);
double sin(double x);
double cos(double x);
double tan(double x);
double atan(double x);
double atan2(double y, double x);
double asin(double x);
double acos(double x);
double exp(double x);
double log(double x);
double log2(double x);
double log10(double x);
double pow(double x, double y);
double hypot(double x, double y);
int isnan(double x);
int isinf(double x);

#endif
