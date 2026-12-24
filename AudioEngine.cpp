#include "AudioEngine.h"
#include "IRLoader.h"

#if defined(__arm__) && !defined(HOST_BUILD)
#define NAM_ENG_ITCM __attribute__((section(".itcmram_text")))
#else
#define NAM_ENG_ITCM
#endif

void AudioEngine::Init(size_t block_size, float sample_rate)
{
    (void)block_size;
    eq_.Reset(sample_rate);
    gate_.Init(sample_rate);
    compressor_.Init(sample_rate);
    delay_.Init(sample_rate);
}

NAM_ENG_ITCM void AudioEngine::Process(const float* in, float* out, size_t frames)
{
    if (frames > kMaxBlock)
    {
        for (size_t i = 0; i < frames; ++i)
            out[i] = 0.0f;
        return;
    }

    if (muted_.load())
    {
        // Preset change in progress — output silence, run no DSP.
        for (size_t i = 0; i < frames; ++i)
            out[i] = 0.0f;
        return;
    }

    float gain = input_gain_.load();
    float vol  = output_vol_.load();
    bool  bp   = bypass_.load();

    if (bp)
    {
        // Clean passthrough.
        for (size_t i = 0; i < frames; ++i)
            out[i] = in[i];
        return;
    }

    // Apply input gain into scratch buffer.
    for (size_t i = 0; i < frames; ++i)
        scratch_in_[i] = in[i] * gain;

#if NAM_ENABLE_REALTIME_EFFECTS
    if (gate_.Enabled())
        gate_.Process(scratch_in_, frames);
    if (compressor_.Enabled())
        compressor_.Process(scratch_in_, frames);
#endif

    // NAM model stage.
    nam::DSP* model = active_model_.load();
    if (model)
    {
#if defined(NAM_ENABLE_AUDIO_DIAGNOSTICS) && NAM_ENABLE_AUDIO_DIAGNOSTICS && !defined(HOST_BUILD)
        uint32_t nam_t0 = DWT->CYCCNT;
#endif
        float* inp = scratch_in_;
        float* outp = scratch_out_;
        model->process(&inp, &outp, static_cast<int>(frames));
#if defined(NAM_ENABLE_AUDIO_DIAGNOSTICS) && NAM_ENABLE_AUDIO_DIAGNOSTICS && !defined(HOST_BUILD)
        uint32_t nam_cyc = DWT->CYCCNT - nam_t0;
        if (nam_cyc > diag_nam_max_cyc_) diag_nam_max_cyc_ = nam_cyc;
#endif
    }
    else
    {
        // No model loaded — clean copy through.
        for (size_t i = 0; i < frames; ++i)
            scratch_out_[i] = scratch_in_[i];
    }

    // IR convolution stage.
    IIRConvolver* ir = active_ir_.load();
    if (ir)
    {
#if defined(NAM_ENABLE_AUDIO_DIAGNOSTICS) && NAM_ENABLE_AUDIO_DIAGNOSTICS && !defined(HOST_BUILD)
        uint32_t ir_t0 = DWT->CYCCNT;
#endif
        ir->Process(scratch_out_, scratch_out_, frames);
#if defined(NAM_ENABLE_AUDIO_DIAGNOSTICS) && NAM_ENABLE_AUDIO_DIAGNOSTICS && !defined(HOST_BUILD)
        uint32_t ir_cyc = DWT->CYCCNT - ir_t0;
        if (ir_cyc > diag_ir_max_cyc_) diag_ir_max_cyc_ = ir_cyc;
#endif
    }

#if NAM_ENABLE_REALTIME_EFFECTS
    eq_.Process(scratch_out_, frames);
    if (delay_.Enabled())
        delay_.Process(scratch_out_, frames);
#endif

    // Apply output volume and write result.
    for (size_t i = 0; i < frames; ++i)
        out[i] = scratch_out_[i] * vol;
}

std::unique_ptr<nam::DSP> AudioEngine::SwapModel(std::unique_ptr<nam::DSP> next)
{
    nam::DSP* raw_next = next.get();

    // Transfer ownership to model_owner_ so we hold the new object's lifetime.
    // Swap the old raw pointer out of active_model_ and return its owner.
    std::unique_ptr<nam::DSP> old = std::move(model_owner_);
    model_owner_ = std::move(next);
    active_model_.store(raw_next);  // atomic — callback sees new model immediately

    return old;  // caller disposes the old model safely from the main loop
}

IIRConvolver* AudioEngine::SwapIR(IIRConvolver* next)
{
    IIRConvolver* old = ir_owner_;
    ir_owner_         = next;
    active_ir_.store(next);  // atomic
    return old;
}

void AudioEngine::SetNoiseGate(bool enabled, float threshold_db)
{
    gate_.SetThresholdDb(threshold_db);
    gate_.SetEnabled(enabled);
}

void AudioEngine::SetCompressor(bool enabled, float threshold_db, float ratio, float attack_ms, float release_ms)
{
    compressor_.SetParams(threshold_db, ratio, attack_ms, release_ms);
    compressor_.SetEnabled(enabled);
}

void AudioEngine::SetDelay(bool enabled, float time_ms, float repeats, float mix, float tone)
{
    delay_.SetParams(time_ms, repeats, mix, tone);
    delay_.SetEnabled(enabled);
}
