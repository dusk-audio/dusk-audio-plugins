// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF - ISC; Dear ImGui - MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// DeEsserDSP.cpp - see DeEsserDSP.hpp for the signal flow.

#include "DeEsserDSP.hpp"

#include "DuskDenormals.hpp"
#include "DuskInputGuard.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <iterator>

namespace duskaudio
{
using namespace deesser;

namespace
{
    constexpr double kPiD = 3.14159265358979323846;

    // Section dampings (2 sin((2k - 1) pi / 2N)) of an Nth-order Butterworth
    // response, lowest first.
    constexpr double kButterworth4[2] = { 0.76536686473017956, 1.8477590650225735 };
    constexpr double kButterworth12[kShelfSections] = {
        0.26105238444010315, 0.76536686473017956, 1.2175228580174413,
        1.5867066805824706,  1.8477590650225735,  1.9828897227476208,
    };

    BiquadCoeffsDouble normalise(double b0, double b1, double b2,
                                 double a0, double a1, double a2) noexcept
    {
        BiquadCoeffsDouble c;
        c.b0 = b0 / a0;
        c.b1 = b1 / a0;
        c.b2 = b2 / a0;
        c.a1 = a1 / a0;
        c.a2 = a2 / a0;
        return c;
    }

    // Second-order low/high-pass section with damping d (= 1/Q), bilinear with
    // the corner prewarped.
    BiquadCoeffsDouble lowPassSection(double fs, double hz, double d) noexcept
    {
        const double w = 2.0 * kPiD * hz / fs;
        const double cw = std::cos(w);
        const double alpha = 0.5 * std::sin(w) * d;
        return normalise(0.5 * (1.0 - cw), 1.0 - cw, 0.5 * (1.0 - cw),
                         1.0 + alpha, -2.0 * cw, 1.0 - alpha);
    }

    BiquadCoeffsDouble highPassSection(double fs, double hz, double d) noexcept
    {
        const double w = 2.0 * kPiD * hz / fs;
        const double cw = std::cos(w);
        const double alpha = 0.5 * std::sin(w) * d;
        return normalise(0.5 * (1.0 + cw), -(1.0 + cw), 0.5 * (1.0 + cw),
                         1.0 + alpha, -2.0 * cw, 1.0 - alpha);
    }

    // One section of a Butterworth high shelf: gainDb at the top, unity at DC.
    // The analogue prototype (s^2 + d Kz s + Kz^2) / (s^2 + d Kp s + Kp^2),
    // scaled to unity at DC, puts its poles at the corner K and its zeros a
    // factor G above it for a cut (the other way round for a boost), so every
    // section starts to move at the corner frequency.
    BiquadCoeffsDouble shelfSection(double fs, double hz, double gainDb, double d) noexcept
    {
        const double k = std::tan(kPiD * hz / fs);
        const double g = std::pow(10.0, std::fabs(gainDb) / 40.0);
        const double kz = gainDb < 0.0 ? k * g : k;
        const double kp = gainDb < 0.0 ? k : k * g;
        const double scale = (kp * kp) / (kz * kz);
        return normalise(scale * (1.0 + d * kz + kz * kz),
                         scale * 2.0 * (kz * kz - 1.0),
                         scale * (1.0 - d * kz + kz * kz),
                         1.0 + d * kp + kp * kp,
                         2.0 * (kp * kp - 1.0),
                         1.0 - d * kp + kp * kp);
    }

    double designHz(double fs, double hz) noexcept
    {
        return nyquistSafeDesignHzD(fs, hz, kMaxDesignFraction);
    }

    // Peak hold with release: the block's peak, or the held value decayed.
    void holdPeak(std::atomic<float>& meter, float peak, float decay) noexcept
    {
        const float held = meter.load(std::memory_order_relaxed) * decay;
        meter.store(peak > held ? peak : held, std::memory_order_relaxed);
    }

