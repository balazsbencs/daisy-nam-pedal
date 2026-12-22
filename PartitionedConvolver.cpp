#include "PartitionedConvolver.h"

#include <algorithm>
#include <cstring>

#if defined(__arm__) && !defined(HOST_BUILD)
#define NAM_IR_ITCM __attribute__((section(".itcmram_text")))
#else
#define NAM_IR_ITCM
#endif

bool PartitionedConvolver::Init(const float* ir, size_t tap_count)
{
    ready_ = false;
    if(!ir || tap_count == 0 || tap_count > kMaxTaps || !fft_.Init())
        return false;

    std::memset(ir_spectra_, 0, sizeof(ir_spectra_));
    active_partitions_ = (tap_count + kBlockSize - 1) / kBlockSize;

    for(size_t partition = 0; partition < active_partitions_; ++partition)
    {
        std::fill_n(fft_input_, kFftSize, 0.0f);
        const size_t offset = partition * kBlockSize;
        const size_t count  = std::min(kBlockSize, tap_count - offset);
        std::copy_n(ir + offset, count, fft_input_);
        fft_.Forward(fft_input_, ir_spectra_[partition]);
    }

    ready_ = true;
    Reset();
    return true;
}

void PartitionedConvolver::Reset()
{
    std::memset(input_spectra_, 0, sizeof(input_spectra_));
    std::fill_n(fft_input_, kFftSize, 0.0f);
    std::fill_n(spectrum_sum_, kFftSize, 0.0f);
    std::fill_n(ifft_output_, kFftSize, 0.0f);
    std::fill_n(overlap_, kOverlapSize, 0.0f);
    std::fill_n(delayed_output_, kBlockSize, 0.0f);
    history_write_ = 0;
}

NAM_IR_ITCM void PartitionedConvolver::MultiplyAccumulate(const float* __restrict__ x,
                                                          const float* __restrict__ h,
                                                          float* __restrict__       sum)
{
    sum[0] += x[0] * h[0];
    sum[1] += x[1] * h[1];
    for(size_t k = 1; k < kFftSize / 2; ++k)
    {
        const size_t i  = 2 * k;
        const float  xr = x[i];
        const float  xi = x[i + 1];
        const float  hr = h[i];
        const float  hi = h[i + 1];
        sum[i] += xr * hr - xi * hi;
        sum[i + 1] += xr * hi + xi * hr;
    }
}

NAM_IR_ITCM void PartitionedConvolver::Process(const float* input,
                                               float*       output,
                                               size_t       frames)
{
    if(!ready_ || frames != kBlockSize)
    {
        if(input != output)
            std::copy_n(input, frames, output);
        return;
    }

    float* __restrict__ fft_in = fft_input_;
    for(size_t i = 0; i < kBlockSize; ++i)
        fft_in[i] = input[i];
    for(size_t i = kBlockSize; i < kFftSize; ++i)
        fft_in[i] = 0.0f;

    fft_.Forward(fft_in, input_spectra_[history_write_]);

    // Bin-outer FDL complex MAC: keeps (sr, si) in FPU registers across all
    // active partitions and writes spectrum_sum_ once per bin (no zero-fill pass).
    const size_t npart = active_partitions_;
    const float* hx[kMaxPartitions];
    const float* hh[kMaxPartitions];
    size_t hist = history_write_;
    for(size_t p = 0; p < npart; ++p)
    {
        hx[p] = input_spectra_[hist];
        hh[p] = ir_spectra_[p];
        hist  = (hist == 0) ? (kMaxPartitions - 1) : (hist - 1);
    }

    float* __restrict__ sum = spectrum_sum_;
    float dc = 0.0f;
    float nyq = 0.0f;
    for(size_t p = 0; p < npart; ++p)
    {
        dc  += hx[p][0] * hh[p][0];
        nyq += hx[p][1] * hh[p][1];
    }
    sum[0] = dc;
    sum[1] = nyq;

    if(npart == kMaxPartitions)
    {
        const float* __restrict__ x0 = hx[0]; const float* __restrict__ h0 = hh[0];
        const float* __restrict__ x1 = hx[1]; const float* __restrict__ h1 = hh[1];
        const float* __restrict__ x2 = hx[2]; const float* __restrict__ h2 = hh[2];
        const float* __restrict__ x3 = hx[3]; const float* __restrict__ h3 = hh[3];
        const float* __restrict__ x4 = hx[4]; const float* __restrict__ h4 = hh[4];
        const float* __restrict__ x5 = hx[5]; const float* __restrict__ h5 = hh[5];
        for(size_t i = 2; i < kFftSize; i += 2)
        {
            float sr = x0[i] * h0[i] - x0[i + 1] * h0[i + 1];
            float si = x0[i] * h0[i + 1] + x0[i + 1] * h0[i];
            sr += x1[i] * h1[i] - x1[i + 1] * h1[i + 1];
            si += x1[i] * h1[i + 1] + x1[i + 1] * h1[i];
            sr += x2[i] * h2[i] - x2[i + 1] * h2[i + 1];
            si += x2[i] * h2[i + 1] + x2[i + 1] * h2[i];
            sr += x3[i] * h3[i] - x3[i + 1] * h3[i + 1];
            si += x3[i] * h3[i + 1] + x3[i + 1] * h3[i];
            sr += x4[i] * h4[i] - x4[i + 1] * h4[i + 1];
            si += x4[i] * h4[i + 1] + x4[i + 1] * h4[i];
            sr += x5[i] * h5[i] - x5[i + 1] * h5[i + 1];
            si += x5[i] * h5[i + 1] + x5[i + 1] * h5[i];
            sum[i]     = sr;
            sum[i + 1] = si;
        }
    }
    else
    {
        for(size_t i = 2; i < kFftSize; i += 2)
        {
            float sr = 0.0f;
            float si = 0.0f;
            for(size_t p = 0; p < npart; ++p)
            {
                const float xr = hx[p][i];
                const float xi = hx[p][i + 1];
                const float hr = hh[p][i];
                const float hi = hh[p][i + 1];
                sr += xr * hr - xi * hi;
                si += xr * hi + xi * hr;
            }
            sum[i]     = sr;
            sum[i + 1] = si;
        }
    }

    float* __restrict__ ifft_out = ifft_output_;
    fft_.Inverse(sum, ifft_out);

    float* __restrict__ ov  = overlap_;
    float* __restrict__ del = delayed_output_;
    for(size_t i = 0; i < kOverlapSize; ++i)
    {
        const float wet = ifft_out[i] + ov[i];
        output[i] = del[i];
        del[i]    = wet;
        ov[i]     = ifft_out[i + kBlockSize];
    }
    output[kOverlapSize] = del[kOverlapSize];
    del[kOverlapSize]    = ifft_out[kOverlapSize];

    history_write_ = (history_write_ + 1 == kMaxPartitions) ? 0 : (history_write_ + 1);
}
