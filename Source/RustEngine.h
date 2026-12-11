#pragma once
// RUST - motore
// C++ puro, nessuna dipendenza da JUCE: si testa offline e si usa identico nel plugin.
//
// Una manopola sola, Rust, fa passare il kick per tre stadi della ruggine che si sommano:
//   1. Ossidazione   (0 → ~35%)   il metallo si opacizza: alte che si spengono, saturazione calda, una lamiera
//                                  accordata sulla Key che vibra sotto il colpo
//   2. Corrosione    (~30 → ~70%) la superficie si bucherella: micro-buchi nella forma d'onda, distorsione ruvida,
//                                  grana che segue il segnale (respira col colpo)
//   3. Sgretolamento (~60 → 100%) il ferro si sbriciola: la coda si spezza in frammenti (buchi, ripetizioni,
//                                  pezzi che calano), bitcrush; il punch resta in piedi
// Age fa arrugginire il kick da solo lungo N battute. Ogni colpo arrugginisce in modo un po' diverso.
// Il volume resta quello del kick pulito mentre giri Rust. Latenza zero. Con Rust 0 l'uscita è identica all'ingresso.

#include "Dsp.h"

namespace rust
{
using namespace dsp;

// moduli della catena: ognuno si accende/spegne e ha la sua quantità; la manopola Rust li guida tutti
enum Mod : int { Oxidation = 0, Corrosion, Crumble, Hollow, Fold, Bite, Rattle, kMods };

struct Params
{
    std::array<bool, kMods>  on  { true, true, true, false, false, false, false };
    std::array<float, kMods> amt { 1, 1, 1, 1, 1, 1, 1 };
    // ordine dei moduli nella catena (una permutazione di 0..6). Classic = Ox, Hollow, Fold, Bite, Corrosion, Rattle, Crumble
    std::array<int, kMods>   order { Oxidation, Hollow, Fold, Bite, Corrosion, Rattle, Crumble };
    float  subLockHz  = 90.0f;    // sotto questa frequenza il kick resta pulito, in fase e mono (0 = off)
    float  rust       = 0.0f;     // 0..1
    float  age        = 0.0f;     // 0..1: quanta ruggine in più arriva da sola lungo ageBars
    int    ageBars    = 16;
    float  bpm        = 140.0f;
    bool   ppqValid   = false;
    double ppqAtBlock = 0.0;
    float  keyHz      = 174.61f;  // F
    float  mix        = 1.0f;
    float  outDb      = 0.0f;
};

// ordine della catena salvato come un solo numero (0..5039): codice di Lehmer della permutazione dei 7 moduli
constexpr int kNumOrders = 5040;
inline int orderToIndex (const std::array<int, kMods>& o) noexcept
{
    int idx = 0;
    for (int i = 0; i < kMods; ++i)
    {
        int smaller = 0;
        for (int j = i + 1; j < kMods; ++j) if (o[(size_t) j] < o[(size_t) i]) ++smaller;
        int f = 1; for (int k = 2; k <= kMods - 1 - i; ++k) f *= k;
        idx += smaller * f;
    }
    return idx;
}
inline std::array<int, kMods> indexToOrder (int idx) noexcept
{
    idx = std::clamp (idx, 0, kNumOrders - 1);
    std::array<int, kMods> out {};
    bool used[kMods] {};
    for (int i = 0; i < kMods; ++i)
    {
        int f = 1; for (int k = 2; k <= kMods - 1 - i; ++k) f *= k;
        int d = idx / f; idx %= f;
        for (int m = 0; m < kMods; ++m) if (! used[m]) { if (d-- == 0) { out[(size_t) i] = m; used[m] = true; break; } }
    }
    return out;
}
inline int classicOrderIndex() noexcept { return orderToIndex (Params {}.order); }

class Engine
{
public:
    static constexpr int kMaxCh = 2, kSnapBins = 300;   // snapshot del colpo: 300 barre da 1 ms

