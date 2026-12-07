#pragma once
// Blocchi DSP condivisi del bundle INFEED (gli stessi di FORGE KICK, BOUNCE e SCAR).
// C++ puro, nessuna dipendenza da JUCE.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace dsp
{
constexpr double kPi = 3.14159265358979323846;

// ------------------------------------------------------------------ blocchi DSP
struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    inline double run (double x) noexcept
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void reset() noexcept { z1 = z2 = 0; }
    void setHP (double sr, double fc, double q)
    {
        const double w = 2.0 * kPi * fc / sr, c = std::cos (w), al = std::sin (w) / (2.0 * q), a0 = 1.0 + al;
        b0 = (1.0 + c) / 2.0 / a0; b1 = -(1.0 + c) / a0; b2 = b0; a1 = -2.0 * c / a0; a2 = (1.0 - al) / a0;
    }
    void setLP (double sr, double fc, double q)
    {
        const double w = 2.0 * kPi * fc / sr, c = std::cos (w), al = std::sin (w) / (2.0 * q), a0 = 1.0 + al;
        b0 = (1.0 - c) / 2.0 / a0; b1 = (1.0 - c) / a0; b2 = b0; a1 = -2.0 * c / a0; a2 = (1.0 - al) / a0;
    }
};

// filtro a variabili di stato (TPT): stabile con la frequenza che cambia a ogni campione
struct Svf
{
    double ic1 = 0, ic2 = 0, bp = 0, hp = 0;
    void reset() noexcept { ic1 = ic2 = bp = hp = 0; }
    static double gFor (double sr, double fc) noexcept { return std::tan (kPi * std::clamp (fc, 10.0, sr * 0.45) / sr); }
    inline double run (double x, double g, double k) noexcept   // ritorna il passa basso
    {
        const double a1 = 1.0 / (1.0 + g * (g + k)), a2 = g * a1, a3 = g * a2;
        const double v3 = x - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0 * v1 - ic1; ic2 = 2.0 * v2 - ic2;
        bp = v1; hp = x - k * v1 - v2;
        return v2;
    }
};

// tanh con anti-aliasing (ADAA del primo ordine): saturazione pulita senza oversampling né latenza
struct TanhAA
{
    double x1 = 0;
    void reset() noexcept { x1 = 0; }
    static inline double F (double x) noexcept { const double a = std::abs (x); return a + std::log1p (std::exp (-2.0 * a)) - 0.69314718055994531; }   // log cosh
    inline double run (double x) noexcept
    {
        const double d = x - x1;
        const double y = std::abs (d) < 1.0e-5 ? std::tanh (0.5 * (x + x1)) : (F (x) - F (x1)) / d;
        x1 = x;
        return y;
    }
};

// clip "duro" con ADAA: l'impianto al limite
struct ClipAA
{
    double x1 = 0;
    void reset() noexcept { x1 = 0; }
    static inline double F (double x) noexcept { const double a = std::abs (x); return a <= 1.0 ? 0.5 * x * x : a - 0.5; }
    inline double run (double x) noexcept
    {
        const double d = x - x1;
        const double y = std::abs (d) < 1.0e-6 ? std::clamp (0.5 * (x + x1), -1.0, 1.0) : (F (x) - F (x1)) / d;
        x1 = x;
        return y;
    }
};

inline double smoothstep (double e0, double e1, double x) noexcept
{
    const double t = std::clamp ((x - e0) / (e1 - e0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}
inline double dbToGain (double db) noexcept { return std::pow (10.0, db / 20.0); }

// ------------------------------------------------------------------ rilevatore di colpo (da BOUNCE/FORGE KICK)
struct HitDetector
{
    void prepare (double sampleRate)
    {
        sr = sampleRate;
        aF = coef (0.3); rF = coef (20.0); vR = coef (40.0);
        refractory = (int) (0.07 * sr);
        hp[0].setHP (sr, 150.0, 0.70710678); hp[1].setHP (sr, 1500.0, 0.70710678);
        reset();
    }
    void reset()
    {
        for (auto& b : env) b = 0;
        for (auto& b : valley) b = 0;
        hp[0].reset(); hp[1].reset();
        since = 1 << 30;
    }
    void setSensitivity (float s)
    {
        thrScale = std::pow (10.0, (0.5 - s) * 2.0);
        ratioScale = 1.0 + (0.5 - s) * 0.8;
    }
    bool process (double mono, double peak) noexcept
    {
        const double in[3] = { peak, std::abs (hp[0].run (mono)), std::abs (hp[1].run (mono)) };
        bool above[3] {};
        for (int b = 0; b < 3; ++b)
        {
            const double x = in[b];
            env[b] = x > env[b] ? aF * (env[b] - x) + x : rF * (env[b] - x) + x;
            valley[b] = env[b] < valley[b] ? env[b] : vR * (valley[b] - env[b]) + env[b];
            const double t = thr[b] * thrScale;
            above[b] = env[b] > t && env[b] > valley[b] * ratio[b] * ratioScale + t * 0.2;
        }
        lastFull = std::max (0.0, env[0] - valley[0]);   // di quanto sale il colpo sopra quello che c'era prima
        if (since < (1 << 30)) ++since;
        if ((above[1] || above[2]) && since > refractory) { since = 0; return true; }
        return false;
    }
    double sr = 48000.0, lastFull = 0;
    int since = 1 << 30, refractory = 3360;
private:
    double coef (double ms) const { return std::exp (-1.0 / (sr * ms * 0.001)); }
    Biquad hp[2];
    double env[3] {}, valley[3] {};
    static constexpr double thr[3] = { 0.05, 0.02, 0.01 }, ratio[3] = { 2.2, 3.0, 5.0 };
    double aF = 0, rF = 0, vR = 0, thrScale = 1, ratioScale = 1;
};

} // namespace dsp
