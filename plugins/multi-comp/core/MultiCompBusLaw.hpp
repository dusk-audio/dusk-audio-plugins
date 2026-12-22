// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

// The side chain of the reference console bus compressor, as the small circuit its recordings describe:
//
//   detector -> threshold gain -> ratio network -> attack resistor -> diode -> timing capacitor || release resistor
//
// Voltages are in dB of gain reduction, the control port's own scale, so the capacitor's voltage is the gain
// reduction. Currents are in dB per second into the timing capacitor.
//
// Read from the reference's level ladders (100 Hz, 1 kHz and 5 kHz tones), their harmonics and its burst recordings
// at 37 settings (2026-12-22); the same constants predict the older recordings in core/tests. What each part explains:
//  - Ratio: the drive is a straight line in the detector's amplitude. 2:1 bends once, to a flatter line, as a diode
//    across the network makes it.
//  - Attack: a resistor and a diode in series. The diode's logarithm is the soft knee, sets the harmonics above the
//    fifth, and makes the depth depend a little on the attack and release settings.
//  - Release: 0.47 uF discharged by 180k, 270k, 560k or 1.2M, each across 3.3M, gives the four measured times within
//    0.05 %. Auto is 91k across 0.47 uF in series with 750k across 6.8 uF, bled by the same 3.3M.
namespace duskaudio::busLaw
{
// Each ratio's drive for a detector amplitude x (1 = 0 dBFS after the headroom gain) at threshold 0: slope * x + offset.
struct Ratio { double slope, offset; };
inline constexpr std::array<Ratio, 3> kRatios{{{281.597, -2.98463}, {444.289, -15.4152}, {1319.13, -76.4614}}};
// 2:1's bend: a diode of its own voltage scale, and what is left of the slope past it.
inline constexpr double kBendDb = 14.26, kBendScaleDb = 0.3418, kBendSlope = 0.2509;
// The sidechain's level per dB of the threshold control.
inline constexpr double kThresholdTaper = 1.324;
// The drive amplifier's ceiling. Near-zero-leak sweeps to +210 dBFS settle at 128.11, 126.67 and 129.28 dB (0.1 ms /
// 0.1 s, 0.3 ms / 0.1 s, 0.1 ms / 1.2 s): with the resistor's and the diode's drops added back, 131.3 in all three.
inline constexpr double kCeilingDb = 131.33;

// The charging diode: its voltage scale, and the current at which its drop is the part the offsets above already hold.
inline constexpr double kDiodeDb = 0.3919, kDiodeCurrent = 2.38;
// Close to 820, 2.7k, 6.2k, 27k, 82k and 270k, each with about 145 ohms of source resistance, into 0.47 uF.
inline constexpr std::array<double, 6> kAttackSeconds{{0.00044487, 0.0013322, 0.002997, 0.012783, 0.03866, 0.12691}};

inline constexpr double kTimingFarads = 0.47e-6, kBleedOhms = 3.3e6;
inline constexpr std::array<double, 4> kReleaseOhms{{180e3, 270e3, 560e3, 1.2e6}};
inline constexpr double kAutoFastOhms = 91e3, kAutoSlowOhms = 750e3, kAutoSlowFarads = 6.8e-6;
inline constexpr int kAutoRelease = 4;
// A constant discharge current: below the threshold the gain settles slightly above unity, in proportion to the
// release time (0.026 dB at 0.1 s, 0.136 dB at 1.2 s).
inline constexpr double kBiasDbPerSecond = 0.33;

// z of z + ln z = x: the current through a resistor and a diode in series, both in the diode's units. A start from the
// series about x = 1 or from the nearer asymptote, then one fourth-order step: within 3e-8 of the root. No current
// below x = -20, where it is under 2e-9, nor for a NaN.
inline double seriesDiode(double x) noexcept
{
    if (!(x > -20.0)) return 0.0;
    double z;
    if (x < -1.0)
    {
        const double e = std::exp(x);
        z = e / (1.0 + e);
    }
    else if (x < 4.0)
    {
        const double d = x - 1.0;
        z = 1.0 + d * (1.0 / 2 + d * (1.0 / 16 - d * (1.0 / 192 + d / 3072)));
    }
    else
    {
        const double l = std::log(x);
        z = x - l + l / x;
    }
    const double r = x - z - std::log(z), a = 1.0 + z, b = a * (a + r * (2.0 / 3));
    return z * (1.0 + r / a * (b - 0.5 * r) / (b - r));
}

inline double thresholdGain(float thresholdDb) noexcept
{
    return std::pow(10.0, -kThresholdTaper * thresholdDb / 20.0);
}

// The ratio network's output for a detector amplitude relative to the threshold.
inline double drive(double amplitude, int ratio) noexcept
{
    const auto& law = kRatios[static_cast<size_t>(ratio)];
    // The bound keeps an overflowed amplitude finite; it lies far beyond the ceiling at every ratio.
    double v = std::min(law.slope * amplitude + law.offset, 1000.0);
    if (ratio == 0) v -= (1.0 - kBendSlope) * kBendScaleDb * seriesDiode((v - kBendDb) / kBendScaleDb);
    return std::min(v, kCeilingDb);
}

// What two channels put on the attack resistor they share, through a diode each: the louder one's drive, plus the
// share of the current the quieter one's diode takes over. Equal channels give back their own drive, which is how the
// constants above were read; a channel on its own drives 0.27 dB less, as the reference's one-sided tones do.
inline double linkedDrive(double left, double right) noexcept
{
    constexpr double bothConducting = 0.69314718055994531;        // ln 2
    const double louder = std::max(left, right), quieter = std::min(left, right);
    return louder + kDiodeDb * (std::log1p(std::exp((quieter - louder) / kDiodeDb)) - bothConducting);
}

// One channel's timing network. `control` is the voltage across it, the gain reduction in dB; `slow` is Auto release's
// slow part of that voltage, and 0 in the fixed releases.
struct Capacitors { double control = 0.0, slow = 0.0; };

// The charge and discharge of a timing network, one step per detector sample.
class SideChain
{
public:
    void prepare(double rate) noexcept
    {
        for (size_t i = 0; i < attacks.size(); ++i)
            attacks[i] = {kDiodeDb * (1.0 - std::exp(-1.0 / (kAttackSeconds[i] * rate))),
                          std::log(kDiodeCurrent * kAttackSeconds[i] / kDiodeDb)};
        constexpr double bleed = 1.0 / (kBleedOhms * kTimingFarads);
        for (size_t i = 0; i < releases.size(); ++i)
            releases[i] = Decay(1.0 / (kReleaseOhms[i] * kTimingFarads) + bleed, 1.0, rate);
        // Auto's two capacitors discharge through their own resistors (rates a and b) and together through the bleed.
        // Kept as the network's two independent decays: the roots of its characteristic polynomial, and the share of
        // the charge each one takes.
        constexpr double c = kTimingFarads / kAutoSlowFarads;
        constexpr double a = 1.0 / (kAutoFastOhms * kTimingFarads), b = 1.0 / (kAutoSlowOhms * kAutoSlowFarads);
        constexpr double sum = a + b + bleed * (1.0 + c), product = a * b + bleed * (b + a * c);
        const double root = std::sqrt(sum * sum - 4.0 * product), fast = 0.5 * (sum + root), slow = 0.5 * (sum - root);
        autoFast = Decay(fast, ((fast - b) + (fast - a) * c) / root, rate);
        autoSlow = Decay(slow, ((b - slow) + (a - slow) * c) / root, rate);
    }

