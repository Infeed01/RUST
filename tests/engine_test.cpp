// Test offline del motore RUST: loop di kick sintetici, controlli automatici e WAV di prova.
// clang++ -std=c++17 -O2 -o /tmp/et tests/engine_test.cpp && /tmp/et /tmp/rust
#include "../Source/RustEngine.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>
#include <string>

static const double SR = 48000.0, BPM = 140.0;
static int fails = 0;
static void check (bool ok, const std::string& what) { std::printf ("%s %s\n", ok ? "OK  " : "FAIL", what.c_str()); if (! ok) ++fails; }
static void writeWav (const std::string& path, const std::vector<float>& L, const std::vector<float>& R)
{
    FILE* f = std::fopen (path.c_str(), "wb");
    if (! f) return;
    const uint32_t n = (uint32_t) L.size(), data = n * 2 * 4;
    auto u32 = [&] (uint32_t v) { std::fwrite (&v, 4, 1, f); };
    auto u16 = [&] (uint16_t v) { std::fwrite (&v, 2, 1, f); };
    std::fwrite ("RIFF", 1, 4, f); u32 (36 + data); std::fwrite ("WAVEfmt ", 1, 8, f);
    u32 (16); u16 (3); u16 (2); u32 ((uint32_t) SR); u32 ((uint32_t) SR * 8); u16 (8); u16 (32);
    std::fwrite ("data", 1, 4, f); u32 (data);
    for (uint32_t i = 0; i < n; ++i) { std::fwrite (&L[i], 4, 1, f); std::fwrite (&R[i], 4, 1, f); }
    std::fclose (f);
}

// loop hardtechno sintetico: kick a ogni quarto (punch + corpo + coda distorta) e un hat in levare
struct Loop { std::vector<float> L, R; std::vector<int64_t> onsets; };
static Loop makeLoop (int bars)
{
    Loop lp;
    const int beat = (int) std::llround (SR * 60.0 / BPM);
    const size_t N = (size_t) (beat * 4 * bars);
    lp.L.assign (N, 0.0f); lp.R.assign (N, 0.0f);
    std::mt19937 rng (7); std::normal_distribution<double> nd (0, 1);
    for (int b = 0; b < bars * 4; ++b)
    {
        const int64_t at = (int64_t) b * beat;
        lp.onsets.push_back (at);
        double ph = 0;
        for (int i = 0; i < beat && at + i < (int64_t) N; ++i)
        {
            const double t = i / SR;
            const double f = 46.0 + 300.0 * std::exp (-t * 40.0) + 1200.0 * std::exp (-t * 500.0);
            ph += 2 * dsp::kPi * f / SR;
            double env = std::exp (-t / 0.16); if (t < 0.0005) env *= t / 0.0005;
            const double y = std::tanh (std::sin (ph) * env * 4.0) / std::tanh (4.0) * 0.8;
            lp.L[(size_t) (at + i)] += (float) y; lp.R[(size_t) (at + i)] += (float) y;
        }
        // hat in levare
        const int64_t h = at + beat / 2;
        double hp = 0, prev = 0;
        for (int i = 0; i < (int) (SR * 0.05) && h + i < (int64_t) N; ++i)
        {
            const double nz = nd (rng); hp = nz - prev; prev = nz;
            const float v = (float) (hp * 0.06 * std::exp (-i / (SR * 0.012)));
            lp.L[(size_t) (h + i)] += v; lp.R[(size_t) (h + i)] += v * 0.8f;
        }
    }
    return lp;
}

static void render (rust::Engine& e, rust::Params p, const Loop& in, std::vector<float>& L, std::vector<float>& R, int block = 512, bool transport = true)
{
    L = in.L; R = in.R;
    e.prepare (SR, 2);
    const double bps = BPM / 60.0 / SR;
    for (size_t s = 0; s < L.size(); s += (size_t) block)
    {
        const int n = (int) std::min<size_t> ((size_t) block, L.size() - s);
        p.bpm = (float) BPM; p.ppqValid = transport; p.ppqAtBlock = s * bps;
        e.setParams (p);
        float* io[2] = { L.data() + s, R.data() + s };
        e.process (io, 2, n);
    }
}
static double rms (const std::vector<float>& a, size_t from, size_t to) { double s = 0; for (size_t i = from; i < to; ++i) s += (double) a[i] * a[i]; return std::sqrt (s / std::max<size_t> (1, to - from)); }
static double maxDiff (const std::vector<float>& a, const std::vector<float>& b, size_t from, size_t to)
{ double m = 0; for (size_t i = from; i < std::min (to, a.size()); ++i) m = std::max (m, (double) std::abs (a[i] - b[i])); return m; }

