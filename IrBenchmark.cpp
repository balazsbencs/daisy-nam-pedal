#include "IrBenchmark.h"
#include "PartitionedConvolver.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#ifndef HOST_BUILD
#include "stm32h7xx.h"
#define IR_BENCH_ITCM __attribute__((section(".itcmram_text"), noinline))
#else
#define IR_BENCH_ITCM
#endif

namespace
{
constexpr size_t block = PartitionedConvolver::kBlockSize;
constexpr size_t limit = PartitionedConvolver::kMaxTaps;
static_assert(block % 4 == 0 && limit % 2 == 0);

uint32_t Cycles()
{
#ifdef HOST_BUILD
    return 0;
#else
    return DWT->CYCCNT;
#endif
}

uint32_t Pack(int16_t lo, int16_t hi)
{
    return uint16_t(lo) | (uint32_t(uint16_t(hi)) << 16);
}

int32_t Mac(uint32_t x, uint32_t w, int32_t sum)
{
#ifdef HOST_BUILD
    return sum + int16_t(x) * int16_t(w) + int16_t(x >> 16) * int16_t(w >> 16);
#else
    return __SMLAD(x, w, sum);
#endif
}

struct DirectFir
{
    uint32_t weights[limit / 2]{};
    // Adjacent sample pairs at every starting index, including odd indices.
    uint32_t history[limit + block]{};
    float delayed[block]{};
    int16_t last = 0;
    float scale;
    size_t pairs;

    explicit DirectFir(const float* taps, size_t count)
    {
        float peak = 0, l1 = 0;
        for (size_t i = 0; i < count; ++i)
        {
            peak = std::max(peak, std::fabs(taps[i]));
            l1 += std::fabs(taps[i]);
        }
        // Rounding adds at most 128 to the integer L1 norm. Even at full
        // input level (65000 + 128) * 32767 fits in a signed accumulator.
        const float gain = std::min(32767.f / std::max(peak, 1.e-12f),
                                    65000.f / std::max(l1, 1.e-12f));
        scale = 1.f / (32767.f * gain);
        pairs = (count + 1) / 2;
        for (size_t i = 0; i < pairs; ++i)
        {
            const auto lo = 2*i+1 < count ? std::lround(taps[2*i+1] * gain) : 0L;
            weights[i] = Pack(lo, std::lround(taps[2*i] * gain));
        }
    }

    IR_BENCH_ITCM void Process(const float* in, float* out)
    {
        for (size_t i = 0; i < block; ++i)
        {
            const int16_t sample = std::lrintf(std::clamp(in[i], -1.f, 1.f) * 32767.f);
            history[limit+i] = Pack(last, sample);
            last = sample;
        }
        for (size_t i = 0; i < block; i += 4)
        {
            int32_t a = 0, b = 0, c = 0, d = 0;
            const uint32_t* x = history + limit + i;
            for (size_t k = 0; k < pairs; ++k, x -= 2)
            {
                const uint32_t w = weights[k];
                a = Mac(x[0], w, a);
                b = Mac(x[1], w, b);
                c = Mac(x[2], w, c);
                d = Mac(x[3], w, d);
            }
            std::copy_n(delayed + i, 4, out + i);
            delayed[i] = a * scale;
            delayed[i+1] = b * scale;
            delayed[i+2] = c * scale;
            delayed[i+3] = d * scale;
        }
        std::memmove(history, history + block, limit * sizeof(uint32_t));
    }
};
}

bool BenchmarkIr(const float* taps, size_t count, IrBenchmarkResult& result)
{
    if (!taps || !count || count > limit) return false;
    PartitionedConvolver fft;
    if (!fft.Init(taps, count)) return false;
    DirectFir fir(taps, count);
    float input[block], ref[block], test[block];
    uint32_t state = 1, fft_cycles = 0, fir_cycles = 0;
    double energy = 0, error = 0;
    constexpr int runs = 64;
    for (int run = -1; run < runs; ++run)
    {
        for (float& sample : input)
        {
            state = 1664525u * state + 1013904223u;
            sample = (float(state >> 8) - 8388608.f) / 16777216.f;
        }
        const uint32_t start = Cycles();
        fft.Process(input, ref, block);
        const uint32_t middle = Cycles();
        fir.Process(input, test);
        const uint32_t end = Cycles();
        if (run < 0) continue;
        fft_cycles += middle - start;
        fir_cycles += end - middle;
        for (size_t i = 0; i < block; ++i)
        {
            const double diff = ref[i] - test[i];
            energy += ref[i] * ref[i];
            error += diff * diff;
        }
    }
    const double snr = 10.0 * std::log10((energy + 1.e-30) / (error + 1.e-30));
    result = {fft_cycles / runs, fir_cycles / runs, snr};
    return true;
}
