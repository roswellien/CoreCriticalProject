// Integer division and square root do not use approximate GLSL division/sqrt.
// Finite binary32 operands, including subnormals, are normalized as integers.
float exactDivide(float a, float b) {
    uint x = floatBitsToUint(a), y = floatBitsToUint(b);
    uint sign = (x ^ y) & 0x80000000u;
    uint xm = x & 0x7fffffu, ym = y & 0x7fffffu;
    int xe = int((x >> 23) & 255u), ye = int((y >> 23) & 255u);
    if (xe == 255 || ye == 255 || (ym == 0u && ye == 0)) {
        bad = true;
        return 0.0;
    }
    if (xm == 0u && xe == 0) return uintBitsToFloat(sign);
    if (xe != 0) xm |= 0x800000u; else xe = 1;
    if (ye != 0) ym |= 0x800000u; else ye = 1;
    while (xm < 0x800000u) { xm <<= 1; --xe; }
    while (ym < 0x800000u) { ym <<= 1; --ye; }
    int shift = xm < ym ? 24 : 23;
    int e = xe - ye + 127 - (shift - 23);
    uint64_t n = uint64_t(xm) << shift;
    uint64_t q = n / uint64_t(ym), r = n % uint64_t(ym);
    if (e <= 0) {
        int s = 1 - e;
        if (s > 24) return uintBitsToFloat(sign);
        uint64_t mask = (uint64_t(1) << s) - uint64_t(1);
        uint64_t lost = q & mask, halfway = uint64_t(1) << (s - 1);
        q >>= s;
        if (lost > halfway || (lost == halfway && (r != uint64_t(0) || (q & uint64_t(1)) != uint64_t(0)))) ++q;
        return uintBitsToFloat(sign | uint(q));
    }
    uint64_t twice = r * uint64_t(2);
    if (twice > uint64_t(ym) || (twice == uint64_t(ym) && (q & uint64_t(1)) != uint64_t(0))) ++q;
    if (q == uint64_t(0x1000000u)) { q >>= 1; ++e; }
    if (e >= 255) { bad = true; return 0.0; }
    return uintBitsToFloat(sign | (uint(e) << 23) | (uint(q) & 0x7fffffu));
}

// Binary64 quotient by long division. The normalized remainder is always less
// than the 53-bit divisor; doubling it needs at most 54 bits. Generate all 53
// significand bits and retain the exact remainder for one nearest/even rounding.
double exactDivide64(double a, double b) {
    uvec2 ab=unpackDouble2x32(a), bb=unpackDouble2x32(b);
    uint64_t x=uint64_t(ab.x)|(uint64_t(ab.y)<<32);
    uint64_t y=uint64_t(bb.x)|(uint64_t(bb.y)<<32);
    uint64_t sign=(x^y)&uint64_t(0x8000000000000000UL);
    uint64_t xm=x&uint64_t(0xfffffffffffffUL), ym=y&uint64_t(0xfffffffffffffUL);
    int xe=int((x>>52)&uint64_t(2047)), ye=int((y>>52)&uint64_t(2047));
    if(xe==2047 || ye==2047 || (ym==uint64_t(0) && ye==0)) {bad=true;return 0.0;}
    if(xm==uint64_t(0) && xe==0) return packDouble2x32(uvec2(uint(sign),uint(sign>>32)));
    if(xe!=0) xm|=uint64_t(0x10000000000000UL); else xe=1;
    if(ye!=0) ym|=uint64_t(0x10000000000000UL); else ye=1;
    while(xm<uint64_t(0x10000000000000UL)) {xm<<=1;--xe;}
    while(ym<uint64_t(0x10000000000000UL)) {ym<<=1;--ye;}
    int shift=xm<ym ? 53:52;
    int e=xe-ye+1023-(shift-52);
    uint64_t q=uint64_t(0), r=xm;
    if(r>=ym) {r-=ym;q=uint64_t(1);}
    [[dont_unroll]] for(int i=0;i<shift;++i) {
        r<<=1;q<<=1;
        if(r>=ym) {r-=ym;++q;}
    }
    if(e<=0) {
        int s=1-e;
        if(s>53) return packDouble2x32(uvec2(uint(sign),uint(sign>>32)));
        uint64_t mask=(uint64_t(1)<<s)-uint64_t(1), lost=q&mask;
        uint64_t halfway=uint64_t(1)<<(s-1);
        q>>=s;
        if(lost>halfway || (lost==halfway && (r!=uint64_t(0) || (q&uint64_t(1))!=uint64_t(0)))) ++q;
        uint64_t answer=sign|q;
        return packDouble2x32(uvec2(uint(answer),uint(answer>>32)));
    }
    uint64_t twice=r*uint64_t(2);
    if(twice>ym || (twice==ym && (q&uint64_t(1))!=uint64_t(0))) ++q;
    if(q==uint64_t(0x20000000000000UL)) {q>>=1;++e;}
    if(e>=2047) {bad=true;return 0.0;}
    uint64_t answer=sign|(uint64_t(e)<<52)|(q&uint64_t(0xfffffffffffffUL));
    return packDouble2x32(uvec2(uint(answer),uint(answer>>32)));
}

