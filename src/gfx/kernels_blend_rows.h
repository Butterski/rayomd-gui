// SPDX-License-Identifier: Apache-2.0
// The rows of kernels_blend.cpp in SIMD, which includes this twice, in a namespace for each instruction
// set, after RGUI_ISA (the attribute of its functions), kStep (pixels in a register) and the few
// operations that differ in name. No other file includes it.

// Rows of pixels, a register at a time and then the rest one by one, through Op::Of(dst, src).
template <class Op>
RGUI_ISA void Rows(uint32_t* dst, const uint32_t* src, size_t n) {
    size_t i = 0;
    for (; i + kStep <= n; i += kStep) Store(dst + i, Op::Of(Load(dst + i), Load(src + i)));
    for (; i < n; i++) dst[i] = First(Op::Of(One(dst[i]), One(src[i])));
}

// A mode in words: Op::B of the channels and their alphas.
template <class Op>
struct InWords {
    RGUI_ISA static inline Words Half(Words d, Words s) {
        const Words sa = Alphas(s), da = Alphas(d), full = All(255);
        const Words outside = Add(Mul(s, Sub(full, da)), Mul(d, Sub(full, sa)));
        return Over255(Add(outside, Op::B(d, s, da, sa)));
    }
    RGUI_ISA static inline Words Of(Words d, Words s) { return Pack(Half(Low(d), Low(s)), Half(High(d), High(s))); }
};

struct Multiply {
    RGUI_ISA static inline Words B(Words d, Words s, Words, Words) { return Mul(s, d); }
};
struct Screen {
    RGUI_ISA static inline Words B(Words d, Words s, Words da, Words sa) {
        return Sub(Add(Mul(s, da), Mul(d, sa)), Mul(s, d));
    }
};
struct Darken {
    RGUI_ISA static inline Words B(Words d, Words s, Words da, Words sa) { return Least(Mul(s, da), Mul(d, sa)); }
};
struct Lighten {
    RGUI_ISA static inline Words B(Words d, Words s, Words da, Words sa) { return Most(Mul(s, da), Mul(d, sa)); }
};
RGUI_ISA inline Words Light(Words d, Words s, Words da, Words sa, Words high) {
    const Words dark = Twice(Mul(s, d)), bright = Sub(Mul(sa, da), Twice(Mul(Sub(da, d), Sub(sa, s))));
    return Choose(high, bright, dark);
}
struct HardLight {
    RGUI_ISA static inline Words B(Words d, Words s, Words da, Words sa) {
        return Light(d, s, da, sa, Greater(Twice(s), sa));
    }
};
struct Overlay {
    RGUI_ISA static inline Words B(Words d, Words s, Words da, Words sa) {
        return Light(d, s, da, sa, Greater(Twice(d), da));
    }
};
struct Difference {
    RGUI_ISA static inline Words B(Words d, Words s, Words da, Words sa) {
        const Words one = Mul(s, da), other = Mul(d, sa), sum = Add(one, other);
        return Choose(OfAlpha(), Sub(sum, Mul(s, d)), Sub(sum, Twice(Least(one, other))));
    }
};
struct Exclusion {
    RGUI_ISA static inline Words B(Words d, Words s, Words da, Words sa) {
        const Words sum = Add(Mul(s, da), Mul(d, sa)), both = Mul(s, d);
        return Sub(sum, Choose(OfAlpha(), both, Twice(both)));
    }
};

// A mode in floats, a pixel in four of them.
template <class Op>
struct InFloats {
    RGUI_ISA static inline Dwords Pixel(Dwords d8, Dwords s8) {
        const Floats d = ToFloats(d8), s = ToFloats(s8), da = AlphasOf(d), sa = AlphasOf(s), full = AllOf(255);
        const Floats outside = AddOf(MulOf(s, SubOf(full, da)), MulOf(d, SubOf(full, sa)));
        const Floats sum = AddOf(outside, Op::B(d, s, da, sa));
        return ToWhole(AddOf(MulOf(sum, AllOf(1.0f / 255)), AllOf(0.5f)));
    }
    RGUI_ISA static inline Words Of(Words d, Words s) {
        const Words d0 = Low(d), d1 = High(d), s0 = Low(s), s1 = High(s);
        return Pack(PackDwords(Pixel(LowDwords(d0), LowDwords(s0)), Pixel(HighDwords(d0), HighDwords(s0))),
                    PackDwords(Pixel(LowDwords(d1), LowDwords(s1)), Pixel(HighDwords(d1), HighDwords(s1))));
    }
};

