// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).

#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace duskaudio
{

// Fixed-exponent power for the low-level harmonic floor's antiderivative.
// In each mantissa bin, x^p = centre^p * (1 + delta)^p. With |delta| < 1/64,
// six binomial terms after the constant give near-ulp accuracy for the floor's
// exponents, ahead of the double-precision ADAA divided difference.
class TapeMachineFloorPower
{
public:
    explicit TapeMachineFloorPower(double p) noexcept : exponent(p)
    {
        for (int e = kMinExponent; e <= kMaxExponent; ++e)
            scales[e - kMinExponent] = std::exp2(e * p);
        for (int i = 0; i < kBins; ++i)
        {
            const double centre = 1.0 + (i + 0.5) / kBins;
            bins[i] = { centre, 1.0 / centre, std::pow(centre, p) };
        }
        coefficients[0] = p;
        for (int i = 1; i < 6; ++i)
            coefficients[i] = coefficients[i - 1] * (p - i) / (i + 1);
    }

    double operator()(double x) const noexcept
    {
        if constexpr (sizeof(double) == sizeof(std::uint64_t) && std::numeric_limits<double>::is_iec559)
        {
            constexpr std::uint64_t fractionMask = (UINT64_C(1) << 52) - 1;
            std::uint64_t bits;
            std::memcpy(&bits, &x, sizeof bits);
            const int e = static_cast<int>(bits >> 52) - 1023;
            if (e >= kMinExponent && e <= kMaxExponent)
            {
                const auto fraction = bits & fractionMask;
                const auto& bin = bins[fraction >> (52 - kBinBits)];
                const std::uint64_t normal = fraction | (UINT64_C(1023) << 52);
                double mantissa;
                std::memcpy(&mantissa, &normal, sizeof mantissa);
                const double delta = (mantissa - bin.centre) * bin.inverseCentre;
                double tail = coefficients.back();
                for (std::size_t i = coefficients.size() - 1; i > 0; --i)
                    tail = coefficients[i - 1] + delta * tail;
                const double local = 1.0 + delta * tail;
                return (scales[e - kMinExponent] * bin.power) * local;
            }
        }
        // Also handles non-finite values and levels outside the audio range.
        return std::pow(x, exponent);
    }

private:
    static constexpr int kMinExponent = -16, kMaxExponent = 8;
    static constexpr int kBinBits = 5, kBins = 1 << kBinBits;
    struct Bin { double centre, inverseCentre, power; };
    double exponent;
    std::array<double, kMaxExponent - kMinExponent + 1> scales {};
    std::array<Bin, kBins> bins {};
    std::array<double, 6> coefficients {};
};

} // namespace duskaudio
