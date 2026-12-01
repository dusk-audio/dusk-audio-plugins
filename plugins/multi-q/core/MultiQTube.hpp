// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF — ISC; Dear ImGui — MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// MultiQTube.hpp — the Multi-Q 2 "Tube" character.
//
// A passive program equalizer followed by a passive midrange equalizer, each a
// network of resistors, capacitors and inductors with a makeup amplifier behind
// it (MultiQTubeNetwork.hpp; values fitted to the reference units). The low
// boost and low cut act on different corner frequencies and load each other, the
// high boost resonates against the high cut's capacitor, the dip is shallower
// where a peak lowers the impedance that feeds it: all of that comes from solving
// the networks, not from per-control filters.
//
// The path runs at 88.2 kHz or above at every standard host rate from 22.05 kHz
// up: four times the host rate below 40 kHz, twice it from 40 kHz (44.1, 48), the
// host rate from 80 kHz (88.2 and up). The Oversampling setting can raise it
// further.
// Each unit has an IN switch, as on the reference: off, the program unit plays a fixed
// out path and the midrange unit its network at rest; both amplifiers stay in. With the
// mid section off (its power) the midrange unit is out of the path entirely.

#pragma once

#include "../SafeFloat.h"
#include "../../shared-daf/dsp/DuskDenormals.hpp"
#include "../../shared-daf/dsp/DuskOversampler.hpp"
#include "MultiQOversamplerDelay.hpp"
#include "MultiQTubeNetwork.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace duskaudio
{

class MultiQTube
{
public:
    struct Parameters
    {
        float lfBoostGain = 0.0f;        // knob 0..10
        float lfBoostFreq = 60.0f;       // 20, 30, 60, 100 Hz
        float lfAttenGain = 0.0f;        // knob 0..10

        float hfBoostGain = 0.0f;        // knob 0..10
        float hfBoostFreq = 8000.0f;     // 3, 4, 5, 8, 10, 12, 16 kHz
        float hfBoostBandwidth = 0.5f;   // 0 (sharp) .. 1 (broad)

        float hfAttenGain = 0.0f;        // knob 0..10
        float hfAttenFreq = 10000.0f;    // 5, 10, 20 kHz
        bool  programIn = true;          // IN switch: off takes the network out, the amplifier stays

        bool  midEnabled = true;         // the midrange unit in the path at all (its power)
        bool  midIn = true;              // IN switch: off plays the network at rest, the amplifier stays
        float midLowFreq = 500.0f;       // 200, 300, 500, 700, 1000 Hz
        float midLowPeak = 0.0f;         // knob 0..10
        float midDipFreq = 700.0f;       // 200 Hz .. 7 kHz, eleven positions
        float midDip = 0.0f;             // knob 0..10
        float midHighFreq = 3000.0f;     // 1.5, 2, 3, 4, 5 kHz
        float midHighPeak = 0.0f;        // knob 0..10

        float inputGain = 0.0f;          // dB
        float outputGain = 0.0f;         // dB
        float tubeDrive = 0.3f;
        bool  bypass = false;

        bool operator==(const Parameters& o) const
        {
            return lfBoostGain == o.lfBoostGain && lfBoostFreq == o.lfBoostFreq
                && lfAttenGain == o.lfAttenGain && hfBoostGain == o.hfBoostGain
                && hfBoostFreq == o.hfBoostFreq && hfBoostBandwidth == o.hfBoostBandwidth
                && hfAttenGain == o.hfAttenGain && hfAttenFreq == o.hfAttenFreq
                && programIn == o.programIn && midIn == o.midIn
                && midEnabled == o.midEnabled && midLowFreq == o.midLowFreq
                && midLowPeak == o.midLowPeak && midDipFreq == o.midDipFreq
                && midDip == o.midDip && midHighFreq == o.midHighFreq
                && midHighPeak == o.midHighPeak && inputGain == o.inputGain
                && outputGain == o.outputGain && tubeDrive == o.tubeDrive
                && bypass == o.bypass;
        }
        bool operator!=(const Parameters& o) const { return !(*this == o); }
    };

    // Switch positions, in Hz. A parameter's frequency selects the nearest position.
    static constexpr float kLfHz[4] = { 20.0f, 30.0f, 60.0f, 100.0f };
    static constexpr float kHfBoostHz[7] = { 3000.0f, 4000.0f, 5000.0f, 8000.0f, 10000.0f, 12000.0f, 16000.0f };
    static constexpr float kHfAttenHz[3] = { 5000.0f, 10000.0f, 20000.0f };
    static constexpr float kMidLowHz[5] = { 200.0f, 300.0f, 500.0f, 700.0f, 1000.0f };
    static constexpr float kMidDipHz[11] = { 200.0f, 300.0f, 500.0f, 700.0f, 1000.0f, 1500.0f,
                                             2000.0f, 3000.0f, 4000.0f, 5000.0f, 7000.0f };
    static constexpr float kMidHighHz[5] = { 1500.0f, 2000.0f, 3000.0f, 4000.0f, 5000.0f };

    static tubenet::EqpSettings programSettings(const Parameters& p) noexcept
    {
        tubenet::EqpSettings s;
        s.lfFreq = nearest(kLfHz, 4, p.lfBoostFreq);
        s.hfFreq = nearest(kHfBoostHz, 7, p.hfBoostFreq);
        s.hfAttenFreq = nearest(kHfAttenHz, 3, p.hfAttenFreq);
        s.lfBoost = knob(p.lfBoostGain);
        s.lfAtten = knob(p.lfAttenGain);
        s.hfBoost = knob(p.hfBoostGain);
        s.hfBandwidth = knob(p.hfBoostBandwidth * 10.0f);
        s.hfAtten = knob(p.hfAttenGain);
        s.in = p.programIn;
        return s;
    }

    static tubenet::MeqSettings midSettings(const Parameters& p) noexcept
    {
        tubenet::MeqSettings s;
        s.lowFreq = nearest(kMidLowHz, 5, p.midLowFreq);
        s.dipFreq = nearest(kMidDipHz, 11, p.midDipFreq);
        s.highFreq = nearest(kMidHighHz, 5, p.midHighFreq);
        s.lowPeak = knob(p.midLowPeak);
        s.dip = knob(p.midDip);
        s.highPeak = knob(p.midHighPeak);
        s.in = p.midIn;
        return s;
    }

    // Small-signal magnitude response in dB at each of `hz`, for curve displays. Runs the
    // same networks the audio path does; not for the audio thread (it solves per frequency).
    static void responseDb(const Parameters& p, const float* hz, int count, float* db) noexcept
    {
        tubenet::StateSpace eqp, meq;
        const bool okE = tubenet::buildEqp(programSettings(p), eqp);
        const bool okM = p.midEnabled && tubenet::buildMeq(midSettings(p), meq);
        const double trim = static_cast<double>(p.inputGain) + static_cast<double>(p.outputGain);
        for (int i = 0; i < count; ++i)
        {
            const double f = std::max(1.0, static_cast<double>(hz[i]));
            double mag2 = 1.0;
            if (okE)
                mag2 *= tubenet::norm2(tubenet::analogResponse(eqp, f)
                                       * tubenet::ampResponse(tubenet::kEqpAmpGain, tubenet::kEqpAmpLowPassHz, f));
            if (okM)
                mag2 *= tubenet::norm2(tubenet::analogResponse(meq, f)
                                       * tubenet::ampResponse(tubenet::kMeqAmpGain, tubenet::kMeqAmpLowPassHz, f));
            db[i] = static_cast<float>(10.0 * std::log10(std::max(mag2, 1e-30)) + trim);
        }
    }

    void prepare(double sampleRate, int /*samplesPerBlock*/, int numChannels)
    {
        baseSampleRate = sampleRate;
        channels = std::clamp(numChannels, 1, kChannels);
        for (int mode = 0; mode < 3; ++mode)
        {
            const int f = factorForMode(mode);
            osDelay[static_cast<size_t>(mode)] = f > 1 ? measureOversamplerDelay<OversamplerWide>(f) + 1.0 / f : 0.0;
        }
        osFactor = factorForMode(osMode);
        for (auto& os : oversamplers) { os.setFactor(osFactor); os.reset(); }
        configureRate();
        reset();
    }

    void reset()
    {
        for (auto& os : oversamplers) os.reset();
        eqpFilter.reset();
        meqFilter.reset();
        for (auto& a : eqpAmp) a.reset();
        for (auto& a : meqAmp) a.reset();
        for (double& v : alignDelay) v = 0.0;
        eqpFade = meqFade = 0.0;
        driveRamp = 0;
        snap = true;
        untilUpdate = 0;   // the next sample lands on the targets, not on what was playing
    }

    void setParameters(const Parameters& newParams)
    {
        params = newParams;
    }

    const Parameters& getParameters() const { return params; }

    // Oversampling setting: 0 = Off, 1 = 2x, 2 = 4x. The path keeps to 88.2 kHz or above
    // at every standard host rate (see the file comment), so Off and 2x are the same thing
    // at 44.1 and 48 kHz, and all three are 4x below 40 kHz.
    void setOversampling(int mode)
    {
        mode = std::clamp(mode, 0, 2);
        if (mode == osMode)
            return;
        osMode = mode;
        const int f = factorForMode(mode);
        if (f == osFactor)
            return;
        osFactor = f;
        for (auto& os : oversamplers) os.setFactor(f);
        configureRate();
        reset();
    }

    // Delay, in host-rate samples, the path renders at Oversampling `mode`: the oversampler's
    // round trip plus one sample at the oversampled rate, which brings it to a whole number
    // of host samples (62.5 + 0.5 at 2x, 65.75 + 0.25 at 4x), so the reported latency is
    // the rendered delay and not its rounding.
    double oversamplingDelay(int mode) const noexcept
    {
        return osDelay[static_cast<size_t>(std::clamp(mode, 0, 2))];
    }

    // Process channel buffers in place.
    void process(float* const* channelData, int numChans, int numSamples)
    {
        ScopedFlushDenormals noDenormals;
        if (params.bypass || numSamples <= 0)
            return;

        const int chans = std::min(numChans, channels);
        const float inGain = std::abs(params.inputGain) > 0.01f ? std::pow(10.0f, params.inputGain / 20.0f) : 1.0f;
        const float outGain = std::abs(params.outputGain) > 0.01f ? std::pow(10.0f, params.outputGain / 20.0f) : 1.0f;

        eqpTarget = programSettings(params);
        meqTarget = midSettings(params);
        midTarget = params.midEnabled ? 1.0 : 0.0;
        driveTarget = driveScale(params.tubeDrive);

        float phases[kChannels][4];
        for (int i = 0; i < numSamples; ++i)
        {
            for (int ch = 0; ch < chans; ++ch)
            {
                const float in = channelData[ch][i];
                oversamplers[static_cast<size_t>(ch)].upsampleSample(safeIsFinite(in) ? in * inGain : 0.0f, phases[ch]);
            }
            for (int ph = 0; ph < osFactor; ++ph)
            {
                if (untilUpdate <= 0)
                    update();
                --untilUpdate;
                eqpFilter.advance();
                const bool mid = midMix > 0.0 || midStep != 0.0;
                if (mid)
                    meqFilter.advance();
                midMix = std::clamp(midMix + midStep, 0.0, 1.0);
                eqpFade = std::max(0.0, eqpFade - fadeStep);
                meqFade = std::max(0.0, meqFade - fadeStep);
                // Smooth at both ends: a straight fade has a corner where it starts and stops.
                const double eqpOldGain = eqpFade * eqpFade * (3.0 - 2.0 * eqpFade);
                const double meqOldGain = meqFade * meqFade * (3.0 - 2.0 * meqFade);
                if (driveRamp > 0)
                {
                    driveNow = --driveRamp == 0 ? driveGoal : driveNow + driveStep;
                    for (auto& a : eqpAmp) a.setDrive(driveNow);
                    for (auto& a : meqAmp) a.setDrive(driveNow);
                }
                for (int ch = 0; ch < chans; ++ch)
                {
                    const double in = static_cast<double>(phases[ch][ph]);
                    double net = eqpFilter.tick(ch, in);
                    if (eqpFade > 0.0)
                        net += eqpOldGain * (eqpOld.tick(ch, in) - net);   // the design before the switch, fading out
                    double v = eqpAmp[static_cast<size_t>(ch)].process(net);
                    if (mid)
                    {
                        double mnet = meqFilter.tick(ch, v);
                        if (meqFade > 0.0)
                            mnet += meqOldGain * (meqOld.tick(ch, v) - mnet);
                        const double m = meqAmp[static_cast<size_t>(ch)].process(mnet);
                        v += midMix * (m - v);
                    }
                    if (osFactor > 1)
                        std::swap(v, alignDelay[static_cast<size_t>(ch)]);   // one oversampled sample: see oversamplingDelay()
                    phases[ch][ph] = static_cast<float>(v);
                }
            }
            for (int ch = 0; ch < chans; ++ch)
            {
                const float out = oversamplers[static_cast<size_t>(ch)].downsampleSample(phases[ch]) * outGain;
                if (safeIsFinite(out))
                {
                    channelData[ch][i] = out;
                }
                else
                {
                    // A non-finite state cannot recover on its own: clear the path.
                    channelData[ch][i] = 0.0f;
                    reset();
                }
            }
        }
    }

private:
    static constexpr int kChannels = 2;
    // Time between control updates. While a knob moves, its network is redesigned once per
    // interval and the coefficients ramp across it. Kept in time, not samples, so the cost
    // of a moving control and the length of a ramp do not depend on the rate.
    static constexpr double kUpdateSeconds = 0.0029;
    static constexpr double kKnobSmoothingSeconds = 0.020;
    static constexpr double kMidFadeSeconds = 0.010;
    static constexpr double kSwitchFadeSeconds = 0.010;

    // The amplifier behind a network, per channel (its makeup gain and roll-off are part of
    // the network filter's input FIR). With v the level the amplifier works at:
    //
    //     p = one-pole low-pass of v at kNlFluxHz   (above the corner: v integrated, i.e. flux)
    //     y = v + v (k2 p + k3 p^2) + a2 v^2 + a3 v^3 - cp max(v - tp, 0)^2 + cn max(-v - tn, 0)^2
    //
    // The polynomial is the valve stage. The p terms are the transformer: its distortion
    // rises toward low frequencies, the second harmonic as 1/f and a quarter cycle away from
    // the polynomial's, the third as 1/f^2. The two knees are the midrange unit's amplifier
    // running out of swing, earlier on one side than the other (the program unit has none in
    // the fitted range). The polynomial is third order, which at 88.2 kHz and above folds
    // nothing back below 20 kHz. The knees and the limit are not polynomials: driven into
    // them (the midrange amplifier past 0 dBFS, or Drive well above 0.3) some of their
    // products do fold back, about -55 dBc for a full-scale 15 kHz tone at Drive 1.
    // A 1 Hz high-pass follows, as in the reference.
    struct Amp
    {
        void reset() noexcept { dc = 0.0; flux = 0.0; }

        void configure(double rate, double highPassHz, const double* nl, const double* knee) noexcept
        {
            coeff = 1.0 - std::exp(-2.0 * tubenet::kPi * highPassHz / rate);
            fluxCoeff = 1.0 - std::exp(-2.0 * tubenet::kPi * tubenet::kNlFluxHz / rate);
            a2 = nl[0]; a3 = nl[1]; k2 = nl[2]; k3 = nl[3];
            if (knee != nullptr) { tp = knee[0]; tn = knee[1]; cp = knee[2]; cn = knee[3]; }
        }

        // Drive scales the level the nonlinearity sees and scales its product back, so the
        // small-signal response does not move. 0 switches the nonlinearity off.
        void setDrive(double scale) noexcept
        {
            drive = scale;
            invDrive = scale > 0.0 ? 1.0 / scale : 0.0;
        }

        inline double process(double x) noexcept
        {
            // The terms are fitted up to +4 dBFS; past +12 dBFS they are held, not extrapolated.
            // The flux follows the signal even with Drive at 0 (it then decays to rest), so
            // what it held is gone by the time Drive comes back up.
            const double v = std::clamp(x * drive, -kNlLimit, kNlLimit);
            flux += fluxCoeff * (v - flux);
            if (drive > 0.0)
            {
                const double over = std::max(v - tp, 0.0), under = std::max(-v - tn, 0.0);
                x += (v * (k2 * flux + k3 * flux * flux) + a2 * v * v + a3 * v * v * v
                      - cp * over * over + cn * under * under) * invDrive;
            }
            dc += coeff * (x - dc);
            return x - dc;
        }

        static constexpr double kNlLimit = 4.0;
        double coeff = 0.0, fluxCoeff = 0.0;
        double a2 = 0.0, a3 = 0.0, k2 = 0.0, k3 = 0.0;
        double tp = kNlLimit, tn = kNlLimit, cp = 0.0, cn = 0.0;
        double drive = 1.0, invDrive = 1.0;
        double dc = 0.0, flux = 0.0;
    };

    // Tube Drive: 0.3 is the reference units' own level. Above it the amplifiers are driven
    // harder (+24 dB at 1), below it softer; 0 is a clean path.
    static double driveScale(float drive) noexcept
    {
        if (! safeIsFinite(drive) || drive <= 0.005f)
            return 0.0;
        const double d = std::min(static_cast<double>(drive), 1.0);
        return std::pow(10.0, (d - 0.3) * (24.0 / 0.7) / 20.0);
    }

    static int nearest(const float* table, int count, float hz) noexcept
    {
        int best = 0;
        for (int i = 1; i < count; ++i)
            if (std::abs(table[i] - hz) < std::abs(table[best] - hz)) best = i;
        return best;
    }

    static double knob(float v) noexcept
    {
        return safeIsFinite(v) ? std::clamp(static_cast<double>(v), 0.0, 10.0) : 0.0;
    }

    int factorForMode(int mode) const noexcept
    {
        const int user = mode == 2 ? 4 : mode == 1 ? 2 : 1;
        const int minimum = baseSampleRate >= 80000.0 ? 1 : baseSampleRate >= 40000.0 ? 2 : 4;
        return std::max(user, minimum);
    }

    void configureRate() noexcept
    {
        internalRate = baseSampleRate * osFactor;
        updateInterval = std::max(16, static_cast<int>(std::lround(internalRate * kUpdateSeconds)));
        knobCoeff = 1.0 - std::exp(-updateInterval / (internalRate * kKnobSmoothingSeconds));
        fadeStep = 1.0 / (internalRate * kSwitchFadeSeconds);
        for (auto& a : eqpAmp) a.configure(internalRate, tubenet::kEqpAmpHighPassHz, tubenet::kNlEqp, nullptr);
        for (auto& a : meqAmp) a.configure(internalRate, tubenet::kMeqAmpHighPassHz, tubenet::kNlMeq, tubenet::kNlMeqKnee);
        untilUpdate = 0;
    }

    static bool glide(double& now, double target, double coeff) noexcept
    {
        if (now == target)
            return false;
        now += (target - now) * coeff;
        if (std::abs(target - now) < 1e-3)
            now = target;
        return true;
    }

    // Control-rate step: move the smoothed knob positions toward their targets and, when
    // anything changed, redesign the network and ramp to it over the next interval.
    void update() noexcept
    {
        untilUpdate = updateInterval;
        const bool first = snap;
        snap = false;

        // A switch (a frequency switch or a unit's IN switch) moves the network to a different
        // design outright. Ramping coefficients
        // between two such designs is not safe (see NetworkFilter), and setting them steps
        // the audio. So the design before the switch keeps running on a copy of the state
        // and fades out under the new one, which starts from that same state. A switch
        // turned while a fade is still running waits for it to end (at most 10 ms).
        const bool eqpSwitched = eqpFade <= 0.0
                              && (eqpNow.lfFreq != eqpTarget.lfFreq || eqpNow.hfFreq != eqpTarget.hfFreq
                                  || eqpNow.hfAttenFreq != eqpTarget.hfAttenFreq || eqpNow.in != eqpTarget.in);
        const bool meqSwitched = meqFade <= 0.0
                              && (meqNow.lowFreq != meqTarget.lowFreq || meqNow.dipFreq != meqTarget.dipFreq
                                  || meqNow.highFreq != meqTarget.highFreq || meqNow.in != meqTarget.in);
        bool eqpMoved = first || eqpSwitched;
        bool meqMoved = first || meqSwitched;
        if (first)
        {
            eqpNow = eqpTarget;
            meqNow = meqTarget;
            midMix = midTarget;
            midStep = 0.0;
            driveNow = driveGoal = driveTarget;
            driveRamp = 0;
            for (auto& a : eqpAmp) a.setDrive(driveNow);
            for (auto& a : meqAmp) a.setDrive(driveNow);
        }
        else
        {
            // Drive glides like a knob and ramps per sample across the interval.
            driveNow = driveGoal;
            if (glide(driveGoal, driveTarget, knobCoeff))
            {
                driveStep = (driveGoal - driveNow) / updateInterval;
                driveRamp = updateInterval;
            }
            if (eqpSwitched)
            {
                eqpNow.lfFreq = eqpTarget.lfFreq;
                eqpNow.hfFreq = eqpTarget.hfFreq;
                eqpNow.hfAttenFreq = eqpTarget.hfAttenFreq;
                eqpNow.in = eqpTarget.in;
            }
            eqpMoved |= glide(eqpNow.lfBoost, eqpTarget.lfBoost, knobCoeff);
            eqpMoved |= glide(eqpNow.lfAtten, eqpTarget.lfAtten, knobCoeff);
            eqpMoved |= glide(eqpNow.hfBoost, eqpTarget.hfBoost, knobCoeff);
            eqpMoved |= glide(eqpNow.hfBandwidth, eqpTarget.hfBandwidth, knobCoeff);
            eqpMoved |= glide(eqpNow.hfAtten, eqpTarget.hfAtten, knobCoeff);
            if (meqSwitched)
            {
                meqNow.lowFreq = meqTarget.lowFreq;
                meqNow.dipFreq = meqTarget.dipFreq;
                meqNow.highFreq = meqTarget.highFreq;
                meqNow.in = meqTarget.in;
            }
            meqMoved |= glide(meqNow.lowPeak, meqTarget.lowPeak, knobCoeff);
            meqMoved |= glide(meqNow.dip, meqTarget.dip, knobCoeff);
            meqMoved |= glide(meqNow.highPeak, meqTarget.highPeak, knobCoeff);

            // The mid section fades in and out; its filter is silent state while out.
            if (midMix != midTarget)
            {
                if (midMix <= 0.0 && midTarget > 0.0)
                {
                    meqFilter.reset();
                    meqFade = 0.0;
                    for (auto& a : meqAmp) a.reset();
                    meqMoved = true;
                    meqEntering = true;
                }
                midStep = (midTarget > midMix ? 1.0 : -1.0) / (internalRate * kMidFadeSeconds);
            }
            else
            {
                midStep = 0.0;
            }
        }

        // With a unit's IN switch off its knobs move nothing: no redesign while they glide
        // (they keep following, so IN comes back where they are).
        if (! eqpNow.in && ! first && ! eqpSwitched)
            eqpMoved = false;
        if (! meqNow.in && ! first && ! meqSwitched && ! meqEntering)
            meqMoved = false;

        tubenet::StateSpace ss;
        tubenet::Discrete d;
        if (eqpMoved && tubenet::buildEqp(eqpNow, ss))
        {
            tubenet::design(ss, internalRate, tubenet::kEqpAmpGain, tubenet::kEqpAmpLowPassHz, d);
            if (eqpSwitched && ! first)
            {
                eqpOld = eqpFilter;
                eqpFade = 1.0;
            }
            eqpFilter.set(d, (first || eqpSwitched) ? 0 : updateInterval);
        }
        // Out of the path the mid section is not designed; coming back in always is.
        if (meqMoved && (midMix > 0.0 || midTarget > 0.0 || first))
        {
            if (tubenet::buildMeq(meqNow, ss))
            {
                tubenet::design(ss, internalRate, tubenet::kMeqAmpGain, tubenet::kMeqAmpLowPassHz, d);
                if (meqSwitched && ! first && ! meqEntering)
                {
                    meqOld = meqFilter;
                    meqFade = 1.0;
                }
                meqFilter.set(d, (first || meqSwitched || meqEntering) ? 0 : updateInterval);
            }
            meqEntering = false;
        }
    }

    Parameters params;
    double baseSampleRate = 44100.0;
    double internalRate = 88200.0;
    int channels = kChannels;
    int osMode = 0;
    int osFactor = 2;
    // The wide halfband: flat to 20 kHz at a 44.1 kHz host rate (the 47-tap one is 1 dB down there).
    std::array<OversamplerWide, kChannels> oversamplers;
    std::array<double, 3> osDelay {};

    tubenet::NetworkFilter eqpFilter, meqFilter;
    tubenet::NetworkFilter eqpOld, meqOld;   // the design before a switch, while it fades out
    double eqpFade = 0.0, meqFade = 0.0, fadeStep = 0.0;
    std::array<Amp, kChannels> eqpAmp, meqAmp;

    tubenet::EqpSettings eqpTarget, eqpNow;
    tubenet::MeqSettings meqTarget, meqNow;
    double midTarget = 1.0, midMix = 1.0, midStep = 0.0;
    double driveTarget = 1.0, driveGoal = 1.0, driveNow = 1.0, driveStep = 0.0;
    int driveRamp = 0;
    double knobCoeff = 1.0;
    int updateInterval = 256;
    int untilUpdate = 0;
    std::array<double, kChannels> alignDelay {};
    bool snap = true;          // next update lands on the targets without a ramp
    bool meqEntering = false;  // mid section coming back in: no ramp from stale coefficients
};

} // namespace duskaudio