// Restoring integer sqrt of a 106-bit radicand. At each iteration remainder
// is < 2*q+1; 55 bits suffice. The halfway square has fractional part 1/4,
// so an integer radicand cannot tie: round up exactly when remainder > q.
double exactSqrt64(double a) {
    uvec2 bits = unpackDouble2x32(a);
    uint64_t raw = uint64_t(bits.x) | (uint64_t(bits.y) << 32);
    if ((raw & uint64_t(0x7fffffffffffffffUL)) == uint64_t(0)) return a;
    int e = int((raw >> 52) & uint64_t(2047));
    if (e == 2047 || (bits.y & 0x80000000u) != 0u) { bad = true; return 0.0; }
    uint64_t m = raw & uint64_t(0xfffffffffffffUL);
    if (e != 0) m |= uint64_t(0x10000000000000UL); else e = 1;
    while (m < uint64_t(0x10000000000000UL)) { m <<= 1; --e; }
    e -= 1023;
    if ((e & 1) != 0) { m <<= 1; --e; }
    uint64_t lo = m << 52, hi = m >> 12;
    uint64_t q = uint64_t(0), r = uint64_t(0);
    [[dont_unroll]] for (int i = 52; i >= 0; --i) {
        int bit = i * 2;
        uint64_t pair = bit >= 64 ? (hi >> (bit - 64)) & uint64_t(3) : (lo >> bit) & uint64_t(3);
        r = (r << 2) | pair;
        uint64_t trial = (q << 2) | uint64_t(1);
        q <<= 1;
        if (r >= trial) { r -= trial; ++q; }
    }
    if (r > q) ++q;
    int resultExponent = e / 2 + 1023;
    if (q == uint64_t(0x20000000000000UL)) { q >>= 1; ++resultExponent; }
    uint64_t answer = (uint64_t(resultExponent) << 52) | (q & uint64_t(0xfffffffffffffUL));
    return packDouble2x32(uvec2(uint(answer), uint(answer >> 32)));
}

float exactSqrt32(float a) {
    uint raw = floatBitsToUint(a);
    if ((raw & 0x7fffffffu) == 0u) return a;
    int e = int((raw >> 23) & 255u);
    if (e == 255 || (raw & 0x80000000u) != 0u) { bad = true; return 0.0; }
    uint m = raw & 0x7fffffu;
    if (e != 0) m |= 0x800000u; else e = 1;
    while (m < 0x800000u) { m <<= 1; --e; }
    e -= 127;
    if ((e & 1) != 0) { m <<= 1; --e; }
    uint64_t n = uint64_t(m) << 23;
    uint64_t q = uint64_t(0), r = uint64_t(0);
    [[dont_unroll]] for (int i = 23; i >= 0; --i) {
        r = (r << 2) | ((n >> (i * 2)) & uint64_t(3));
        uint64_t trial = (q << 2) | uint64_t(1);
        q <<= 1;
        if (r >= trial) { r -= trial; ++q; }
    }
    if (r > q) ++q;
    int resultExponent = e / 2 + 127;
    if (q == uint64_t(0x1000000u)) { q >>= 1; ++resultExponent; }
    return uintBitsToFloat((uint(resultExponent) << 23) | (uint(q) & 0x7fffffu));
}

float nativeHypot(float x, float z) {
    // The admitted Windows UCRT finite _hypotf path: two MULSD, ADDSD,
    // correctly rounded SQRTSD, then CVTSD2SS. Float squares fit in binary64.
    precise double xx = double(x) * double(x);
    precise double zz = double(z) * double(z);
    precise double sum = xx + zz;
    return float(exactSqrt64(sum));
}