struct ColorDodge {
    RGUI_ISA static inline Floats B(Floats d, Floats s, Floats da, Floats sa) {
        const Floats full = MulOf(sa, da), rest = SubOf(sa, s);
        const Floats part = LeastOf(DivOf(MulOf(d, MulOf(sa, sa)), MostOf(rest, AllOf(1))), full);
        return Unless(LessEqual(d, AllOf(0)), ChooseOf(LessEqual(rest, AllOf(0)), full, part));
    }
};
struct ColorBurn {
    RGUI_ISA static inline Floats B(Floats d, Floats s, Floats da, Floats sa) {
        const Floats full = MulOf(sa, da), rest = SubOf(da, d);
        const Floats part = SubOf(full, LeastOf(DivOf(MulOf(rest, MulOf(sa, sa)), MostOf(s, AllOf(1))), full));
        return ChooseOf(LessEqual(rest, AllOf(0)), full, Unless(LessEqual(s, AllOf(0)), part));
    }
};
struct SoftLight {
    RGUI_ISA static inline Floats B(Floats d, Floats s, Floats da, Floats sa) {
        const Floats one = AllOf(1), under = DivOf(d, MostOf(da, one)), over = DivOf(s, MostOf(sa, one));
        const Floats twice = SubOf(AddOf(over, over), one);  // -1 to 1
        const Floats dark = MulOf(under, SubOf(one, under));
        const Floats cubic = MulOf(AddOf(MulOf(SubOf(MulOf(AllOf(16), under), AllOf(12)), under), AllOf(4)), under);
        const Floats light = SubOf(ChooseOf(LessEqual(under, AllOf(0.25f)), cubic, RootOf(under)), under);
        const Floats value = AddOf(under, MulOf(twice, ChooseOf(LessEqual(twice, AllOf(0)), dark, light)));
        return MulOf(MulOf(sa, da), value);
    }
};

RGUI_ISA inline Words Part(Words d, Words s, Words share) {
    return Over255(Add(Mul(d, Sub(All(255), share)), Mul(s, share)));
}

RGUI_ISA void Between(uint32_t* dst, const uint32_t* src, const uint8_t* share, size_t n) {
    size_t i = 0;
    for (; i + kStep <= n; i += kStep) {
        const Words d = Load(dst + i), s = Load(src + i), k = Spread(share + i);
        Store(dst + i, Pack(Part(Low(d), Low(s), Low(k)), Part(High(d), High(s), High(k))));
    }
    for (; i < n; i++) {
        const Words out = Part(Low(One(dst[i])), Low(One(src[i])), All(share[i]));
        dst[i] = First(Pack(out, out));
    }
}

RGUI_ISA void Scale(uint32_t* out, const uint32_t* src, const uint8_t* share, size_t n) {
    size_t i = 0;
    for (; i + kStep <= n; i += kStep) {
        const Words s = Load(src + i), k = Spread(share + i);
        Store(out + i, Pack(Over255(Mul(Low(s), Low(k))), Over255(Mul(High(s), High(k)))));
    }
    for (; i < n; i++) {
        const Words s = Over255(Mul(Low(One(src[i])), All(share[i])));
        out[i] = First(Pack(s, s));
    }
}

RGUI_ISA void Luminosity(uint8_t* out, const uint32_t* src, uint32_t ground, size_t n) {
    const Words under = Low(EachPixel(ground)), full = All(255), weights = Low(EachPixel(0x004D971C));  // 77, 151, 28
    size_t i = 0;
    for (; i + kStep <= n; i += kStep) {
        const Words s = Load(src + i), s0 = Low(s), s1 = High(s);
        const Words c0 = Both(Add(s0, Over255(Mul(under, Sub(full, Alphas(s0))))), full);
        const Words c1 = Both(Add(s1, Over255(Mul(under, Sub(full, Alphas(s1))))), full);
        StoreBytes(out + i, Upper(SumOfFours(c0, c1, weights)));
    }
    LuminosityScalar(out + i, src + i, ground, n - i);
}
