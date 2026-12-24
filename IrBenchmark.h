#pragma once

#include <cstddef>
#include <cstdint>

struct IrBenchmarkResult
{
    uint32_t fft_cycles;
    uint32_t fir_cycles;
    double snr_db;
};

// Boot diagnostics only. Uses private filter states and never routes test audio
// to the live engine. Reports mean warm cycles and error against the FFT path.
bool BenchmarkIr(const float* taps, size_t count, IrBenchmarkResult& result);
