// water_fft.h -- the sea's waves from a spectrum (W5.2, 0.9.31).
//
// A JONSWAP spectrum (Hasselmann et al. 1973) with a cos^2 spread round the
// wind, sampled on three square patches of different sizes (cascades), each
// keeping its own band of wavelengths so none is counted twice. The GPU
// (water_fft_*.comp) evolves each wave in time (deep water: w = sqrt(g k)) and
// sums them with an inverse FFT into height, sideways displacement (choppy
// crests) and slope, tiled over the water. This header has the same spectrum
// for the CPU: the scale that makes the significant wave height 1 m (each
// body then takes its own wave height), and terrainbrush_check.
#pragma once

#include <glm/glm.hpp>

#include <cmath>

namespace schizo::scene::water {

struct WaveSpectrum {
    static constexpr int kN = 256;                 // texels per patch side (the GPU's FFT size)
    static constexpr int kCascades = 3;
    float patch[kCascades] = {250.0f, 37.0f, 5.3f};   // metres per patch (not multiples: no visible repeat)
    float wind_speed = 10.0f;    // m/s, 10 m up
    float fetch = 100000.0f;     // m of open water upwind
    float wind_dir = 0.35f;      // radians
    float gamma = 3.3f;          // peak sharpness
    /// The band of cascade c: |k| from cut(c) up to cut(c + 1).
    float cut(int c) const {
        if (c <= 0) return 0.0f;
        if (c >= kCascades) return 1e30f;
        return 6.0f * 6.2831853f / patch[c];   // the next patch's sixth wave
    }
    /// The peak's angular frequency (JONSWAP).
    float peak_omega() const {
        const float g = 9.81f;
        return 22.0f * std::cbrt(g * g / (wind_speed * fetch));
    }
    /// Energy per unit k-area at wave vector k (m^4): S(w) D(theta) dw/dk / k.
    float energy(const glm::vec2& k) const {
        const float g = 9.81f;
        const float kl = glm::length(k);
        if (kl < 1e-6f) return 0.0f;
        const float w = std::sqrt(g * kl), wp = peak_omega();
        const float alpha = 0.076f * std::pow(wind_speed * wind_speed / (fetch * g), 0.22f);
        const float sigma = w <= wp ? 0.07f : 0.09f;
        const float r = std::exp(-(w - wp) * (w - wp) / (2.0f * sigma * sigma * wp * wp));
        const float s = alpha * g * g / std::pow(w, 5.0f) * std::exp(-1.25f * std::pow(wp / w, 4.0f)) * std::pow(gamma, r);
        const float th = std::atan2(k.y, k.x) - wind_dir;
        const float c = std::cos(th);
        const float spread = c > 0.0f ? 2.0f / 3.14159265f * c * c : 0.0f;   // downwind only
        const float dwdk = g / (2.0f * w);
        // Very short waves die off (capillary), as the shader does.
        return s * spread * dwdk / kl * std::exp(-kl * kl * 1e-4f);
    }
    /// The variance of height (m^2) the three cascades hold together.
    double variance() const {
        double v = 0.0;
        for (int c = 0; c < kCascades; ++c) {
            const float dk = 6.2831853f / patch[c];
            for (int m = 0; m < kN; ++m)
                for (int n = 0; n < kN; ++n) {
                    const glm::vec2 k((n - kN / 2) * dk, (m - kN / 2) * dk);
                    const float kl = glm::length(k);
                    if (kl < cut(c) || kl >= cut(c + 1)) continue;
                    v += static_cast<double>(energy(k)) * dk * dk;
                }
        }
        return v;
    }
    /// The factor that makes the significant wave height (4 sigma) 1 m.
    float unit_scale() const {
        const double v = variance();
        // With h0 = xi * sqrt(E dk^2 / 2) and h(k) = h0(k) e^iwt + conj(h0(-k)) e^-iwt the
        // height's variance is twice the sum above.
        return v > 0.0 ? static_cast<float>(1.0 / (4.0 * std::sqrt(2.0 * v))) : 0.0f;
    }
};

}  // namespace schizo::scene::water