    void prepare (double sampleRate, int numChannels)
    {
        sr = sampleRate;
        nch = std::clamp (numChannels, 1, kMaxCh);
        ringSize = 1;
        while (ringSize < (int) (sr * 1.0)) ringSize <<= 1;
        mask = ringSize - 1;
        for (auto& r : ring) r.assign ((size_t) ringSize, 0.0f);
        det.prepare (sr);
        det.setSensitivity (0.5f);
        snapBin = std::max (1, (int) (sr * 0.001));
        reset();
    }

    void reset()
    {
        for (auto& r : ring) std::fill (r.begin(), r.end(), 0.0f);
        for (auto& c : chs) c = Channel {};
        det.reset();
        now = 0; rng = 0x2545F491u;
        rSm = p.rust; gainSm = 1; rmsIn = rmsOut = 0; env = 0;
        sinceHit = 1 << 30; pending = -1; pendingMax = 0; hitRef = 0; hits = 0;
        frag = Frag {}; hitVar = HitVar {};
        mixSm = p.mix; outSm = dbToGain (p.outDb);
        lastKey = -1; lastSub = -1; ratPh = 0; pkRest = pkFull = 0; apMix = 0;
        snapPos = -1;
        fresh = true; pkIn = pkOut = 0;
    }

    void setParams (const Params& np)
    {
        p = np;
        p.rust = std::clamp (p.rust, 0.0f, 1.0f);
        p.age = std::clamp (p.age, 0.0f, 1.0f);
        p.bpm = std::clamp (p.bpm, 30.0f, 400.0f);
        p.ageBars = std::clamp (p.ageBars, 1, 256);
        bool seen[kMods] {}; bool ok = true;
        for (int m : p.order) { if (m < 0 || m >= kMods || seen[m]) { ok = false; break; } seen[m] = true; }
        if (! ok) p.order = Params {}.order;
    }

