// Run from the repository root via tests/test_a2_int16.sh.
#include "test_harness.h"
#include "NAM/dsp.h"
#include "NAM/wavenet/a2_fast.h"
#include "IrBenchmark.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <random>
#include <vector>

static void check_model(const char* path)
{
    std::ifstream file(path);
    const auto model = nlohmann::json::parse(file);
    const auto weights = model.at("config").at("submodels").at(1).at("model")
                              .at("weights").get<std::vector<float>>();
    auto dsp = nam::wavenet::a2_fast::create_a2_fast_dsp(8, weights.data(), weights.size(), 48000);
    dsp->SetPrewarmOnReset(false);
    // Exercise every residual path, multiple D239 wraps, and overlapping
    // prefix moves on small blocks. Reset and reuse the same instance.
    std::mt19937 rng(42);
    std::vector<float> signal(8192);
    for (float& x : signal) x = std::uniform_real_distribution<float>(-0.8f, 0.8f)(rng);
    std::vector<float> reference;
    for (int size : {1, 7, 48, 64, 0, 48})
    {
        dsp->Reset(48000, size ? size : 48);
        std::vector<float> result(signal.size());
        for (size_t i = 0; i < signal.size();)
        {
            const size_t n = std::min<size_t>(size ? size : 1 + rng() % 48, signal.size() - i);
            auto* in = signal.data() + i;
            auto* out = result.data() + i;
            dsp->process(&in, &out, static_cast<int>(n));
            i += n;
        }
        if (reference.empty())
        {
            CHECK(std::any_of(result.begin(), result.end(), [](float x) { return x != 0; }));
            reference = result;
        }
        else CHECK(result == reference);
    }
}

int main()
{
    check_model("be100.nam");
    check_model("marshall.nam");
    for (size_t length : {1, 47, 48, 77, 255, 256})
    {
        std::vector<float> ir(length);
        for (size_t i = 0; i < length; ++i) ir[i] = std::cos(i * 0.23) * 0.05;
        IrBenchmarkResult result{};
        CHECK(BenchmarkIr(ir.data(), length, result));
        CHECK(result.snr_db > 60.);
    }
    return test_summary("full A2 and diagnostic FIR");
}