    // The attack resistor and the diode carry what the drive stands above the network's voltage; the discharge runs on
    // meanwhile. attack and release are the panel's positions.
    void step(Capacitors& network, double driveDb, int attack, int release) const noexcept
    {
        const Attack& path = attacks[static_cast<size_t>(attack)];
        const double charge = path.scale * seriesDiode((driveDb - network.control) / kDiodeDb + path.bias);
        if (release == kAutoRelease)
        {
            const double slow = autoSlow.step(network.slow, charge);
            network = {autoFast.step(network.control - network.slow, charge) + slow, slow};
        }
        else
            network = {releases[static_cast<size_t>(release)].step(network.control, charge), 0.0};
    }

private:
    struct Attack { double scale = 0.0, bias = 0.0; };
    struct Decay
    {
        Decay() = default;
        Decay(double perSecond, double share, double rate) noexcept
            : keep(std::exp(-perSecond / rate)), share(share),
              leak(share * kBiasDbPerSecond * (1.0 - keep) / perSecond) {}
        double step(double value, double charge) const noexcept { return value * keep - leak + charge * share; }
        double keep = 0.0, share = 0.0, leak = 0.0;
    };
    std::array<Attack, kAttackSeconds.size()> attacks{};
    std::array<Decay, kReleaseOhms.size()> releases{};
    Decay autoFast{}, autoSlow{};
};
} // namespace duskaudio::busLaw