    void process (float* const* io, int numCh, int n) noexcept
    {
        const int c = std::min (numCh, nch);
        if (c <= 0 || n <= 0) return;
        const double bps = p.bpm / 60.0 / sr;
        const double sm60 = std::exp (-1.0 / (sr * 0.06)), sm20 = std::exp (-1.0 / (sr * 0.02));
        const double cRms = 1.0 - std::exp (-1.0 / (sr * 0.3)), cGain = 1.0 - std::exp (-1.0 / (sr * 0.15));
        const double envA = std::exp (-1.0 / (sr * 0.0005)), envR = std::exp (-1.0 / (sr * 0.06));
        const double outT = dbToGain (p.outDb);
        const int confirmS = std::max (1, (int) (0.002 * sr));
        const double hitRefDecay = std::exp (-1.0 / (sr * 3.0));
        const double punchS = 0.022 * sr;
        const double pkRel = std::exp (-1.0 / (sr * 0.4));
        const double apSm = std::exp (-1.0 / (sr * 0.003));
        if (p.keyHz != lastKey) { lastKey = p.keyHz; setResonator (p.keyHz); }
        if (p.subLockHz != lastSub)
        {
            lastSub = p.subLockHz;
            if (lastSub > 0) for (auto& ch : chs)
            {
                ch.sub1.setLP (sr, lastSub, 0.70710678); ch.sub2.setLP (sr, lastSub, 0.70710678);
                ch.hp1.setHP (sr, lastSub, 0.70710678);  ch.hp2.setHP (sr, lastSub, 0.70710678);
            }
        }

        for (int i = 0; i < n; ++i)
        {
            // ---- quanta ruggine adesso (Rust + Age lungo le battute)
            double target = p.rust;
            if (p.age > 0.0f && p.ppqValid)
            {
                const double q = p.ppqAtBlock + i * bps, span = 4.0 * p.ageBars;
                const double ramp = q / span - std::floor (q / span);
                target += (1.0 - p.rust) * p.age * ramp;
            }
            if (fresh) { fresh = false; rSm = target; mixSm = p.mix; outSm = outT; }
            rSm = target + sm60 * (rSm - target);
            mixSm = p.mix + sm20 * (mixSm - p.mix);
            outSm = outT + sm20 * (outSm - outT);
            const double r = rSm;

            // ---- ingresso e rilevamento dei colpi (per proteggere il punch e cambiare la ruggine a ogni colpo)
            double x[kMaxCh] {}, mono = 0, peak = 0;
            for (int ch = 0; ch < c; ++ch)
            {
                float v = io[ch][i];
                if (! std::isfinite (v)) v = 0.0f;
                x[ch] = v; mono += v; peak = std::max (peak, std::abs ((double) v));
            }
            env = peak + (peak > env ? envA : envR) * (env - peak);
            if (sinceHit < (1 << 30)) ++sinceHit;
            if (det.process (mono / c, peak) && pending < 0) { pending = confirmS; pendingMax = 0; }
            if (pending >= 0)
            {
                pendingMax = std::max (pendingMax, det.lastFull);
                if (pending-- == 0)
                {
                    pending = -1;
                    if (pendingMax >= 0.3 * hitRef) { hitRef = std::max (hitRef, pendingMax); onHit(); }
                    else det.since = det.refractory + 1;
                }
            }
            hitRef *= hitRefDecay;
            const double guard = smoothstep (0.6 * punchS, punchS, (double) sinceHit);


            // pesi dei moduli: dove entra ciascuno lungo la manopola × acceso/spento × quantità
            auto W = [&] (Mod m, double lo, double hi) { return p.on[(size_t) m] ? smoothstep (lo, hi, r) * p.amt[(size_t) m] : 0.0; };
            const double o = W (Oxidation, 0.0, 0.35), co = W (Corrosion, 0.28, 0.68), k = W (Crumble, 0.6, 1.0);
            const double wHol = W (Hollow, 0.05, 0.6), wFold = W (Fold, 0.15, 0.8), wBite = W (Bite, 0.35, 1.0), wRat = W (Rattle, 0.25, 0.9);
            if (k > 0.001) stepFrag (k, sinceHit < punchS);
            else frag = Frag {};
            const bool active = r > 1.0e-5 && (o + co + k + wHol + wFold + wBite + wRat) > 1.0e-6;

            // coefficienti calcolati una volta per campione (non per canale)
            double oxG = 1, oxB = 0, oxNorm = 1, oxLg = 1, coG = 1, coB = 0, coNorm = 1, tB = 0, tCo = 0;
            if (active && o > 0)
            {
                oxG = dbToGain (2.0 + 8.0 * o * hitVar.drive); oxB = 0.05 * o * hitVar.bias; oxNorm = std::pow (oxG, -0.8);
                oxLg = Svf::gFor (sr, 20000.0 * std::pow (0.32, o) * hitVar.tone); tB = std::tanh (oxB);
            }
            if (active && co > 0)
            {
                coG = dbToGain (co * 13.0 * hitVar.drive); coB = 0.08 * co * hitVar.bias; coNorm = std::pow (coG, -0.75); tCo = std::tanh (coB);
            }
            const double holFb = 0.55 + 0.38 * std::min (1.0, wHol), foldA = 1.0 + 5.0 * wFold * hitVar.drive;
            double rattlePulse = 0;
            if (active && wRat > 0)
            {
                ratPh += hitVar.rattleHz * (0.9 + 0.2 * rnd01()) / sr;
                if (ratPh >= 1.0) ratPh -= 1.0;
                rattlePulse = (ratPh < 0.12 ? 1.0 : -0.136) + 0.6 * (rnd01() - 0.5);
            }

            // ---- Sub Lock: crossover Linkwitz-Riley 24 dB/ott. La ruggine lavora solo sulla banda alta, il sub
            // (passa basso) torna intatto e mono. Le due bande sommate ridanno il kick con la stessa ampiezza
            // (solo una rotazione di fase nel crossover, la stessa usata anche per il dry del Mix: niente filtri a pettine).
            const bool subOn = active && lastSub > 0;
            double sub[kMaxCh] {}, hi[kMaxCh] {}, rest[kMaxCh] {}, subMono = 0;
            for (int ch = 0; ch < c; ++ch)
            {
                auto& cs = chs[ch];
                sub[ch] = cs.sub2.run (cs.sub1.run (x[ch]));   // i filtri girano sempre: niente salti quando si accende
                hi[ch] = cs.hp2.run (cs.hp1.run (x[ch]));
                rest[ch] = subOn ? hi[ch] : x[ch];
                subMono += sub[ch];
            }
            subMono /= c;

            double restPk = 0;
            for (int ch = 0; ch < c; ++ch)
            {
                auto& s_ = chs[ch];
                double s = rest[ch];
                restPk = std::max (restPk, std::abs (s));
                if (active)
                {
                  for (const int mod : p.order)
                  switch (mod)
                  {
                    case Oxidation:   // OSSIDAZIONE
                    if (o > 0)
                    {
                        const double sat = (s_.oxSat.run (s * oxG + oxB) - tB) * oxNorm;
                        const double ox = s_.oxLp.run (sat, oxLg, 0.8);
                        s += o * (ox - s);
                    }
                    break;
                    case Hollow:      // HOLLOW: un tubo arrugginito, pettine accordato sulla Key (un'ottava sopra), con smorzamento nel giro
                    if (wHol > 0)
                    {
                        const double rd = s_.combRead (combDelay);
                        s_.combLp += 0.45 * (rd - s_.combLp);
                        const double v = s + holFb * s_.combLp;
                        s_.combWrite (v);
                        s += std::min (1.0, wHol) * (v * (1.0 - holFb) * 1.8 - s) * 0.8;
                    }
                    else s_.combWrite (s);
                    break;
                    case Fold:        // FOLD: lamiera piegata, wavefolder a seno (con anti-aliasing)
                    if (wFold > 0)
                    {
                        const double fx = s_.fold.run (s, foldA) * 0.8;
                        s += std::min (1.0, wFold) * (fx - s);
                    }
                    break;
                    case Bite:        // BITE: raddrizzatore, aggiunge l'ottava sopra e morde
                    if (wBite > 0)
                    {
                        const double rect = s_.rect.run (s);
                        s_.biteDc += biteDcC * (rect - s_.biteDc);
                        const double bt = s_.biteSat.run ((0.45 * s + 1.25 * (rect - s_.biteDc)) * 1.6) / 1.4;
                        s += std::min (1.0, wBite) * (bt - s);
                    }
                    break;
                    case Corrosion:   // CORROSIONE
                    if (co > 0)
                    {
                        if (s_.holeLeft <= 0 && rnd01() < hitVar.holeRate * co / sr)
                        {
                            s_.holeLen = std::max (4.0, (0.15 + 1.25 * rnd01()) * 0.001 * sr);
                            s_.holeLeft = s_.holeLen;
                            s_.holeDepth = (0.45 + 0.55 * rnd01()) * std::min (1.0, co);
                        }
                        if (s_.holeLeft > 0)
                        {
                            const double ph = 1.0 - s_.holeLeft / s_.holeLen, sh = std::sin (kPi * ph);
                            s *= 1.0 - s_.holeDepth * sh * sh;
                            s_.holeLeft -= 1.0;
                        }
                        const double rough = (0.55 * (s_.coSat.run (s * coG + coB) - tCo) + 0.45 * s_.coClip.run (s * coG * 0.8)) * coNorm;
                        s += std::min (1.0, co) * (rough - s);
                        s_.gritLp += gritC * (s - s_.gritLp);
                        const double hp = s - s_.gritLp;
                        const double nz = rnd01() - 0.5;
                        s_.nzLp += 0.55 * (nz - s_.nzLp);
                        s += hp * s_.nzLp * co * 1.1;
                    }
                    break;
                    case Rattle:      // RATTLE: un bullone allentato che sfrigola solo sui picchi del colpo
                    if (wRat > 0)
                    {
                        const double excess = std::max (0.0, std::abs (s) - 0.5 * pkRest);
                        double rt = excess * rattlePulse * 1.6;
                        s_.ratHp1 += ratHpC * (rt - s_.ratHp1); rt -= s_.ratHp1;
                        s_.ratHp2 += ratHpC * (rt - s_.ratHp2); rt -= s_.ratHp2;
                        rt = s_.ratLp.run (rt, ratLg, 1.0);
                        s += wRat * rt;
                    }
                    break;
                    case Crumble:     // SGRETOLAMENTO (solo dopo il punch): spezza quello che gli arriva da prima nella catena
                    ring[(size_t) ch][(size_t) (now & mask)] = (float) s;
                    if (k > 0.001)
                    {
                        double fr = readFrag (ch);
                        if (--s_.holdCount <= 0)
                        {
                            s_.holdCount = 1 + (int) (std::min (1.0, k) * hitVar.hold * 9.0);
                            const double bits = 16.0 - std::min (1.0, k) * hitVar.bits * 9.0, q = std::pow (2.0, bits - 1.0);
                            s_.held = std::round (fr * q) / q;
                        }
                        fr += std::min (1.0, k) * 0.85 * (s_.held - fr);
                        s += std::min (1.0, k) * guard * (fr - s);
                    }
                    break;
                    default: break;
                  }
                    // la lamiera accordata sotto il colpo (parte dell'Ossidazione)
                    if (o > 0)
                    {
                        s_.resHp += resHpC * (rest[ch] - s_.resHp);
                        const double ex = (rest[ch] - s_.resHp) * o;
                        double sum = 0;
                        for (int m = 0; m < kModes; ++m)
                        {
                            s_.modes[(size_t) m].run (ex, resG[ch][m], resK[ch][m]);
                            sum += modeGain[m] * s_.modes[(size_t) m].bp * resK[ch][m];
                        }
                        s += s_.resSat.run (sum * 140.0) * (0.06 + 0.1 * co) * o;
                    }
                }
                else { ring[(size_t) ch][(size_t) (now & mask)] = (float) s; s_.combWrite (s); }
                wet[ch] = s;
            }
            pkRest = std::max (restPk, pkRest * pkRel);

            // ---- volume stabile: la parte arrugginita segue energia e picchi della banda che arrugginisce (lento: niente pompaggio)
            double inE = 0, outE = 0, inP = 0, outP = 0, fullP = 0;
            for (int ch = 0; ch < c; ++ch)
            {
                inE += rest[ch] * rest[ch]; outE += wet[ch] * wet[ch];
                inP = std::max (inP, std::abs (rest[ch])); outP = std::max (outP, std::abs (wet[ch])); fullP = std::max (fullP, std::abs (x[ch]));
            }
            pkIn = std::max (inP, pkIn * pkRel); pkFull = std::max (fullP, pkFull * pkRel);
            if (active)
            {
                rmsIn += cRms * (inE - rmsIn); rmsOut += cRms * (outE - rmsOut); pkOut = std::max (outP, pkOut * pkRel);
                const double want = std::clamp (std::min (std::sqrt ((rmsIn + 1.0e-10) / (rmsOut + 1.0e-10)), 1.1 * (pkIn + 1.0e-6) / (pkOut + 1.0e-6)), 0.3, 2.8);
                gainSm += cGain * (want - gainSm);
            }
            // il percorso "a bande" entra e esce con una dissolvenza di 10 ms quando la ruggine parte da 0 o ci torna
            const double apT = active ? 1.0 : 0.0;
            apMix = apT + apSm * (apMix - apT);
            if (! active && apMix < 1.0e-5) { apMix = 0; rmsIn = rmsOut = 0; pkOut = 0; gainSm = 1; }
            double outPk = 0, inPk = 0;
            for (int ch = 0; ch < c; ++ch)
            {
                double fin = x[ch];
                if (apMix > 0)
                {
                    const double dryAp = subOn ? sub[ch] + hi[ch] : x[ch];
                    double w = softCeil (wet[ch] * gainSm, std::max (0.02, pkIn * 1.12), 0.75);   // la ruggine non supera i suoi picchi
                    if (subOn) w += subMono;                                                       // sub intatto e mono
                    w = softCeil (w, std::max (0.02, pkFull * 1.25), 0.9);                         // tetto sul totale, solo sui picchi
                    const double band = dryAp + mixSm * (w - dryAp);
                    fin = x[ch] + apMix * (band - x[ch]);
                }
                fin *= outSm;
                io[ch][i] = (float) fin;
                outPk = std::max (outPk, std::abs (fin));
                inPk = std::max (inPk, std::abs (x[ch]));
            }
            for (int ch = c; ch < numCh; ++ch) io[ch][i] = io[0][i];
            snapshot (inPk, outPk);
            ++now;
        }
        rustShown.store ((float) rSm);
    }

