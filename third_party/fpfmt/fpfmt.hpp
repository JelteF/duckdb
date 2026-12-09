// fpfmt: conversion between floating-point numbers and decimal using
// "unrounded scaling".
//
// This is based on bench/uscalec/ftoa.c from github.com/rsc/fpfmt, a C
// implementation of the algorithms described in https://research.swtch.com/fp
// and proven correct in https://research.swtch.com/fp-proof. The Go standard
// library ships the same algorithms as internal/strconv/uscale.go.
//
// Copyright 2025 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>
#include <string.h>
#include "fpfmt_pow10_table.hpp"

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

namespace duckdb_fpfmt {

// mul64 returns the high 64 bits of a*b and stores the low 64 bits in *lo.
static inline uint64_t mul64(uint64_t a, uint64_t b, uint64_t *lo) {
#if defined(__SIZEOF_INT128__)
	unsigned __int128 full = (unsigned __int128)a * b;
	*lo = (uint64_t)full;
	return (uint64_t)(full>>64);
#elif defined(_MSC_VER) && defined(_M_X64)
	uint64_t hi;
	*lo = _umul128(a, b, &hi);
	return hi;
#elif defined(_MSC_VER) && defined(_M_ARM64)
	*lo = a * b;
	return __umulh(a, b);
#else
	uint64_t aLo = a & 0xFFFFFFFF, aHi = a >> 32;
	uint64_t bLo = b & 0xFFFFFFFF, bHi = b >> 32;
	uint64_t loLo = aLo * bLo, hiLo = aHi * bLo, loHi = aLo * bHi, hiHi = aHi * bHi;
	uint64_t cross = (loLo>>32) + (hiLo&0xFFFFFFFF) + loHi;
	*lo = (cross<<32) | (loLo&0xFFFFFFFF);
	return (hiLo>>32) + (cross>>32) + hiHi;
#endif
}

// clz64 returns the number of leading zero bits of x, which must be non-zero.
static inline int clz64(uint64_t x) {
#if defined(__GNUC__) || defined(__clang__)
	return __builtin_clzll(x);
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
	unsigned long index;
	_BitScanReverse64(&index, x);
	return 63 - (int)index;
#else
	int n = 0;
	while (!(x & (1ULL<<63))) {
		x <<= 1;
		n++;
	}
	return n;
#endif
}

static inline uint64_t rotateRight64(uint64_t x, int s) {
	return (x>>s) | (x<<(64-s));
}

static inline void trimZeros(uint64_t x, int p, uint64_t *xp, int *pp) {
	const uint64_t maxUint64 = ~0ULL;
	const uint64_t div1e8m = 0xc767074b22e90e21ULL;
	const uint64_t div1e4m = 0xd288ce703afb7e91ULL;
	const uint64_t div1e2m = 0x8f5c28f5c28f5c29ULL;
	const uint64_t div1e1m = 0xcccccccccccccccdULL;
	const uint64_t div1e8le = maxUint64 / 100000000;
	const uint64_t div1e4le = maxUint64 / 10000;
	const uint64_t div1e2le = maxUint64 / 100;
	const uint64_t div1e1le = maxUint64 / 10;

	uint64_t d;

	// Cut 1 zero, or else return.
	if ((d = rotateRight64(x*div1e1m, 1)) <= div1e1le) {
		x = d;
		p++;
	} else {
		*xp = x;
		*pp = p;
		return;
	}

	// Cut 8 zeros, then 4, then 2, then 1.
	if ((d = rotateRight64(x*div1e8m, 8)) <= div1e8le) {
		x = d;
		p += 8;
	}
	if ((d = rotateRight64(x*div1e4m, 4)) <= div1e4le) {
		x = d;
		p += 4;
	}
	if ((d = rotateRight64(x*div1e2m, 2)) <= div1e2le) {
		x = d;
		p += 2;
	}
	if ((d = rotateRight64(x*div1e1m, 1)) <= div1e1le) {
		x = d;
		p += 1;
	}
	*xp = x;
	*pp = p;
}

static inline void unpack64(double f, uint64_t *mp, int *ep) {
	uint64_t b;
	memcpy(&b, &f, sizeof f);
	uint64_t m = (b&((1ULL<<52)-1))<<11;
	int e = ((b>>52)&((1<<11)-1)) - 1086;
	if (e == -1086) {
		e = -1085;
		int s = clz64(m);
		m <<= s;
		e -= s;
	} else {
		m |= 1ULL<< 63;
	}
	*mp = m;
	*ep = e;
}

typedef uint64_t unrounded;

static inline uint64_t ufloor(unrounded u) { return (u+0) >> 2; }
static inline uint64_t uceil(unrounded u) { return (u+3) >> 2; }
static inline uint64_t unudge(unrounded u, int d) { return u + d; }
static inline uint64_t uround(unrounded u) { return (u + 1 + ((u>>2)&1)) >> 2; }

static inline int log10Pow2(int x) {
	return (x * 78913) >> 18;
}

static inline int log2Pow10(int x) {
	return (x * 108853) >> 15;
}

static inline int skewed(int e) {
	return (e*631305 - 261663) >> 21;
}


typedef struct Digits Digits;
struct Digits {
	uint64_t d;
	int p;
};

typedef struct Scalers Scalers;
struct Scalers {
	uint64_t pmHi;
	uint64_t pmLo;
	int s;
};

static inline Scalers prescale(int e, int p, int lp) {
	int s = -(e + lp + 3);
	Scalers pre;
	p -= pow10Min;
	pre.pmHi = pow10Tab[p][0];
	pre.pmLo = pow10Tab[p][1];
	pre.s = s;
	return pre;
}

static inline unrounded uscale(uint64_t x, Scalers c) {
	//printf("uscale x=%#llx c=%#llx %#llx %d\n", x, c.pmHi, c.pmLo, c.s);
	uint64_t mid1;
	uint64_t hi = mul64(x, c.pmHi, &mid1);
	//printf("hi=%#llx mid1=%#llx\n", hi, mid1);
	uint64_t sticky = 1;
	if ((hi & ((1ULL<<c.s)-1)) == 0) {
		uint64_t lo2;
		uint64_t mid2 = mul64(x, c.pmLo, &lo2);
		//printf("mid2=%#llx\n", mid2);
		sticky = (mid1-mid2 > 1);
		hi -= mid1 < mid2;
	}
	return (hi>>c.s) | sticky;
}

#ifdef NOT_USED
static int bitsLen64(uint64_t x) {
	return 64 - __builtin_clzll(x);
}

double pack64(uint64_t m, int e) {
	if((m & (1ULL<<52)) != 0)
		m = (m&~(1ULL<<52)) | ((uint64_t)(1075+e)<<52);
	double f;
	memcpy(&f, &m, sizeof f);
	return f;
}

double Parse(uint64_t d, int p) {
	int b = bitsLen64(d);
	int lp = log2Pow10(p);
	int e = 53 - b - lp;
	if (e > 1074)
		e = 1074;
	unrounded u = uscale(d<<(64-b), prescale(e-(64-b), p, lp));
	int adj = (u >= (1ULL<<55)-2);
	u = (u>>adj) | u&1;
	e -= adj;
	uint64_t m = uround(u);
	return pack64(m, -e);
}
#endif

// Short computes the shortest decimal d * 10**p for m * 2**e, where m is
// left-justified, b0 is the number of zero bits below the mantissa of a
// normal number (11 for double, 40 for float), and minExp is the e of the
// smallest normal number.
static inline void Short(uint64_t m, int e, int b0, int minExp, uint64_t *dp, int *pp) {
	int p;
	uint64_t min;
	int b = b0;
	if (m == 1ULL<<63 && e > minExp) {
		p = -skewed(e+b);
		min = m - (1ULL<<(b-2));
	} else {
		if (e < minExp) {
			b = b0 + (minExp - e);
		}
		p = -log10Pow2(e+b);
		min = m - (1ULL<<(b-1));
	}
	uint64_t max = m + (1ULL<<(b-1));

	int odd = (m>>b) & 1;
	Scalers pre = prescale(e, p, log2Pow10(p));
	uint64_t dmin = uceil(unudge(uscale(min, pre), +odd));
	uint64_t dmax = ufloor(unudge(uscale(max, pre), -odd));

	//printf("cshort f=%.17g m=%#llx e=%d p=%d b=%d odd=%d\nmin=%#llx max=%#llx dmin=%lld dmax=%lld d0=%lld\n",
	//	f, m, e, p, b, odd, min, max, dmin, dmax, d0);

	uint64_t d0 = dmax / 10 * 10;
	if (d0 >= dmin) {
		trimZeros(dmax/10, -(p-1), dp, pp);
		return;
	}
	uint64_t d = dmin;
	if (d < dmax)
		d = uround(uscale(m, pre));
	*dp = d;
	*pp = -p;
}

#ifdef NOT_USED
static int isDigit(char c) {
	return (unsigned char)(c-'0') <= 9;
}

static double uscalecStrtod(char *s, char *e) {
	// Read digits.
	const int maxDigits = 19;
	uint64_t d = 0;
	int frac = 0;
	int i = 0;
	int len = e - s;
	for(; i < len && isDigit(s[i]); i++)
		d = d*10 + s[i] - '0';
	if(i > maxDigits)
		return 0;
	if(i < len && s[i] == '.') {
		i++;
		for(; i < len && isDigit(s[i]); i++) {
			d = d*10 + s[i] - '0';
			frac++;
		}
		if(i == 1 || i > maxDigits+1)
			return 0;
	}
	if(i == 0)
		return 0;

	// Read exponent.
	int p = 0;
	if(i < len && (s[i] == 'e' || s[i] == 'E')) {
		i++;
		int sign = +1;
		if(i < len) {
			if(s[i] == '-') {
				sign = -1;
				i++;
			} else if(s[i] == '+') {
				i++;
			}
		}
		if(i >= len || len-i > 3)
			return 0;
		for(; i < len && isDigit(s[i]); i++)
			p = p*10 + s[i] - '0';
		p *= sign;
	}
	if(i != len)
		return 0;
	return Parse(d, p-frac);
}

#endif

static inline void unpack32(float f, uint64_t *mp, int *ep) {
	uint32_t b;
	memcpy(&b, &f, sizeof f);
	uint64_t m = (uint64_t)(b&((1U<<23)-1))<<40;
	int e = ((b>>23)&((1<<8)-1)) - 190;
	if (e == -190) {
		e = -189;
		int s = clz64(m);
		m <<= s;
		e -= s;
	} else {
		m |= 1ULL<< 63;
	}
	*mp = m;
	*ep = e;
}

// ShortestDecimal computes the shortest decimal d * 10**p that parses back
// to f (rounding half to even), choosing the one closest to f if there are
// several. f must be finite and strictly positive.
static inline void ShortestDecimal(double f, uint64_t &d, int &p) {
	uint64_t m;
	int e;
	unpack64(f, &m, &e);
	Short(m, e, 11, -1085, &d, &p);
}

static inline void ShortestDecimal(float f, uint64_t &d, int &p) {
	uint64_t m;
	int e;
	unpack32(f, &m, &e);
	Short(m, e, 40, -189, &d, &p);
}

} // namespace duckdb_fpfmt
