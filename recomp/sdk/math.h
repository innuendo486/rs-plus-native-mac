#pragma once
#define NAN      __builtin_nanf("")
#define INFINITY __builtin_inff()
#define HUGE_VAL __builtin_huge_val()
#define isnan(x)    __builtin_isnan(x)
#define isinf(x)    __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x)  __builtin_signbit(x)
#define F(n) double n(double); float n##f(float);
F(sqrt) F(fabs) F(floor) F(ceil) F(trunc) F(rint) F(nearbyint) F(round) F(sin) F(cos) F(tan) F(atan) F(log2) F(exp2) F(log) F(exp)
#undef F
double fmod(double, double), atan2(double, double), pow(double, double), copysign(double, double), fmin(double, double), fmax(double, double), fma(double, double, double);
float fmodf(float, float), copysignf(float, float), fminf(float, float), fmaxf(float, float), fmaf(float, float, float);
double ldexp(double, int), scalbn(double, int), frexp(double, int *), modf(double, double *);
long lrint(double), lrintf(float);
long long llrint(double), llrintf(float);