    // ---- per l'interfaccia
    float currentRust() const noexcept { return rustShown.load(); }
    int64_t totalHits() const noexcept { return hits; }
    std::array<std::atomic<float>, kSnapBins> snapIn {}, snapOut {};   // l'ultimo colpo completo: ingresso e uscita
    std::atomic<int> snapSeq { 0 };

private:
    static constexpr int kModes = 5;
    static constexpr double modeRatio[kModes] = { 1.0, 2.32, 4.25, 6.63, 9.38 };   // lastra (inarmonica)
    static constexpr double modeGain[kModes] = { 1.0, 0.7, 0.45, 0.3, 0.2 };

    struct Channel
    {
        TanhAA oxSat, coSat, resSat;
        ClipAA coClip;
        Svf oxLp;
        std::array<Svf, kModes> modes;
        double gritLp = 0, nzLp = 0, resHp = 0;
        double holeLeft = 0, holeLen = 1, holeDepth = 0;
        int holdCount = 0;
        double held = 0;
        // Sub Lock
        Biquad sub1, sub2, hp1, hp2;
        // Hollow: linea del pettine
        std::array<float, 4096> comb {};
        int combW = 0;
        double combLp = 0;
        double combRead (double d) const noexcept
        {
            const double pos = (double) combW - d;
            const int i0 = (int) std::floor (pos);
            const double f = pos - i0;
            const float a = comb[(size_t) (i0 & 4095)], b = comb[(size_t) ((i0 + 1) & 4095)];
            return a + f * (b - a);
        }
        void combWrite (double v) noexcept { comb[(size_t) (combW & 4095)] = (float) v; ++combW; }
        // Fold, Bite, Rattle
        struct SinFold   // wavefolder a seno con ADAA: y = sin(a x)
        {
            double x1 = 0;
            double run (double x, double a) noexcept
            {
                const double d = x - x1;
                double y = std::abs (d) < 1.0e-6 ? std::sin (a * 0.5 * (x + x1)) : (std::cos (a * x1) - std::cos (a * x)) / (a * d);
                x1 = x;
                return y;
            }
        } fold;
        struct Rect      // |x| con ADAA
        {
            double x1 = 0;
            static double F (double x) noexcept { return 0.5 * x * std::abs (x); }
            double run (double x) noexcept
            {
                const double d = x - x1;
                const double y = std::abs (d) < 1.0e-6 ? std::abs (0.5 * (x + x1)) : (F (x) - F (x1)) / d;
                x1 = x;
                return y;
            }
        } rect;
        TanhAA biteSat;
        double biteDc = 0, ratHp1 = 0, ratHp2 = 0;
        Svf ratLp;
    };
    // variazioni di ogni colpo: nessun colpo arrugginisce uguale
    struct HitVar { double drive = 1, bias = 1, tone = 1, holeRate = 180, hold = 0.6, bits = 0.7, fragBias = 0, rattleHz = 420; };
    struct Frag
    {
        double left = 0, lag = 0, rate = 1, amp = 1, ampT = 1;
        double prevLag = 0, xf = 0;
    };

