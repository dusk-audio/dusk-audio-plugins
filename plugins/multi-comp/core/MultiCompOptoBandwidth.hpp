// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
#pragma once

#include "MultiCompOversampler.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace duskaudio
{
// Above 48 kHz the optical reference limits both audio and detector bandwidth.
// Keep the input filter in host samples, independent of the oversampling selector.
class OptoBandwidth
{
public:
    static bool halfDetectorRate(double rate) noexcept { return rate >= 176400.0 && rate <= 192000.0; }
    static int delay(double rate) noexcept
    {
        if (halfDetectorRate(rate)) return 48;
        return rate >= 88200.0 && rate <= 96000.0 ? 32 : 0;
    }

    void prepare(int blockSize, double rate)
    {
        history = 2 * delay(rate);
        for (auto& line : lines) line.assign(history + 2 * static_cast<size_t>(blockSize), 0.0f);
    }

    void reset() noexcept
    {
        for (auto& line : lines)
            if (!line.empty()) std::fill_n(line.begin(), history, 0.0f);
    }

    void process(const float* audio, const float* key, int n, const float*& filteredAudio,
                 const float*& filteredKey) noexcept
    {
        // Lookahead, M/S, key EQ and external routing can all separate the streams.
        // Reuse a render only when the full convolution inputs match, including the
        // tail from before a change. Keep both histories ready for the next split.
        const bool same = std::memcmp(audio, key, n * sizeof(float)) == 0
            && std::memcmp(lines[0].data(), lines[1].data(), history * sizeof(float)) == 0;
        filteredAudio = filter(lines[0].data(), audio, n);
        if (same)
        {
            std::copy_n(lines[0].data(), history, lines[1].data());
            filteredKey = filteredAudio;
        }
        else
            filteredKey = filter(lines[1].data(), key, n);
    }

private:
    int history = 0;
    std::array<std::vector<float>, 2> lines;

    const float* filter(float* line, const float* input, int n) const noexcept
    {
        if (history == 64)
        {
            // 65-tap unity-DC Kaiser sinc, beta 9.9, cutoff 25.63/96 cycles per sample.
            // Measured roll-off starts above 20 kHz and scales with host rate.
            static constexpr float taps[33] = {
                5.33957326383e-01f, 3.15052104742e-01f, -3.30884628789e-02f, -9.66372287962e-02f,
                3.05998981148e-02f, 4.88508160710e-02f, -2.68297051869e-02f, -2.65902055267e-02f,
                2.22618335129e-02f, 1.38904818958e-02f, -1.74319296556e-02f, -6.32580200291e-03f,
                1.28306814117e-02f, 1.99735720127e-03f, -8.82825273938e-03f, 2.09871590518e-04f,
                5.63459673042e-03f, -1.08051751992e-03f, -3.29923614848e-03f, 1.19363318285e-03f,
                1.74334734410e-03f, -9.57914551608e-04f, -8.09912979685e-04f, 6.31801821485e-04f,
                3.15934584412e-04f, -3.50416984593e-04f, -9.38514012147e-05f, 1.60505427742e-04f,
                1.54676060029e-05f, -5.68087683915e-05f, 1.71845815890e-06f, 1.25767785261e-05f,
                -1.04452485573e-06f,
            };
            return convolve<32>(line, input, n, taps);
        }
        // Unity-DC 97-tap windowed sinc, cutoff 0.127 cycles/sample, Kaiser beta 8.
        // Centre followed by symmetric pairs, about -0.03 dB at 20 kHz and -83 dB at
        // 30 kHz for a 192 kHz host. The centre tap occupies its own sample.
        static constexpr float taps[49] = {
            2.54007113661e-01f, 2.27526277274e-01f, 1.58078706191e-01f, 7.10997447049e-02f, -3.89572764617e-03f,
            -4.58505400998e-02f, -4.98881312869e-02f, -2.69615903266e-02f, 3.59679724266e-03f, 2.42355279236e-02f,
            2.68030392705e-02f, 1.43003496687e-02f, -3.14315414040e-03f, -1.50513026210e-02f, -1.61780265918e-02f,
            -8.20619945989e-03f, 2.59243811909e-03f, 9.70692627496e-03f, 9.99815862714e-03f, 4.73576652532e-03f,
            -2.00922477882e-03f, -6.20161581621e-03f, -6.07868341927e-03f, -2.65191516315e-03f, 1.45365905521e-03f,
            3.82022596915e-03f, 3.54547791838e-03f, 1.40491205833e-03f, -9.72127138120e-04f, -2.22006572931e-03f,
            -1.94080948986e-03f, -6.87026341531e-04f, 5.91804228508e-04f, 1.18855941371e-03f, 9.71951460629e-04f,
            3.00675324606e-04f, -3.19794364990e-04f, -5.66998920888e-04f, -4.28772345380e-04f, -1.12218030505e-04f,
            1.46378811708e-04f, 2.27190990894e-04f, 1.55146925656e-04f, 3.24639854469e-05f, -5.09536012260e-05f,
            -6.62703280863e-05f, -3.79380668396e-05f, -5.44759127087e-06f, 8.79850359758e-06f,
        };
        return convolve<48>(line, input, n, taps);
    }

    template<int radius>
    static const float* convolve(float* line, const float* input, int n, const float (&taps)[radius + 1]) noexcept
    {
        constexpr int history = 2 * radius;
        std::copy_n(input, n, line + history);
        float* out = line + history + n;
        for (int i = 0; i < n; ++i) out[i] = taps[0] * line[radius + i];
        halfbandSums<radius, 1>(out, line, n, taps + 1, out);
        std::memmove(line, line + n, history * sizeof(float));
        return out;
    }
};
} // namespace duskaudio