int main (int argc, char** argv)
{
    const std::string dir = argc > 1 ? argv[1] : "/tmp/rust";
    std::system (("mkdir -p " + dir).c_str());
    const Loop loop = makeLoop (8);
    const double beat = SR * 60.0 / BPM, bar = 4 * beat;
    rust::Engine e;
    std::vector<float> L, R;

    {
        rust::Params p; render (e, p, loop, L, R);
        check (maxDiff (L, loop.L, 0, L.size()) == 0.0, "Rust 0: l'uscita è identica all'ingresso (bit per bit)");
    }
    // ogni livello di ruggine: niente NaN, volume stabile, WAV di prova
    for (int lvl : { 15, 30, 50, 70, 85, 100 })
    {
        rust::Params p; p.rust = lvl / 100.0f;
        render (e, p, loop, L, R);
        writeWav (dir + "/rust_" + std::to_string (lvl) + ".wav", L, R);
        bool fin = true; double pk = 0;
        for (size_t i = 0; i < L.size(); ++i) { fin &= std::isfinite (L[i]) && std::isfinite (R[i]); pk = std::max (pk, (double) std::abs (L[i])); }
        const double db = 20 * std::log10 (rms (L, (size_t) (2 * bar), L.size()) / rms (loop.L, (size_t) (2 * bar), L.size()));
        const double change = 20 * std::log10 (maxDiff (L, loop.L, (size_t) (2 * bar), L.size()) + 1e-9);
        std::printf ("     Rust %3d%%: volume %+.1f dB, picco %.2f, cambiamento max %.1f dB\n", lvl, db, pk, change);
        check (fin && pk < 1.5 && std::abs (db) < 2.5, "Rust " + std::to_string (lvl) + "%: niente NaN, volume stabile");
    }
    // il punch resta in piedi anche al massimo: i primi 15 ms di ogni colpo somigliano all'originale
    {
        rust::Params p; p.rust = 1.0f; p.subLockHz = 0; render (e, p, loop, L, R);
        double worst = 1;
        for (size_t b = 4; b < loop.onsets.size(); ++b)
        {
            const size_t a = (size_t) loop.onsets[b] + 48, z = a + (size_t) (0.015 * SR);
            double sxy = 0, sxx = 0, syy = 0;
            for (size_t i = a; i < z; ++i) { sxy += (double) L[i] * loop.L[i]; sxx += (double) loop.L[i] * loop.L[i]; syy += (double) L[i] * L[i]; }
            worst = std::min (worst, sxy / std::sqrt (sxx * syy + 1e-12));
        }
        std::printf ("     punch a Rust 100%%: correlazione minima %.2f\n", worst);
        check (worst > 0.7, "a Rust 100% il punch regge");
        // due colpi di fila non arrugginiscono uguale
        const size_t a1 = (size_t) loop.onsets[8], a2 = (size_t) loop.onsets[12], len = (size_t) (0.2 * SR);
        double d = 0; for (size_t i = 0; i < len; ++i) d = std::max (d, (double) std::abs (L[a1 + i] - L[a2 + i]));
        check (d > 0.05, "ogni colpo arrugginisce in modo diverso");
    }
    // Age: parte pulito e arrugginisce lungo 4 battute
    {
        rust::Params p; p.age = 1.0f; p.ageBars = 4; p.subLockHz = 0; render (e, p, loop, L, R);
        writeWav (dir + "/age_4bars.wav", L, R);
        const double d0 = maxDiff (L, loop.L, 0, (size_t) (0.2 * bar)), d3 = maxDiff (L, loop.L, (size_t) (3.5 * bar), (size_t) (3.95 * bar));
        std::printf ("     Age: differenza inizio %.3f, fine %.3f\n", d0, d3);
        check (d0 < 0.05 && d3 > 0.2, "Age: parte pulito e arrugginisce battuta dopo battuta");
        p.ppqValid = false; render (e, p, loop, L, R, 512, false);
        check (maxDiff (L, loop.L, 0, L.size()) == 0.0, "Age a trasporto fermo non fa niente (Rust 0)");
    }
    // Sub Lock: sotto 90 Hz il kick resta in fase e mono anche al massimo
    {
        auto lowpass = [] (const std::vector<float>& v) { std::vector<double> o (v.size()); dsp::Biquad a, b; a.setLP (SR, 60, 0.7071); b.setLP (SR, 60, 0.7071);
                                                          for (size_t i = 0; i < v.size(); ++i) o[i] = b.run (a.run (v[i])); return o; };
        for (float hz : { 90.0f, 0.0f })
        {
            rust::Params p; p.rust = 1.0f; p.subLockHz = hz; render (e, p, loop, L, R);
            // riferimento: il kick originale passato nel crossover senza ruggine (LP + HP, stessa rotazione di fase)
            std::vector<float> ap (loop.L.size());
            { dsp::Biquad l1, l2, h1, h2; l1.setLP (SR, 90, 0.70710678); l2.setLP (SR, 90, 0.70710678); h1.setHP (SR, 90, 0.70710678); h2.setHP (SR, 90, 0.70710678);
              for (size_t i = 0; i < ap.size(); ++i) ap[i] = (float) (l2.run (l1.run (loop.L[i])) + h2.run (h1.run (loop.L[i]))); }
            const auto a = lowpass (hz > 0 ? ap : loop.L), bl = lowpass (L), br = lowpass (R);
            double sxy = 0, sxx = 0, syy = 0, side = 0, mid = 0;
            for (size_t i = (size_t) (2 * bar); i < L.size(); ++i) { sxy += a[i] * bl[i]; sxx += a[i] * a[i]; syy += bl[i] * bl[i]; side += (bl[i] - br[i]) * (bl[i] - br[i]); mid += (bl[i] + br[i]) * (bl[i] + br[i]); }
            const double corr = sxy / std::sqrt (sxx * syy), lvl = 10 * std::log10 (syy / sxx), sideDb = 10 * std::log10 (side / mid + 1e-20);
            std::printf ("     Sub Lock %s: sotto 60 Hz livello %+.1f dB, correlazione %.3f, stereo %.0f dB\n", hz > 0 ? "90 Hz" : "off  ", lvl, corr, sideDb);
            if (hz > 0) check (corr > 0.97 && std::abs (lvl) < 1.0 && sideDb < -30, "Sub Lock: a Rust 100% il sub resta uguale, in fase e mono");
        }
    }
    // ogni modulo da solo: suona, niente NaN, volume stabile
    {
        static const char* nm[] = { "oxidation", "corrosion", "crumble", "hollow", "fold", "bite", "rattle" };
        for (int m = 0; m < rust::kMods; ++m)
        {
            rust::Params p; p.rust = 0.8f; p.on.fill (false); p.on[(size_t) m] = true;
            render (e, p, loop, L, R);
            writeWav (dir + "/modulo_" + nm[m] + ".wav", L, R);
            bool fin = true; double pk = 0;
            for (size_t i = 0; i < L.size(); ++i) { fin &= std::isfinite (L[i]) && std::isfinite (R[i]); pk = std::max (pk, (double) std::abs (L[i])); }
            const double db = 20 * std::log10 (rms (L, (size_t) (2 * bar), L.size()) / rms (loop.L, (size_t) (2 * bar), L.size()));
            const double ch = maxDiff (L, loop.L, (size_t) (2 * bar), L.size());
            std::printf ("     %-9s volume %+.1f dB, picco %.2f, cambiamento %.2f\n", nm[m], db, pk, ch);
            check (fin && pk < 1.5 && std::abs (db) < 3.0 && ch > 0.02, std::string ("modulo ") + nm[m] + ": suona, volume stabile");
        }
        rust::Params p; p.rust = 0.9f; p.on.fill (true); render (e, p, loop, L, R);
        writeWav (dir + "/catena_completa.wav", L, R);
        const double db = 20 * std::log10 (rms (L, (size_t) (2 * bar), L.size()) / rms (loop.L, (size_t) (2 * bar), L.size()));
        check (std::abs (db) < 3.0, "catena completa: volume stabile");
        p.on.fill (false); render (e, p, loop, L, R);
        check (maxDiff (L, loop.L, 0, L.size()) == 0.0, "tutti i moduli spenti: il suono passa identico");
    }
    // ordine della catena
    {
        bool rt = true;
        for (int i = 0; i < rust::kNumOrders; ++i) rt &= rust::orderToIndex (rust::indexToOrder (i)) == i;
        check (rt, "ordine: i 5040 ordini si salvano e si rileggono uguali");
        check (rust::indexToOrder (rust::classicOrderIndex()) == rust::Params {}.order, "ordine: il predefinito è Classic");
        rust::Params p; p.rust = 0.9f; p.on.fill (true);
        std::vector<float> Lc, Rc; render (e, p, loop, Lc, Rc);
        auto rev = p; std::reverse (rev.order.begin(), rev.order.end());
        render (e, rev, loop, L, R);
        writeWav (dir + "/catena_reverse.wav", L, R);
        const double dRev = maxDiff (L, Lc, (size_t) (2 * bar), L.size());
        const double dbRev = 20 * std::log10 (rms (L, (size_t) (2 * bar), L.size()) / rms (loop.L, (size_t) (2 * bar), L.size()));
        std::printf ("     Reverse: differenza da Classic %.2f, volume %+.1f dB\n", dRev, dbRev);
        check (dRev > 0.05 && std::abs (dbRev) < 3.0, "ordine Reverse: suona diverso da Classic, volume stabile");
        auto bad = p; bad.order = { 0, 0, 1, 2, 3, 4, 5 };
        render (e, bad, loop, L, R);
        check (maxDiff (L, Lc, 0, L.size()) == 0.0, "ordine non valido: torna a Classic");
        std::mt19937 rng (11); bool ok = true; double worst = 0;
        for (int k = 0; k < 24; ++k)
        {
            auto q = p; q.rust = 0.4f + 0.6f * (k % 6) / 5.0f; q.order = rust::indexToOrder ((int) (rng() % rust::kNumOrders));
            render (e, q, loop, L, R);
            bool fin = true; double pk = 0;
            for (size_t i = 0; i < L.size(); ++i) { fin &= std::isfinite (L[i]) && std::isfinite (R[i]); pk = std::max (pk, (double) std::abs (L[i])); }
            const double db = 20 * std::log10 (rms (L, (size_t) (2 * bar), L.size()) / rms (loop.L, (size_t) (2 * bar), L.size()));
            worst = std::max (worst, std::abs (db));
            ok &= fin && pk < 1.5 && std::abs (db) < 3.0;
        }
        std::printf ("     24 ordini a caso: scarto di volume massimo %.1f dB\n", worst);
        check (ok, "ordini a caso: niente NaN, volume stabile");
    }
    // blocchi diversi, mono
    {
        rust::Params p; p.rust = 0.8f; std::vector<float> L2, R2;
        render (e, p, loop, L, R, 512); render (e, p, loop, L2, R2, 37);
        check (maxDiff (L, L2, 0, L.size()) < 1e-6, "il risultato non dipende dalla dimensione del blocco");
    }
    // fuzz
    {
        std::mt19937 rng (5); std::uniform_real_distribution<float> U (0, 1);
        bool ok = true; double pk = 0;
        for (int round = 0; round < 30; ++round)
        {
            rust::Params p; p.rust = U (rng); p.age = U (rng); p.ageBars = 1 + (int) (U (rng) * 64); p.mix = U (rng); p.outDb = -12 + 24 * U (rng); p.keyHz = 30 + 900 * U (rng); p.subLockHz = U (rng) < 0.3 ? 0.0f : 60.0f + 60.0f * U (rng); for (auto& o : p.on) o = U (rng) < 0.6f; for (auto& a : p.amt) a = U (rng); p.order = rust::indexToOrder ((int) (U (rng) * rust::kNumOrders));
            std::vector<float> A ((size_t) SR * 2), B ((size_t) SR * 2);
            for (size_t i = 0; i < A.size(); ++i) { A[i] = (U (rng) - 0.5f) * (round % 4 == 0 ? 8.0f : 1.0f); B[i] = A[i]; }
            if (round % 5 == 0) { A[500] = NAN; A[900] = INFINITY; }
            e.prepare (SR, 2);
            for (size_t s = 0; s < A.size(); s += 300)
            {
                p.bpm = (float) (30 + round * 12); p.ppqValid = round % 2; p.ppqAtBlock = s * p.bpm / 60.0 / SR; e.setParams (p);
                float* io[2] = { A.data() + s, B.data() + s }; e.process (io, 2, (int) std::min<size_t> (300, A.size() - s));
            }
            for (size_t i = 0; i < A.size(); ++i) { ok &= std::isfinite (A[i]) && std::isfinite (B[i]); pk = std::max (pk, (double) std::abs (A[i])); }
        }
        std::printf ("     fuzz: picco massimo %.2f\n", pk);
        check (ok && pk < 40, "fuzz: niente NaN/Inf con parametri e ingressi estremi");
    }
    {
        rust::Params p; p.rust = 0.9f;
        const auto t0 = std::chrono::steady_clock::now();
        for (int k = 0; k < 4; ++k) render (e, p, loop, L, R);
        const double secs = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count(), audio = 4.0 * loop.L.size() / SR;
        std::printf ("     CPU: %.0fx tempo reale\n", audio / secs);
        check (audio / secs > 5.0, "CPU sotto controllo (le macchine di GitHub sono lente e variabili: qui si cercano solo regressioni gravi)");
    }
    std::printf (fails == 0 ? "TUTTO OK\n" : "%d TEST FALLITI\n", fails);
    return fails == 0 ? 0 : 1;
}