    uint32_t rnd() noexcept { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
    double rnd01() noexcept { return (rnd() & 0xffffff) / 16777216.0; }
    double vary (double a, double b) noexcept { return a + (b - a) * rnd01(); }

    void onHit()
    {
        ++hits;
        sinceHit = 0;
        hitVar.drive = vary (0.8, 1.2);
        hitVar.bias = rnd01() < 0.5 ? -vary (0.5, 1.2) : vary (0.5, 1.2);
        hitVar.tone = vary (0.8, 1.15);
        hitVar.holeRate = vary (70.0, 320.0);
        hitVar.hold = vary (0.2, 1.0);
        hitVar.bits = vary (0.4, 1.0);
        hitVar.fragBias = vary (-0.15, 0.15);
        hitVar.rattleHz = vary (280.0, 650.0);
        // il punch torna pulito: il frammento in corso si chiude subito
        startFragPass();
        snapPos = 0;
    }

    static double softCeil (double y, double c, double knee) noexcept
    {
        const double a = std::abs (y), t = knee * c;
        if (a <= t) return y;
        const double out = t + (c - t) * std::tanh ((a - t) / (c - t));
        return y < 0 ? -out : out;
    }

    void startFragPass()
    {
        frag.prevLag = frag.lag; frag.xf = xfLen();
        frag.lag = 0; frag.rate = 1; frag.ampT = 1;
        frag.left = 0.022 * sr;
    }
    double xfLen() const noexcept { return std::max (8.0, 0.0012 * sr); }

    void stepFrag (double k, bool inPunch) noexcept
    {
        if (frag.left <= 0)
        {
            const double len = vary (5.0, 38.0) * (1.15 - 0.5 * k) * 0.001 * sr;
            frag.prevLag = frag.lag; frag.xf = xfLen();
            frag.left = len; frag.rate = 1; frag.ampT = 1;
            if (inPunch) { frag.lag = 0; }
            else
            {
                const double u = rnd01() + hitVar.fragBias;
                const double pPass = 0.5 - 0.25 * k, pGap = pPass + 0.12 + 0.15 * k, pRep = pGap + 0.2;
                if (u < pPass) frag.lag = 0;                                             // il pezzo resta
                else if (u < pGap) { frag.lag = 0; frag.ampT = vary (0.0, 0.12); }       // il pezzo cade: buco
                else if (u < pRep) frag.lag = std::min (frag.lag + len * vary (0.6, 1.3), 0.25 * sr);   // ripete un pezzo
                else frag.rate = 1.0 - vary (0.015, 0.07);                               // il pezzo cala (scivola giù)
            }
        }
        frag.left -= 1.0;
        frag.lag = std::min (frag.lag + (1.0 - frag.rate), 0.4 * sr);
        frag.amp += 0.02 * (frag.ampT - frag.amp);
        if (frag.xf > 0) frag.xf -= 1.0;
    }

    double readFrag (int ch) const noexcept
    {
        const double a = tape (ch, frag.lag);
        if (frag.xf <= 0) return a * frag.amp;
        const double w = frag.xf / xfLen();
        return (a * (1.0 - w) + tape (ch, frag.prevLag) * w) * frag.amp;
    }

    // lettura dal passato con Hermite (come il "nastro" di SCAR)
    double tape (int ch, double lag) const noexcept
    {
        lag = std::clamp (lag, 0.0, (double) (ringSize - 8));
        const double pos = (double) now - lag;
        const int64_t i0 = (int64_t) std::floor (pos);
        const double f = pos - (double) i0;
        const auto& b = ring[(size_t) ch];
        auto at = [&] (int64_t j) { return (double) b[(size_t) (j & mask)]; };
        if (lag < 2.0) return at (i0) + f * (at (i0 + 1) - at (i0));
        const double xm = at (i0 - 1), x0 = at (i0), x1 = at (i0 + 1), x2 = at (i0 + 2);
        const double c1 = 0.5 * (x1 - xm), c2 = xm - 2.5 * x0 + 2.0 * x1 - 0.5 * x2, c3 = 0.5 * (x2 - xm) + 1.5 * (x0 - x1);
        return ((c3 * f + c2) * f + c1) * f + x0;
    }

    void setResonator (double keyHz)
    {
        // nota della Key un'ottava sopra (la lamiera suona sopra il corpo del kick), modi alti che muoiono prima
        const double base = keyHz * 2.0;
        for (int ch = 0; ch < kMaxCh; ++ch)
            for (int m = 0; m < kModes; ++m)
            {
                const double f = std::min (base * modeRatio[m] * (ch == 0 ? 1.0 : 1.004), sr * 0.42);
                const double t60 = 0.32 / (1.0 + 0.7 * m);
                resG[ch][m] = Svf::gFor (sr, f);
                resK[ch][m] = std::max (6.9078 / (kPi * t60) / f, 0.0008);
            }
        resHpC = 1.0 - std::exp (-2.0 * kPi * 300.0 / sr);
        combDelay = std::clamp (sr / (keyHz * 2.0), 8.0, 4000.0);
        biteDcC = 1.0 - std::exp (-2.0 * kPi * 30.0 / sr);
        ratHpC = 1.0 - std::exp (-2.0 * kPi * 1200.0 / sr);
        ratLg = Svf::gFor (sr, 6000.0);
        gritC = 1.0 - std::exp (-2.0 * kPi * 900.0 / sr);
    }

    void snapshot (double inPk, double outPk) noexcept
    {
        if (snapPos < 0) return;
        snapAccIn = std::max (snapAccIn, inPk); snapAccOut = std::max (snapAccOut, outPk);
        if (++snapCount >= snapBin)
        {
            snapIn[(size_t) snapPos].store ((float) snapAccIn, std::memory_order_relaxed);
            snapOut[(size_t) snapPos].store ((float) snapAccOut, std::memory_order_relaxed);
            snapAccIn = snapAccOut = 0; snapCount = 0;
            if (++snapPos >= kSnapBins) { snapPos = -1; snapSeq.fetch_add (1, std::memory_order_release); }
        }
    }

    Params p;
    double sr = 48000.0;
    int nch = 2;
    std::array<std::vector<float>, kMaxCh> ring;
    int ringSize = 1;
    int64_t mask = 0, now = 0;
    std::array<Channel, kMaxCh> chs;
    double wet[kMaxCh] {};
    double resG[kMaxCh][kModes] {}, resK[kMaxCh][kModes] {}, resHpC = 0.04, gritC = 0.1;
    float lastKey = -1, lastSub = -1;
    double apMix = 0;
    double combDelay = 200, biteDcC = 0.004, ratHpC = 0.15, ratLg = 0.4, ratPh = 0, pkRest = 0, pkFull = 0;
    HitDetector det;
    int sinceHit = 1 << 30, pending = -1;
    double pendingMax = 0, hitRef = 0, env = 0;
    int64_t hits = 0;
    HitVar hitVar;
    Frag frag;
    bool fresh = true;
    double pkIn = 0, pkOut = 0;
    double rSm = 0, gainSm = 1, rmsIn = 0, rmsOut = 0, mixSm = 1, outSm = 1;
    uint32_t rng = 0x2545F491u;
    std::atomic<float> rustShown { 0.0f };
    int snapBin = 48, snapPos = -1, snapCount = 0;
    double snapAccIn = 0, snapAccOut = 0;
};
} // namespace rust
