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
            auto p0 = p; p0.mix = 0.0f; std::vector<float> Ld, Rd; render (e, p0, loop, Ld, Rd);   // stesso percorso, senza ruggine
            render (e, p, loop, L, R);
            writeWav (dir + "/modulo_" + nm[m] + ".wav", L, R);
            bool fin = true; double pk = 0;
            for (size_t i = 0; i < L.size(); ++i) { fin &= std::isfinite (L[i]) && std::isfinite (R[i]); pk = std::max (pk, (double) std::abs (L[i])); }
            const double db = 20 * std::log10 (rms (L, (size_t) (2 * bar), L.size()) / rms (loop.L, (size_t) (2 * bar), L.size()));
            const double ch = 20 * std::log10 (std::sqrt ([&] { double d = 0; for (size_t i = (size_t) (2 * bar); i < L.size(); ++i) d += std::pow (L[i] - Ld[i], 2.0); return d; }()) / std::sqrt ([&] { double d = 0; for (size_t i = (size_t) (2 * bar); i < L.size(); ++i) d += std::pow (Ld[i], 2.0); return d; }()));
            std::printf ("     %-9s volume %+.1f dB, picco %.2f, cambiamento rispetto al pulito %.1f dB\n", nm[m], db, pk, ch);
            check (fin && pk < 1.5 && std::abs (db) < 3.0 && ch > -30.0, std::string ("modulo ") + nm[m] + ": cambia davvero il suono, volume stabile");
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
    // 0.3: Punch, Room, Pitch track, Spread
    {
        rust::Params p; p.rust = 1.0f; p.on.fill (true);
        // senza Sub Lock il "pulito" è esattamente l'ingresso (con Sub Lock c'è la rotazione di fase del crossover, come nel Mix)
        auto p0 = p; p0.subLockHz = 0;
        std::vector<float> L0, R0; render (e, p0, loop, L0, R0);
        auto q = p0; q.punch = 1.0f; render (e, q, loop, L, R);
        // attacco: primi 6 ms di ogni colpo (dopo 2 battute) confrontati con l'ingresso
        auto attackCorr = [&] (const std::vector<float>& A)
        {
            double worst = 1.0;
            for (auto on : loop.onsets)
            {
                if (on < (int64_t) (2 * bar)) continue;
                const size_t a = (size_t) on, n = (size_t) (0.006 * SR);
                double xy = 0, xx = 0, yy = 0;
                for (size_t i = a; i < a + n; ++i) { xy += (double) A[i] * loop.L[i]; xx += (double) loop.L[i] * loop.L[i]; yy += (double) A[i] * A[i]; }
                worst = std::min (worst, xy / std::sqrt (xx * yy + 1e-12));
            }
            return worst;
        };
        const double c0 = attackCorr (L0), c1 = attackCorr (L);
        std::printf ("     Punch: correlazione attacco %.3f (Punch 0) -> %.3f (Punch 100)\n", c0, c1);
        check (c1 > 0.97 && c1 >= c0, "Punch 100: l'attacco del kick resta pulito");
        auto rm = p; rm.room = 1.0f; rm.rust = 0.8f; auto rm0 = rm; rm0.room = 0.0f;
        std::vector<float> La, Ra; render (e, rm0, loop, La, Ra); render (e, rm, loop, L, R);
        const double dbR = 20 * std::log10 (rms (L, (size_t) (2 * bar), L.size()) / rms (loop.L, (size_t) (2 * bar), L.size()));
        double side = 0, mid = 0, side0 = 0; for (size_t i = (size_t) (2 * bar); i < L.size(); ++i) { side += std::pow (L[i] - R[i], 2.0); mid += std::pow (L[i] + R[i], 2.0); side0 += std::pow (La[i] - Ra[i], 2.0); }
        const double dRoom = maxDiff (L, La, (size_t) (2 * bar), L.size());
        std::printf ("     Room: differenza %.2f, volume %+.1f dB, stereo %.1f dB\n", dRoom, dbR, 10 * std::log10 (side / mid));
        check (dRoom > 0.02 && std::abs (dbR) < 3.0 && side > 2.0 * side0, "Room: si sente, allarga lo stereo, il volume resta stabile");
        // il sub (sotto 60 Hz) non cambia con la Room
        auto lowp = [] (const std::vector<float>& a) { std::vector<double> y (a.size()); double s1 = 0, s2 = 0; const double c = 1 - std::exp (-2 * dsp::kPi * 50 / SR);
            for (size_t i = 0; i < a.size(); ++i) { s1 += c * (a[i] - s1); s2 += c * (s1 - s2); y[i] = s2; } return y; };
        const auto la = lowp (La), lb = lowp (L); double dd = 0, ee = 0;
        for (size_t i = (size_t) (2 * bar); i < la.size(); ++i) { dd += (la[i] - lb[i]) * (la[i] - lb[i]); ee += la[i] * la[i]; }
        std::printf ("     Room: sub cambiato di %.1f dB rispetto al sub\n", 10 * std::log10 (dd / ee + 1e-12));
        check (10 * std::log10 (dd / ee + 1e-12) < -20, "Room: il sub resta asciutto");
        // tutti i tipi di Room: niente NaN, volume stabile, sub asciutto, si sentono diversi tra loro
        {
            bool okT = true; std::vector<float> prevL;
            for (int ty = 0; ty < rust::kRoomTypes; ++ty)
            {
                auto q2 = rm; q2.roomType = ty; render (e, q2, loop, L, R);
                bool fin = true; for (size_t i = 0; i < L.size(); ++i) fin &= std::isfinite (L[i]) && std::isfinite (R[i]);
                const double dbT = 20 * std::log10 (rms (L, (size_t) (2 * bar), L.size()) / rms (loop.L, (size_t) (2 * bar), L.size()));
                const auto lt = lowp (L); double d2 = 0; for (size_t i = (size_t) (2 * bar); i < la.size(); ++i) d2 += (la[i] - lt[i]) * (la[i] - lt[i]);
                const double subDb = 10 * std::log10 (d2 / ee + 1e-12);
                const double diffPrev = prevL.empty() ? 1.0 : maxDiff (L, prevL, (size_t) (2 * bar), L.size());
                std::printf ("     Room tipo %d: volume %+.1f dB, sub cambiato %.1f dB, diverso dal precedente %.2f\n", ty, dbT, subDb, diffPrev);
                okT &= fin && std::abs (dbT) < 3.0 && subDb < -20 && diffPrev > 0.02;
                if (ty == 1) writeWav (dir + "/room_tank.wav", L, R);
                prevL = L;
            }
            check (okT, "Room: i 5 tipi suonano diversi, volume stabile, sub asciutto");
        }
        // Room width e Room pitch
        {
            auto sideE = [&] (const std::vector<float>& A, const std::vector<float>& B) { double sd = 0; for (size_t i = (size_t) (2 * bar); i < A.size(); ++i) sd += std::pow (A[i] - B[i], 2.0); return sd; };
            double sw[3]; int k = 0;
            for (float w : { 0.0f, 1.0f, 2.0f }) { auto q = rm; q.roomWidth = w; render (e, q, loop, L, R); sw[k++] = sideE (L, R); }
            std::printf ("     Room width: stereo 0%% %.1f dB, 100%% %.1f dB, 200%% %.1f dB (senza Room %.1f dB)\n", 10 * std::log10 (sw[0]), 10 * std::log10 (sw[1]), 10 * std::log10 (sw[2]), 10 * std::log10 (side0));
            check (std::abs (10 * std::log10 (sw[0] / side0)) < 1.5 && sw[2] > 1.5 * sw[1] && sw[1] > 2.0 * sw[0], "Room width: 0% mono, 200% più larga di 100%");
            bool okP = true; std::vector<float> L0p;
            for (float st : { -12.0f, 0.0f, 12.0f })
            {
                auto q = rm; q.roomPitch = st; q.roomType = 1; render (e, q, loop, L, R);
                bool fin = true; for (size_t i = 0; i < L.size(); ++i) fin &= std::isfinite (L[i]) && std::isfinite (R[i]);
                const double dbP = 20 * std::log10 (rms (L, (size_t) (2 * bar), L.size()) / rms (loop.L, (size_t) (2 * bar), L.size()));
                const double dP = L0p.empty() ? 1.0 : maxDiff (L, L0p, (size_t) (2 * bar), L.size());
                std::printf ("     Room pitch %+.0f st: volume %+.1f dB, diverso %.2f\n", st, dbP, dP);
                okP &= fin && std::abs (dbP) < 3.0 && dP > 0.02; L0p = L;
            }
            check (okP, "Room pitch: da -12 a +12 suona diverso, volume stabile");
        }
        bool ok = true; double worst = 0;
        for (float tr : { 0.0f, 1.0f }) for (float sp : { 0.0f, 1.0f })
        {
            auto t = p; t.rust = 0.6f; t.track = tr; t.spread = sp; t.on.fill (false); t.on[rust::Oxidation] = t.on[rust::Hollow] = true;
            render (e, t, loop, L, R);
            bool fin = true; for (size_t i = 0; i < L.size(); ++i) fin &= std::isfinite (L[i]) && std::isfinite (R[i]);
            const double db = 20 * std::log10 (rms (L, (size_t) (2 * bar), L.size()) / rms (loop.L, (size_t) (2 * bar), L.size()));
            worst = std::max (worst, std::abs (db)); ok &= fin && std::abs (db) < 3.0;
            if (tr > 0.5f && sp > 0.5f) writeWav (dir + "/metallo_track_spread.wav", L, R);
        }
        std::printf ("     Track/Spread: scarto di volume massimo %.1f dB\n", worst);
        check (ok, "Pitch track e Spread: niente NaN, volume stabile");
    }
    // Pitch track: kick che scendono, poi kick fermi a 46 Hz con hat forti in mezzo
    {
        rust::Engine te; te.prepare (SR, 2); rust::Params p; p.rust = 0.5f; p.track = 1.0f;
        const int beat = (int) (SR * 60 / BPM); const size_t N = (size_t) beat * 24;
        std::vector<float> A (N, 0.0f), B; std::mt19937 rng (9); std::normal_distribution<double> nd (0, 1);
        for (int b = 0; b < 24; ++b)
        {
            const bool sweep = b < 12; double ph = 0;
            for (int i = 0; i < beat; ++i)
            {
                const double t = i / SR, f = sweep ? 46.0 + 250.0 * std::exp (-t * 35.0) : 46.0;
                ph += 2 * dsp::kPi * f / SR; A[(size_t) (b * beat + i)] = (float) (0.8 * std::sin (ph) * std::exp (-t * 4));
            }
            for (int h = 1; h < 4; ++h) { const size_t at = (size_t) (b * beat + h * beat / 4); for (int i = 0; i < (int) (SR * 0.02); ++i) A[at + (size_t) i] += (float) (0.5 * nd (rng) * std::exp (-i / (SR * 0.004))); }
        }
        B = A;
        double sweepPeak = 0, flatMax = 0, rest = 0;
        for (size_t s = 0; s < N; s += 64)
        {
            te.setParams (p); float* io[2] = { A.data() + s, B.data() + s }; te.process (io, 2, (int) std::min<size_t> (64, N - s));
            const size_t b = s / (size_t) beat, in = s % (size_t) beat;
            if (b >= 4 && b < 12 && in < (size_t) (0.03 * SR)) sweepPeak = std::max (sweepPeak, te.pitchRatio());
            if (b >= 16 && in > (size_t) (0.12 * SR)) flatMax = std::max (flatMax, te.pitchRatio());
            rest = te.kickRestHz();
        }
        std::printf ("     Pitch track: picco sui kick che scendono %.2f, kick fermi %.2f, nota a riposo %.1f Hz\n", sweepPeak, flatMax, rest);
        check (sweepPeak > 1.8 && flatMax < 1.06 && std::abs (rest - 46.0) < 3.0, "Pitch track: segue la caduta del kick e torna sulla Key, anche con hat forti");
        // kick che scendono CON hat forti: gli hat non devono piegare il metallo, e il kick dopo parte subito alto
        rust::Engine t2; t2.prepare (SR, 2);
        std::vector<float> C (N, 0.0f), D;
        for (int b = 0; b < 24; ++b)
        {
            double ph = 0;
            for (int i = 0; i < beat; ++i) { const double t = i / SR, f = 46.0 + 250.0 * std::exp (-t * 35.0); ph += 2 * dsp::kPi * f / SR; C[(size_t) (b * beat + i)] = (float) (0.8 * std::sin (ph) * std::exp (-t * 4)); }
            for (int h = 1; h < 4; ++h) { const size_t at = (size_t) (b * beat + h * beat / 4); for (int i = 0; i < (int) (SR * 0.02); ++i) C[at + (size_t) i] += (float) (0.5 * nd (rng) * std::exp (-i / (SR * 0.004))); }
        }
        D = C; double lateMax = 0, head = 9;
        for (size_t s = 0; s < N; s += 32)
        {
            t2.setParams (p); float* io[2] = { C.data() + s, D.data() + s }; t2.process (io, 2, (int) std::min<size_t> (32, N - s));
            const size_t b = s / (size_t) beat, in = s % (size_t) beat;
            if (b >= 4 && in > (size_t) (0.18 * SR)) lateMax = std::max (lateMax, t2.pitchRatio());
            if (b >= 4 && in >= (size_t) (0.006 * SR) && in < (size_t) (0.006 * SR) + 32) head = std::min (head, t2.pitchRatio());
        }
        std::printf ("     Pitch track con hat: dopo 180 ms al massimo %.2f, a 6 ms dal kick almeno %.2f\n", lateMax, head);
        check (lateMax < 1.3 && head > 1.6, "Pitch track: gli hat non piegano il metallo, il kick parte subito alto");
    }
    // il tubo (Hollow) è intonato sulla Key (un'ottava sopra) a vari sample rate
    {
        bool ok = true;
        for (double sr : { 44100.0, 48000.0, 96000.0 })
            for (int key : { 0, 5, 11 })   // C, F, B
            {
                const double keyHz = 130.8128 * std::pow (2.0, key / 12.0), want = 2.0 * keyHz;
                rust::Engine pe; pe.prepare (sr, 2);
                rust::Params p; p.rust = 0.6f; p.on.fill (false); p.on[rust::Hollow] = true; p.track = 0; p.spread = 0; p.subLockHz = 0; p.keyHz = (float) keyHz; p.mix = 1;
                const size_t N = (size_t) (sr * 6.0); std::vector<float> A (N, 0.0f), B (N, 0.0f);
                std::mt19937 rng (3); std::normal_distribution<double> nd (0, 1);
                for (size_t i = 0; i < N; ++i) A[i] = B[i] = (float) (0.2 * nd (rng));   // rumore: il tubo lo colora sulle sue armoniche
                for (size_t s = 0; s < N; s += 256) { pe.setParams (p); float* io[2] = { A.data() + s, B.data() + s }; pe.process (io, 2, (int) std::min<size_t> (256, N - s)); }
                // picco dello spettro medio (Welch: tanti pezzi da 0,25 s) vicino alla nota
                double best = 0, bf = 0;
                const size_t seg = (size_t) (sr * 0.25);
                for (double f = want * 0.94; f < want * 1.06; f += want * 0.0004)
                {
                    double pw = 0;
                    for (size_t a = N / 3; a + seg <= N; a += seg / 2)
                    {
                        double re = 0, im = 0;
                        for (size_t i = 0; i < seg; ++i) { const double w = 0.5 - 0.5 * std::cos (2 * dsp::kPi * i / seg); const double ph = 2 * dsp::kPi * f * i / sr; re += A[a + i] * w * std::cos (ph); im += A[a + i] * w * std::sin (ph); }
                        pw += re * re + im * im;
                    }
                    if (pw > best) { best = pw; bf = f; }
                }
                const double cents = 1200 * std::log2 (bf / want);
                std::printf ("     tubo %5.0f Hz, key %2d: %+.1f cent\n", sr, key, cents);
                ok &= std::abs (cents) < 12.0;
            }
        check (ok, "Hollow: il tubo è intonato sulla Key (entro 12 cent) a 44.1, 48 e 96 kHz");
    }
    // mono vero (un canale): niente NaN, il suono cambia, volume stabile
    {
        rust::Engine me; me.prepare (SR, 1); rust::Params p; p.rust = 0.8f; p.on.fill (true); p.room = 0.5f; p.spread = 1.0f;
        std::vector<float> M = loop.L;
        for (size_t s = 0; s < M.size(); s += 512) { p.bpm = (float) BPM; p.ppqValid = true; p.ppqAtBlock = s * BPM / 60.0 / SR; me.setParams (p); float* io[1] = { M.data() + s }; me.process (io, 1, (int) std::min<size_t> (512, M.size() - s)); }
        bool fin = true; for (float v : M) fin &= std::isfinite (v);
        const double db = 20 * std::log10 (rms (M, (size_t) (2 * bar), M.size()) / rms (loop.L, (size_t) (2 * bar), M.size()));
        check (fin && std::abs (db) < 3.0 && maxDiff (M, loop.L, 0, M.size()) > 0.05, "mono (1 canale): funziona, volume stabile");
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
            rust::Params p; p.rust = U (rng); p.age = U (rng); p.ageBars = 1 + (int) (U (rng) * 64); p.mix = U (rng); p.outDb = -12 + 24 * U (rng); p.keyHz = 30 + 900 * U (rng); p.subLockHz = U (rng) < 0.3 ? 0.0f : 60.0f + 60.0f * U (rng); for (auto& o : p.on) o = U (rng) < 0.6f; for (auto& a : p.amt) a = U (rng); p.order = rust::indexToOrder ((int) (U (rng) * rust::kNumOrders)); p.track = U (rng); p.spread = U (rng); p.punch = U (rng); p.room = U (rng); p.roomType = (int) (U (rng) * 5) % 5; p.roomWidth = 2 * U (rng); p.roomPitch = -12 + 24 * U (rng);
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