    // One step of a glide that ends exactly on its target. A bare one-pole in
    // float never gets there: it stalls a few ulps short, where the step rounds
    // away, or creeps toward a zero target for seconds, and where it stops
    // depends on where it started. Landing makes a settled engine depend on its
    // settings alone, not on how they were reached. The last step, under 1e-4
    // of a dB, a mix weight or a natural-log frequency, is far below hearing.
    float glide(SmoothedValue& s) noexcept
    {
        const float before = s.value();
        const float v = s.next();
        const float target = s.targetValue();
        if (v != target && (std::fabs(target - v) < 1.0e-4f || v == before))
        {
            s.snap(target);
            return target;
        }
        return v;
    }

    bool landed(const SmoothedValue& s) noexcept { return s.value() == s.targetValue(); }
}

//--- design helpers ---------------------------------------------------------------

void DeEsserDSP::designMainPath(const MainPathSettings& s, double fs,
                                BiquadCoeffsDouble out[kMainSections]) noexcept
{
    // A HI FREQ below ESS FREQ leaves no band between them: the HI shelf then
    // starts where the ESS shelf does.
    const double essHz = designHz(fs, (double)s.essFreqHz);
    const double hiHz  = designHz(fs, (double)std::max(s.hiFreqHz, s.essFreqHz));
    const double essGain = -(double)s.essDepthDb / (double)kShelfSections;
    const double hiGain  = ((double)s.essDepthDb - (double)s.hiCutDb) / (double)kShelfSections;
    for (int k = 0; k < kShelfSections; ++k)
    {
        out[k]                  = shelfSection(fs, essHz, essGain, kButterworth12[k]);
        out[kShelfSections + k] = shelfSection(fs, hiHz, hiGain, kButterworth12[k]);
    }
}

double DeEsserDSP::mainPathResponseDb(const BiquadCoeffsDouble sections[kMainSections],
                                      double fs, double freqHz, double gate) noexcept
{
    const std::complex<double> z1 = std::polar(1.0, -2.0 * kPiD * freqHz / fs);
    const std::complex<double> z2 = z1 * z1;
    std::complex<double> total(1.0, 0.0);
    for (int k = 0; k < kMainSections; ++k)
    {
        const BiquadCoeffsDouble& c = sections[k];
        const std::complex<double> h = (c.b0 + c.b1 * z1 + c.b2 * z2) / (1.0 + c.a1 * z1 + c.a2 * z2);
        total *= 1.0 + gate * (h - 1.0);
    }
    return 20.0 * std::log10(std::max(std::abs(total), 1.0e-12));
}

float DeEsserDSP::essReductionDb(const BiquadCoeffsDouble sections[kMainSections],
                                 const MainPathSettings& s, double fs, float gate) noexcept
{
    const double essHz = designHz(fs, (double)s.essFreqHz);
    const double hiHz  = designHz(fs, (double)s.hiFreqHz);
    if (gate <= 0.0f || hiHz <= essHz)
        return 0.0f;
    const double g = std::min((double)gate, 1.0);
    return (float)std::max(0.0, -mainPathResponseDb(sections, fs, std::sqrt(essHz * hiHz), g));
}

float DeEsserDSP::hiReductionDb(const MainPathSettings& s, float gate) noexcept
{
    const double g = std::clamp((double)gate, 0.0, 1.0);
    const double essDepth = (double)s.essDepthDb, hiCut = (double)s.hiCutDb;
    const double perEss = 1.0 + g * (std::pow(10.0, -essDepth / (20.0 * kShelfSections)) - 1.0);
    const double perHi  = 1.0 + g * (std::pow(10.0, (essDepth - hiCut) / (20.0 * kShelfSections)) - 1.0);
    return (float)(-20.0 * kShelfSections * std::log10(perEss * perHi));
}

float DeEsserDSP::toDb(float lin) noexcept
{
    return lin > 1.0e-6f ? 20.0f * std::log10(lin) : kMeterFloorDb;
}

//--- lifecycle --------------------------------------------------------------------

void DeEsserDSP::prepare(double newSampleRate) noexcept
{
    sampleRate = (std::isfinite(newSampleRate) && newSampleRate > 0.0) ? newSampleRate : 48000.0;
    factor = processingFactorFor(sampleRate);
    processRate = sampleRate * factor;
    for (auto& c : chans)
        c.os.setFactor(factor);
    latencySamples.store((int)chans[0].os.latency(), kRelaxed);

    bodyDecay = (float)std::exp(-1.0 / (kBodyReleaseMs * 1.0e-3 * processRate));
    essDecay  = (float)std::exp(-1.0 / (kEssReleaseMs * 1.0e-3 * processRate));
    attackForCoeff = -1.0f;   // recomputed for the new rate on the next block

    const double controlRate = sampleRate / kControlInterval;
    essFreqLog.prepare(controlRate, 0.02f);
    hiFreqLog.prepare(controlRate, 0.02f);
    essDepthDb.prepare(controlRate, 0.02f);
    hiCutDb.prepare(controlRate, 0.02f);
    listenMain.prepare(processRate, 0.005f);
    listenEss.prepare(processRate, 0.005f);
    listenHi.prepare(processRate, 0.005f);
    bypassFade.prepare(sampleRate, 0.03f);

    meterDecay     = (float)std::exp(-1.0 / (0.30 * sampleRate));
    gateMeterDecay = (float)std::exp(-1.0 / (0.15 * sampleRate));

    reset();
}

void DeEsserDSP::reset() noexcept
{
    snapControls();
    resetState();
    for (auto& m : inPeak) m.store(0.0f, kRelaxed);
    for (auto& m : outPeak) m.store(0.0f, kRelaxed);
    essLevel.store(0.0f, kRelaxed);
    bodyLevel.store(0.0f, kRelaxed);
    gateMeter.store(0.0f, kRelaxed);
    triggerMeter.store(0.0f, kRelaxed);
    tap.reset();
}

// Every glide straight onto its target: the filter designs, the listen
// weights and the bypass fade. A reset has no signal to glide through.
void DeEsserDSP::snapControls() noexcept
{
    updateControl(true);
    const bool lEss = pListenEss.load(kRelaxed), lHi = pListenHi.load(kRelaxed);
    listenMain.snap((lEss || lHi) ? 0.0f : 1.0f);
    listenEss.snap(lEss ? 1.0f : 0.0f);
    listenHi.snap(lHi ? 1.0f : 0.0f);
    bypassFade.snap(pBypass.load(kRelaxed) ? 0.0f : 1.0f);
}

void DeEsserDSP::resetState() noexcept
{
    for (auto& c : chans)
    {
        c.os.reset();
        for (auto& f : c.body) f.reset();
        for (auto& f : c.essHp) f.reset();
        for (auto& f : c.essLp) f.reset();
        for (auto& f : c.hiHp) f.reset();
        for (auto& f : c.main) f.reset();
        c.envBody = c.envEss = 0.0f;
        std::fill(std::begin(c.dryLine), std::end(c.dryLine), 0.0f);
    }
    dryWrite = 0;
    gate = gateTarget = 0.0f;
    controlCountdown = 0;
}

//--- control rate -----------------------------------------------------------------

void DeEsserDSP::updateControl(bool snap) noexcept
{
    const float essHz = std::clamp(pEssFreq.load(kRelaxed), kEssFreqMinHz, kEssFreqMaxHz);
    const float hiHz  = std::clamp(pHiFreq.load(kRelaxed), kHiFreqMinHz, kHiFreqMaxHz);
    const float depth = std::clamp(pEssDepth.load(kRelaxed), kDepthMinDb, kDepthMaxDb);
    const float hiCut = pHiOn.load(kRelaxed)
                            ? std::clamp(pHiDepth.load(kRelaxed), kDepthMinDb, kDepthMaxDb) : 0.0f;
    if (snap)
    {
        essFreqLog.snap(std::log(essHz));
        hiFreqLog.snap(std::log(hiHz));
        essDepthDb.snap(depth);
        hiCutDb.snap(hiCut);
        designFilters();
        return;
    }
    essFreqLog.setTarget(std::log(essHz));
    hiFreqLog.setTarget(std::log(hiHz));
    essDepthDb.setTarget(depth);
    hiCutDb.setTarget(hiCut);
    if (landed(essFreqLog) && landed(hiFreqLog) && landed(essDepthDb) && landed(hiCutDb))
        return;
    glide(essFreqLog);
    glide(hiFreqLog);
    glide(essDepthDb);
    glide(hiCutDb);
    designFilters();
}

void DeEsserDSP::designFilters() noexcept
{
    designed.essFreqHz  = std::exp(essFreqLog.value());
    designed.hiFreqHz   = std::exp(hiFreqLog.value());
    designed.essDepthDb = essDepthDb.value();
    designed.hiCutDb    = hiCutDb.value();

    BiquadCoeffsDouble mainC[kMainSections];
    designMainPath(designed, processRate, mainC);

    const double fs = processRate;
    const double essHz = designHz(fs, (double)designed.essFreqHz);
    const double hiHz  = designHz(fs, (double)std::max(designed.hiFreqHz, designed.essFreqHz));
    const double bodyHz = designHz(fs, (double)kBodyCrossoverHz);
    BiquadCoeffsDouble body[2], essHp[2], essLp[2], hiHp[2];
    for (int k = 0; k < 2; ++k)
    {
        body[k]  = lowPassSection(fs, bodyHz, kButterworth4[k]);
        essHp[k] = highPassSection(fs, essHz, kButterworth4[k]);
        essLp[k] = lowPassSection(fs, hiHz, kButterworth4[k]);
        hiHp[k]  = highPassSection(fs, hiHz, kButterworth4[k]);
    }

    for (auto& c : chans)
    {
        for (int k = 0; k < 2; ++k)
        {
            c.body[k].setCoeffs(body[k]);
            c.essHp[k].setCoeffs(essHp[k]);
            c.essLp[k].setCoeffs(essLp[k]);
            c.hiHp[k].setCoeffs(hiHp[k]);
        }
        for (int k = 0; k < kMainSections; ++k)
            c.main[k].setCoeffs(mainC[k]);
    }
}

//--- audio ------------------------------------------------------------------------

void DeEsserDSP::processBlock(const float* const* inputs, float* const* outputs,
                              int numChannels, int numSamples) noexcept
{
    ScopedFlushDenormals noDenormals;
    if (numSamples <= 0 || inputs == nullptr || outputs == nullptr)
        return;
    const int nCh = numChannels >= 2 ? 2 : 1;

    const float thrLin = std::pow(10.0f, 0.05f * std::clamp(pThreshold.load(kRelaxed),
                                                            kThresholdMinDb, kThresholdMaxDb));
    const float attackMs = std::clamp(pAttack.load(kRelaxed), kAttackMinMs, kAttackMaxMs);
    if (attackMs != attackForCoeff)
    {
        attackForCoeff = attackMs;
        gateCoeff = (float)std::exp(-1.0 / (attackMs * 1.0e-3 * processRate));
    }
    const bool lEss = pListenEss.load(kRelaxed), lHi = pListenHi.load(kRelaxed);
    listenMain.setTarget((lEss || lHi) ? 0.0f : 1.0f);
    listenEss.setTarget(lEss ? 1.0f : 0.0f);
    listenHi.setTarget(lHi ? 1.0f : 0.0f);
    const float bypassTarget = pBypass.load(kRelaxed) ? 0.0f : 1.0f;
    bypassFade.setTarget(bypassTarget);
    const int dryDelay = latencySamples.load(kRelaxed);

    float inPk[kMaxChannels] = {}, outPk[kMaxChannels] = {};
    float essPk = 0.0f, bodyPk = 0.0f, gatePk = 0.0f, triggerPk = 0.0f;
    bool runaway = false;

    for (int n = 0; n < numSamples; ++n)
    {
        if (--controlCountdown <= 0)
        {
            controlCountdown = kControlInterval;
            updateControl(false);
        }

        float dry[kMaxChannels] = {};
        float phases[kMaxChannels][4];
        for (int c = 0; c < nCh; ++c)
        {
            // Not audio (non-finite, or at or above +60 dBFS) is silence, on
            // the bypass path too. Such a sample can stay finite and still
            // come out of the oversampler near the 1e6 limit below.
            dry[c] = audioOrSilence(inputs[c][n]);
            inPk[c] = std::max(inPk[c], std::fabs(dry[c]));
            chans[c].os.upsampleSample(dry[c], phases[c]);
        }
        tap.push(nCh == 2 ? 0.5f * (dry[0] + dry[1]) : dry[0]);

        for (int k = 0; k < factor; ++k)
        {
            float essBand[kMaxChannels] = {}, hiBand[kMaxChannels] = {};
            float envEss = 0.0f, envBody = 0.0f;
            for (int c = 0; c < nCh; ++c)
            {
                Channel& st = chans[c];
                const float x = phases[c][k];
                const float b = st.body[1].process(st.body[0].process(x));
                const float e = st.essLp[1].process(st.essLp[0].process(
                                    st.essHp[1].process(st.essHp[0].process(x))));
                hiBand[c] = st.hiHp[1].process(st.hiHp[0].process(x));
                essBand[c] = e;
                st.envBody = std::max(std::fabs(b), st.envBody * bodyDecay);
                st.envEss  = std::max(std::fabs(e), st.envEss * essDecay);
                envBody = std::max(envBody, st.envBody);
                envEss  = std::max(envEss, st.envEss);
            }

            if (envEss > envBody && envEss > thrLin)
                gateTarget = 1.0f;
            else if (envEss < kHoldRatio * envBody || (envEss < thrLin && envBody < thrLin))
                gateTarget = 0.0f;
            gate = gateTarget + gateCoeff * (gate - gateTarget);

            const float g = gate;
            const float wMain = glide(listenMain), wEss = glide(listenEss), wHi = glide(listenHi);
            for (int c = 0; c < nCh; ++c)
            {
                float y = phases[c][k];
                for (auto& section : chans[c].main)
                {
                    const float h = section.process(y);
                    y += g * (h - y);
                }
                phases[c][k] = wMain * y + wEss * essBand[c] + wHi * hiBand[c];
            }

            essPk = std::max(essPk, envEss);
            bodyPk = std::max(bodyPk, envBody);
            gatePk = std::max(gatePk, g);
            triggerPk = std::max(triggerPk, gateTarget);
        }

        // Crossfade to the dry signal for bypass, delayed by the latency the
        // host compensates so that it lines up with the wet one: the fade never
        // combs, and the latency stays put. The ends are exact: the fade lands
        // on its target, so a settled bypass is the input bit for bit, dryDelay
        // samples late, and an active path is the wet signal.
        const float p = glide(bypassFade);
        const int dryRead = (dryWrite - dryDelay) & (kDryLineSize - 1);
        for (int c = 0; c < nCh; ++c)
        {
            float* const line = chans[c].dryLine;
            line[dryWrite] = dry[c];
            const float late = line[dryRead];
            float wet = chans[c].os.downsampleSample(phases[c]);
            if (!(std::fabs(wet) <= 1.0e6f))   // also catches NaN
            {
                wet = 0.0f;
                runaway = true;
            }
            const float y = p >= 1.0f ? wet : (p <= 0.0f ? late : late + p * (wet - late));
            outputs[c][n] = y;
            outPk[c] = std::max(outPk[c], std::fabs(y));
        }
        dryWrite = (dryWrite + 1) & (kDryLineSize - 1);
    }

    // A non-finite value inside a recursive filter never decays out. Start the
    // signal path over rather than output silence for the rest of the session.
    if (runaway)
        resetState();

    const float decay = std::pow(meterDecay, (float)numSamples);
    for (int c = 0; c < kMaxChannels; ++c)
    {
        const int src = c < nCh ? c : 0;   // a mono instance shows the same on both sides
        holdPeak(inPeak[c], inPk[src], decay);
        holdPeak(outPeak[c], outPk[src], decay);
    }
    holdPeak(essLevel, essPk, decay);
    holdPeak(bodyLevel, bodyPk, decay);
    const float gateDecay = std::pow(gateMeterDecay, (float)numSamples);
    holdPeak(gateMeter, gatePk, gateDecay);
    holdPeak(triggerMeter, triggerPk, gateDecay);
}

} // namespace duskaudio
