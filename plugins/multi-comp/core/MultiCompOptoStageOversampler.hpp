// Copyright (C) 2026 Dusk Audio, GNU GPL v3.0 or later (see repository LICENSE).
// Local 2x oversampling around the Opto output stage (MultiCompOptoOutputStage.hpp).
//
// The stage's curve carries the reference's small-signal harmonics, and at the
// mode rate (96 kHz with the default 2x setting) a 20 kHz tone's upper
// harmonics fold back into the audio band (4 kHz at -84 dBFS, 16 kHz at
// -90 dBFS).  The reference does not alias.  The curve therefore runs at twice
// the mode rate between two 23-tap linear-phase half-band filters (Kaiser
// beta 8: 0.001 dB passband ripple to 24 kHz for the pair, -81 dB stopband).
//
// Latency is constant across the oversampling settings, as for the rest of
// the plugin: optoStageLatencyHost() host samples.  With oversampling off the
// half-band pair cannot be flat to the host Nyquist, so the curve then runs at
// the host rate and only the delay is applied.
//
// Opto's rates follow the 44.1 / 48 kHz host. The cell's side chain is designed
// and fitted at the mode rate of the default 2x setting there (88.2 / 96 kHz),
// and it depends on that rate, so a faster host runs Opto at the same mode rate
// rather than at twice its own: an 88.2 / 96 kHz host runs the mode at 1x for
// the 2x setting and 2x for 4x (fixedRateModeFactor; vintage FET's loop does the
// same). The stage's latency keeps its duration: 12 host samples there for the 6
// at 44.1 / 48 kHz.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <type_traits>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace duskaudio
{
inline constexpr int kOptoStageLatencyHost = 6;   // at a 44.1 / 48 kHz host

// How many times the 44.1 / 48 kHz family the host rate is: 1, 2 (88.2 / 96 kHz) or 4 (176.4 / 192 kHz and up).
inline int hostRateMultiple(double hostRate) noexcept
{
    return hostRate < 70000.0 ? 1 : hostRate < 140000.0 ? 2 : 4;
}

// The mode-rate factor of a mode that keeps a 44.1 / 48 kHz host's mode rate (Opto, vintage FET) for an
// Oversampling setting's factor (1, 2 or 4) at this host rate.
inline int fixedRateModeFactor(int settingFactor, double hostRate) noexcept
{
    return std::max(1, settingFactor / hostRateMultiple(hostRate));
}

// The output stage's latency in host samples: kOptoStageLatencyHost at 44.1 / 48 kHz, the same duration above.
inline int optoStageLatencyHost(double hostRate) noexcept
{
    return kOptoStageLatencyHost * hostRateMultiple(hostRate);
}

class OptoStageOversampler
{
public:
    // Half-band even-index taps (the centre tap is 0.5, odd offsets are 0);
    // normalised so the even taps sum to exactly 0.5 (unity DC both ways).
    static constexpr std::array<float, 12> kEven{{
        -6.7672990620e-05f, 1.5787272547e-03f, -8.3598648108e-03f,
        2.8201934508e-02f, -7.9925065056e-02f, 3.0857194109e-01f,
        3.0857194109e-01f, -7.9925065056e-02f, 2.8201934508e-02f,
        -8.3598648108e-03f, 1.5787272547e-03f, -6.7672990620e-05f}};
    // The up/down pair delays by 22 samples at the local rate: 11 mode-rate samples.
    static constexpr int kFilterDelay = 11;
    static constexpr int kMaxFactor = 4;
    // The longest delay at the mode rate: the stage's latency times the mode factor is at most 6 x 4 in every
    // configuration (kOptoStageLatencyHost x the host-rate multiple x fixedRateModeFactor() <= 6 x 4).
    static constexpr int kMaxDelay = kOptoStageLatencyHost * kMaxFactor;

    // modeFactor: the mode rate over the host rate; latencyHost: the stage's latency in host samples
    // (optoStageLatencyHost()); oversampled: the Oversampling setting asks for oversampling, so the curve runs
    // at twice the mode rate.
    void configure(int modeFactor, int latencyHost, bool oversampled) noexcept
    {
        target = std::clamp(latencyHost * std::clamp(modeFactor, 1, kMaxFactor), 0, kMaxDelay);
        active = oversampled && target >= kFilterDelay;
        pad = target - (active ? kFilterDelay : 0);
    }

    void reset() noexcept
    {
        input.fill(0.0f);
        phase0.fill(0.0f);
        phase1.fill(0.0f);
        delay.fill(0.0f);
        inputWrite = phaseWrite = delayWrite = 0;
    }

    // One mode-rate sample in, one out, delayed by delaySamples().
    template <typename Curve>
    float process(float x, const Curve& curve) noexcept
    {
        float y;
        if (active)
        {
            input[static_cast<size_t>(inputWrite)] = x;
            // Local-rate samples 2m and 2m+1 (zero-stuffed input, gain 2).
            float even = 0.0f;
            for (int i = 0; i < 12; ++i)
                even += kEven[static_cast<size_t>(i)] * at(input, inputWrite - i);
            const float upEven = 2.0f * even;
            const float upOdd = at(input, inputWrite - 5);
            inputWrite = (inputWrite + 1) % kHistory;
            phase0[static_cast<size_t>(phaseWrite)] = curve(upEven);
            phase1[static_cast<size_t>(phaseWrite)] = curve(upOdd);
            // Decimate: even taps on the 2m samples, the centre on 2m - 11.
            float down = 0.0f;
            for (int i = 0; i < 12; ++i)
                down += kEven[static_cast<size_t>(i)] * at(phase0, phaseWrite - i);
            down += 0.5f * at(phase1, phaseWrite - 6);
            phaseWrite = (phaseWrite + 1) % kHistory;
            y = down;
        }
        else
            y = curve(x);
        return delayLine(y);
    }

    // process() for n consecutive samples. Each output sums its taps in
    // process()'s order; four outputs share the instructions, and a curve with a
    // four-sample form (Curve::four, the same arithmetic as its one-sample form)
    // takes them four at a time. `scratch` holds blockScratch(n) floats.
    static constexpr int blockScratch(int n) noexcept { return 3 * (kHistory + n); }
    template <typename Curve, typename = void> struct HasFour : std::false_type {};
    template <typename Curve> struct HasFour<Curve, std::void_t<decltype(&Curve::four)>> : std::true_type {};
    template <typename Curve>
    void processBlock(const float* x, float* y, int n, const Curve& curve, float* scratch) noexcept
    {
        if (n <= 0) return;
        if (active)
        {
            float* in = scratch;                        // the ring's history, then the block
            float* even = scratch + (kHistory + n);     // the local-rate phases, likewise
            float* odd = scratch + 2 * (kHistory + n);
            // Only scalar calls can leave the history wrapped.
            if (inputWrite == 0 && phaseWrite == 0)
            {
                std::copy_n(input.data(), kHistory, in);
                std::copy_n(phase0.data(), kHistory, even);
                std::copy_n(phase1.data(), kHistory, odd);
            }
            else
            {
                for (int j = 0; j < kHistory; ++j)
                {
                    in[kHistory - 1 - j] = at(input, inputWrite - 1 - j);
                    even[kHistory - 1 - j] = at(phase0, phaseWrite - 1 - j);
                    odd[kHistory - 1 - j] = at(phase1, phaseWrite - 1 - j);
                }
            }
            for (int k = 0; k < n; ++k) in[kHistory + k] = x[k];
            // Local-rate samples 2m and 2m+1 (zero-stuffed input, gain 2), through the curve.
            int k = 0;
            for (; k + 4 <= n; k += 4)
            {
                const auto sum = filterFour(in + kHistory + k);
                if constexpr (HasFour<Curve>::value)
                {
                    const float twice[4] = {2.0f * sum[0], 2.0f * sum[1], 2.0f * sum[2], 2.0f * sum[3]};
                    Curve::four(twice, even + kHistory + k);
                    Curve::four(in + kHistory + k - 5, odd + kHistory + k);
                }
                else
                    for (int lane = 0; lane < 4; ++lane)
                    {
                        even[kHistory + k + lane] = curve(2.0f * sum[lane]);
                        odd[kHistory + k + lane] = curve(in[kHistory + k + lane - 5]);
                    }
            }
            for (; k < n; ++k)
            {
                float sum = 0.0f;
                for (int i = 0; i < 12; ++i) sum += kEven[static_cast<size_t>(i)] * in[kHistory + k - i];
                even[kHistory + k] = curve(2.0f * sum);
                odd[kHistory + k] = curve(in[kHistory + k - 5]);
            }
            // Decimate: even taps on the 2m samples, the centre on 2m - 11.
            k = 0;
            for (; k + 4 <= n; k += 4)
            {
                const auto sum = filterFour(even + kHistory + k);
                for (int lane = 0; lane < 4; ++lane)
                    y[k + lane] = sum[lane] + 0.5f * odd[kHistory + k + lane - 6];
            }
            for (; k < n; ++k)
            {
                float sum = 0.0f;
                for (int i = 0; i < 12; ++i) sum += kEven[static_cast<size_t>(i)] * even[kHistory + k - i];
                y[k] = sum + 0.5f * odd[kHistory + k - 6];
            }
            // Each scratch span includes the old history, so the last
            // kHistory values begin at n even for a shorter block.
            std::copy_n(in + n, kHistory, input.data());
            std::copy_n(even + n, kHistory, phase0.data());
            std::copy_n(odd + n, kHistory, phase1.data());
            inputWrite = phaseWrite = 0;
        }
        else
            for (int k = 0; k < n; ++k) y[k] = curve(x[k]);
        delayBlock(y, n);
    }

    // Delays a value computed at the mode rate by the stage's latency, so
    // gains and corrections applied after the stage stay aligned with it.
    int delaySamples() const noexcept { return target; }

private:
    static constexpr int kHistory = 16;

    // Each lane accumulates one consecutive output, in scalar tap order.
    // The caller provides the preceding 11 samples in the history prefix.
    static std::array<float, 4> filterFour(const float* current) noexcept
    {
        std::array<float, 4> sum{};
#if defined(__aarch64__)
        float32x4_t acc = vdupq_n_f32(0.0f);
        for (size_t i = 0; i < kEven.size(); ++i)
            acc = vaddq_f32(acc, vmulq_n_f32(vld1q_f32(current - i), kEven[i]));
        vst1q_f32(sum.data(), acc);
#else
        for (int i = 0; i < 12; ++i)
            for (int lane = 0; lane < 4; ++lane)
                sum[static_cast<size_t>(lane)] += kEven[static_cast<size_t>(i)] * current[lane - i];
#endif
        return sum;
    }

    static float at(const std::array<float, kHistory>& line, int index) noexcept
    {
        return line[static_cast<size_t>((index % kHistory + kHistory) % kHistory)];
    }

    float delayLine(float y) noexcept
    {
        if (pad <= 0) return y;
        delay[static_cast<size_t>(delayWrite)] = y;
        const int read = (delayWrite - pad + kDelayLength) % kDelayLength;
        delayWrite = (delayWrite + 1) % kDelayLength;
        return delay[static_cast<size_t>(read)];
    }

    // delayLine() for n consecutive values, in place: the first pad come out of the ring, the rest are the
    // block's own values pad places back; the ring keeps the block's newest values.
    void delayBlock(float* y, int n) noexcept
    {
        if (pad <= 0 || n <= 0) return;
        std::array<float, kMaxDelay> ahead{};
        const int lead = std::min(pad, n);
        for (int j = 0; j < lead; ++j)
            ahead[static_cast<size_t>(j)] = delay[static_cast<size_t>((delayWrite - pad + j + kDelayLength) % kDelayLength)];
        for (int j = std::max(0, n - kDelayLength); j < n; ++j)
            delay[static_cast<size_t>((delayWrite + j) % kDelayLength)] = y[j];
        delayWrite = (delayWrite + n) % kDelayLength;
        std::memmove(y + lead, y, static_cast<size_t>(n - lead) * sizeof(float));
        std::copy_n(ahead.data(), lead, y);
    }

    static constexpr int kDelayLength = kMaxDelay + 1;
    std::array<float, kHistory> input{}, phase0{}, phase1{};
    std::array<float, kDelayLength> delay{};
    int inputWrite = 0, phaseWrite = 0, delayWrite = 0;
    int target = kOptoStageLatencyHost * 2, pad = 1;
    bool active = true;
};

// The Opto loop's key at twice the host rate, for a 44.1 / 48 kHz host with oversampling off, and the audio delayed to
// meet it. The key goes up through the stage's half-band filter, which reads kDelay host samples ahead of what it
// returns; the audio waits that long ahead of the gain instead of behind the output stage, whose latency covers it, so
// the mode's latency stays what it is.
class OptoKeyDoubler
{
public:
    static constexpr int kDelay = 5;
    static_assert(kDelay <= kOptoStageLatencyHost, "the output stage's latency covers the key's");

    void reset() noexcept { key.fill(0.0f); audio.fill(0.0f); }

    // Of n host samples: keys[2 i + 1] is the key kDelay samples before keyIn[i], keys[2 i] half a sample before that,
    // audioOut[i] the audio kDelay samples before audioIn[i]. `scratch` holds kHistory + n floats; no output may alias
    // an input.
    static constexpr int kHistory = 11;
    void process(const float* keyIn, const float* audioIn, int n, float* keys, float* audioOut, float* scratch) noexcept
    {
        std::copy(key.begin(), key.end(), scratch);
        std::copy_n(keyIn, n, scratch + kHistory);
        for (int i = 0; i < n; ++i)
        {
            const float* now = scratch + kHistory + i;
            float even = 0.0f;
            for (int k = 0; k < 12; ++k) even += OptoStageOversampler::kEven[static_cast<size_t>(k)] * now[-k];
            keys[2 * i] = 2.0f * even;
            keys[2 * i + 1] = now[-kDelay];
        }
        std::copy_n(scratch + n, kHistory, key.begin());
        std::copy(audio.begin(), audio.end(), scratch);
        std::copy_n(audioIn, n, scratch + kDelay);
        std::copy_n(scratch, n, audioOut);
        std::copy_n(scratch + n, kDelay, audio.begin());
    }

    // The history alone, while the mode runs at another factor.
    void idle(const float* keyIn, const float* audioIn, int n) noexcept
    {
        keep(key, keyIn, n);
        keep(audio, audioIn, n);
    }

private:
    template <size_t N>
    static void keep(std::array<float, N>& line, const float* in, int n) noexcept
    {
        const int taken = std::min(n, static_cast<int>(N));
        std::copy(line.begin() + taken, line.end(), line.begin());
        std::copy_n(in + n - taken, taken, line.end() - taken);
    }

    std::array<float, kHistory> key{};
    std::array<float, kDelay> audio{};
};
} // namespace duskaudio
