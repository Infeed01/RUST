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
constexpr int kRoomTypes = 5;

struct Params
{
    std::array<bool, kMods>  on  { true, true, true, false, false, false, false };
    std::array<float, kMods> amt { 1, 1, 1, 1, 1, 1, 1 };
    // ordine dei moduli nella catena (una permutazione di 0..6). Classic = Ox, Hollow, Fold, Bite, Corrosion, Rattle, Crumble
    std::array<int, kMods>   order { Oxidation, Hollow, Fold, Bite, Corrosion, Rattle, Crumble };
    float  track      = 0.6f;     // 0..1: le parti intonate (lastra, tubo) seguono la caduta di pitch del kick
    float  spread     = 0.3f;     // 0..1: metallo deformato, risonanze doppie leggermente scordate (anche in stereo)
    float  punch      = 0.0f;     // 0..1: quanto attacco del kick resta pulito (prima della ruggine)
    float  room       = 0.0f;
    int    roomType   = 0;        // 0 Metal, 1 Tank, 2 Pipe, 3 Container, 4 Warehouse
    float  roomWidth  = 1.0f;     // 0 = Room mono, 1 = normale, 2 = larghissima
    float  roomPitch  = 0.0f;     // semitoni (-12..+12): accorda le risonanze della stanza (linee più corte = più acuta)     // 0..1: piccola stanza di metallo sulla parte arrugginita (il sub resta asciutto)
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
        roomSize = 1; while (roomSize < (int) (0.0671 * 1.35 * 2.0 * sr) + 16) roomSize <<= 1;   // ×2: Room pitch fino a -12
        roomMask = roomSize - 1;
        for (auto& r : roomL) r.assign ((size_t) roomSize, 0.0f);
        // coefficienti fissi che dipendono dal sample rate (stesso suono a 44.1, 48, 96, 192 kHz)
        cTrack = 1.0 - std::exp (-2.0 * kPi * 220.0 / sr);
        smRatio = std::exp (-1.0 / (sr * 0.004));
        cRoomHp = 1.0 - std::exp (-2.0 * kPi * 200.0 / sr);
        for (int t = 0; t < kRoomTypes; ++t) cRoomLpT[t] = 1.0 - std::exp (-2.0 * kPi * kRoom[t].lpHz / sr);
        cCombLp = 1.0 - std::exp (-2.0 * kPi * 4570.0 / sr);
        smRoom = std::exp (-1.0 / (sr * 0.03));
        smPitch = std::exp (-1.0 / (sr * 0.06)); smW = std::exp (-1.0 / (sr * 0.03));
        decHeld = std::exp (-1.0 / (sr * 0.03));
        lowDec = std::exp (-1.0 / (sr * 0.05));
        cGate = 1.0 - std::exp (-2.0 * kPi * 700.0 / sr);
        pAtk = 1.0 - std::exp (-1.0 / (sr * 0.0005)); pRel = 1.0 - std::exp (-1.0 / (sr * 0.002));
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
        sinceTrig = 1 << 30; sinceKick = 1 << 30; kickCheck = 0; pt = PitchTrack {}; ratioSm = 1; coefCount = 0; lastSpread = -1; lastTrackMult = -1;
        for (auto& ch : chs) ch.combW = 0;
        for (auto& rm : roomL) std::fill (rm.begin(), rm.end(), 0.0f);
        roomW = 0; for (auto& d : roomLp) d = 0; for (int i = 0; i < 2; ++i) roomHpL[i] = roomHpR[i] = 0;
        roomAmtSm = 0; pWsm = 0; lastRoomType = -1; roomPitchSm = std::exp2 (-(double) p.roomPitch / 12.0); roomWidth = p.roomWidth; prevPeakRatio = heldRatio = hitPeakRatio = 1;
    }

    void setParams (const Params& np)
    {
        p = np;
        p.rust = std::clamp (p.rust, 0.0f, 1.0f);
        p.age = std::clamp (p.age, 0.0f, 1.0f);
        p.bpm = std::clamp (p.bpm, 30.0f, 400.0f);
        p.ageBars = std::clamp (p.ageBars, 1, 256);
        p.track = std::clamp (p.track, 0.0f, 1.0f); p.spread = std::clamp (p.spread, 0.0f, 1.0f);
        p.punch = std::clamp (p.punch, 0.0f, 1.0f); p.room = std::clamp (p.room, 0.0f, 1.0f);
        p.roomType = std::clamp (p.roomType, 0, kRoomTypes - 1);
        p.roomWidth = std::clamp (p.roomWidth, 0.0f, 2.0f); p.roomPitch = std::clamp (p.roomPitch, -12.0f, 12.0f);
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
            if (sinceTrig < (1 << 30)) ++sinceTrig;
            const bool trig = det.process (mono / c, peak);
            if (trig) sinceTrig = 0;
            if (trig && pending < 0) { pending = confirmS; pendingMax = 0; }
            trackPitch (mono / c);
            if (pending >= 0)
            {
                pendingMax = std::max (pendingMax, det.lastFull);
                if (pending-- == 0)
                {
                    pending = -1;
                    if (pendingMax >= 0.3 * hitRef) { hitRef = std::max (hitRef, pendingMax); onHit(); }
                    else { det.since = det.refractory + 1; sinceTrig = 1 << 30; }   // non era un kick: Punch si rilascia
                }
            }
            hitRef *= hitRefDecay;
            const double guard = smoothstep (0.6 * punchS, punchS, (double) sinceHit);


            if (--coefCount <= 0) { coefCount = 16; updateTuned(); }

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
                        const double rd = s_.combRead (combNow[ch]);
                        s_.combLp += cCombLp * (rd - s_.combLp);
                        // due allpass nel giro: le armoniche si stirano (tubo di metallo rigido, non una corda)
                        const double a1 = s_.disp1.run (s_.combLp, dispA), a2 = s_.disp2.run (a1, dispA);
                        const double v = s + holFb * a2;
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
                        {
                            // il gemello scordato gira sempre, così aprire Spread non fa scalini
                            double sum2 = 0;
                            for (int m = 0; m < kModes; ++m)
                            {
                                s_.modes2[(size_t) m].run (ex, resG2[ch][m], resK2[ch][m]);
                                sum2 += modeGain[m] * s_.modes2[(size_t) m].bp * resK2[ch][m];
                            }
                            const double sw = std::min (1.0, 5.0 * (double) p.spread);
                            sum = sum * (1.0 - 0.4 * sw) + sum2 * 0.6 * sw;
                        }
                        s += s_.resSat.run (sum * 140.0) * (0.06 + 0.1 * co) * o;
                    }
                }
                else { ring[(size_t) ch][(size_t) (now & mask)] = (float) s; s_.combWrite (s); }
                wet[ch] = s;
            }
            pkRest = std::max (restPk, pkRest * pkRel);

            // ---- ROOM: una piccola stanza di metallo sulla parte arrugginita (sotto i 200 Hz niente: il sub resta asciutto)
            if (active && p.room > 0.001f)
            {
                if (! roomWasOn) { for (auto& rm : roomL) std::fill (rm.begin(), rm.end(), 0.0f); for (auto& d : roomLp) d = 0; for (int i = 0; i < 2; ++i) roomHpL[i] = roomHpR[i] = 0; roomAmtSm = 0; roomWasOn = true; }
                const double amtT = p.room * (0.35 + 0.65 * smoothstep (0.1, 0.8, r));
                roomWidth = (double) p.roomWidth + smW * (roomWidth - (double) p.roomWidth);
                roomAmtSm = amtT + smRoom * (roomAmtSm - amtT);
                const double amt = roomAmtSm;
                double inL = wet[0], inR = c > 1 ? wet[1] : wet[0];
                for (int i = 0; i < 2; ++i) { roomHpL[i] += cRoomHp * (inL - roomHpL[i]); inL -= roomHpL[i]; roomHpR[i] += cRoomHp * (inR - roomHpR[i]); inR -= roomHpR[i]; }
                double oL = 0, oR = 0;
                const auto& rt = kRoom[p.roomType];
                if (p.roomType != lastRoomType) { lastRoomType = p.roomType; cRoomLp = cRoomLpT[p.roomType]; }
                // Room pitch: le linee si allungano/accorciano con una scivolata di 60 ms (niente scatti, un piccolo glide)
                const double pScale = std::exp2 (-(double) p.roomPitch / 12.0);
                roomPitchSm = pScale + smPitch * (roomPitchSm - pScale);
                roomRun (inL * 0.35, inR * 0.35, (rt.size0 + rt.sizeR * r) * roomPitchSm, rt.t0 + rt.tR * r, rt.ms, oL, oR);
                // Room width: allarga o stringe solo la stanza (mid/side), il kick resta dov'è
                const double wd = roomWidth + 0.0;
                { const double mR = 0.5 * (oL + oR), sR = 0.5 * (oL - oR) * wd; oL = mR + sR; oR = mR - sR; }
                const double gOut = 1.6 * rt.gain;
                if (c > 1) { wet[0] += amt * gOut * oL; wet[1] += amt * gOut * oR; }
                else wet[0] += amt * 0.5 * gOut * (oL + oR);
            }
            else roomWasOn = false;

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
            double pT = 0;
            if (p.punch > 0.0f && sinceTrig < (1 << 30))
            {
                const double P = (0.008 + 0.022 * p.punch) * sr;
                pT = p.punch * (1.0 - smoothstep (0.55 * P, P, (double) sinceTrig));
            }
            // entra in 0,5 ms, esce in 2 ms: niente scalini
            pWsm += (pT > pWsm ? pAtk : pRel) * (pT - pWsm);
            if (pWsm < 1.0e-6) pWsm = 0;
            const double pW = pWsm;
            for (int ch = 0; ch < c; ++ch)
            {
                double fin = x[ch];
                if (apMix > 0)
                {
                    const double dryAp = subOn ? sub[ch] + hi[ch] : x[ch];
                    double w = softCeil (wet[ch] * gainSm, std::max (0.02, pkIn * 1.12), 0.75);   // la ruggine non supera i suoi picchi
                    if (pW > 0) w += pW * ((subOn ? hi[ch] : x[ch]) - w);                   // Punch: l'attacco resta pulito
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
    double pitchRatio() const noexcept { return ratioSm; }      // per i test: di quanto lastra e tubo stanno sopra la Key
    double kickRestHz() const noexcept { return pt.fSet; }      // per i test: la nota a riposo del kick
    int64_t totalHits() const noexcept { return hits; }
    std::array<std::atomic<float>, kSnapBins> snapIn {}, snapOut {};   // l'ultimo colpo completo: ingresso e uscita
    std::atomic<int> snapSeq { 0 };

private:
    // lastra/campana arrugginita: parziali come una campana vera (inarmoniche), con il "hum" e il "nominal" in tonalità
    static constexpr int kModes = 9;
    static constexpr double modeRatio[kModes] = { 0.5, 1.0, 1.183, 1.506, 2.0, 2.514, 2.662, 3.011, 4.166 };
    static constexpr double modeGain[kModes]  = { 0.55, 1.0, 0.62, 0.45, 0.7, 0.32, 0.26, 0.22, 0.14 };
    static constexpr double modeT60[kModes]   = { 0.55, 0.42, 0.30, 0.26, 0.24, 0.16, 0.14, 0.11, 0.08 };

    struct Channel
    {
        TanhAA oxSat, coSat, resSat;
        ClipAA coClip;
        Svf oxLp;
        std::array<Svf, kModes> modes, modes2;
        struct Ap1 { double z = 0; double run (double x, double a) noexcept { const double y = a * x + z; z = x - a * y; return y; } } disp1, disp2;
        double gritLp = 0, nzLp = 0, resHp = 0;
        double holeLeft = 0, holeLen = 1, holeDepth = 0;
        int holdCount = 0;
        double held = 0;
        // Sub Lock
        Biquad sub1, sub2, hp1, hp2;
        // Hollow: linea del pettine
        std::array<float, 4096> comb {};
        uint32_t combW = 0;
        double combLp = 0;
        double combRead (double d) const noexcept
        {
            const double pos = (double) combW - d;
            const int64_t i0 = (int64_t) std::floor (pos);
            const double f = pos - i0;
            const float a = comb[(size_t) (i0 & 4095)], b = comb[(size_t) ((i0 + 1) & 4095)];
            return a + f * (b - a);
        }
        void combWrite (double v) noexcept { comb[(size_t) (combW & 4095u)] = (float) v; ++combW; }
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
        // lastra e tubo: partono dal picco di pitch del kick precedente (la misura vera arriva dopo un paio di periodi)
        // partono subito; nei prossimi 8 ms si controlla che il colpo abbia davvero basso (kick), altrimenti si annulla
        kickCheck = (int) (0.010 * sr);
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

    // segue la frequenza del kick (passaggi per lo zero della parte bassa): serve a far scendere lastra e tubo insieme al kick
    void trackPitch (double x) noexcept
    {
        pt.lp1 += cTrack * (x - pt.lp1); pt.lp2 += cTrack * (pt.lp1 - pt.lp2);
        const double y = pt.lp2, th = 0.02 * std::max (env, 0.05);
        pt.sinceCross += 1.0;
        const int sg = y > th ? 1 : (y < -th ? -1 : pt.sign);
        if (sg > 0 && pt.sign < 0)
        {
            const double f = sr / std::max (1.0, pt.sinceCross);
            pt.sinceCross = 0;
            const bool firstAfterTrig = pt.crossSinceTrig++ == 0;   // il primo periodo dopo un colpo è a cavallo dell'attacco: non vale
            if (f > 25.0 && f < 500.0 && ! firstAfterTrig)
            {
                pt.fInst = pt.fInst <= 0 ? f : pt.fInst + 0.6 * (f - pt.fInst);
                // la nota "a riposo" del kick: la frequenza stabile più bassa. Scende solo dopo 3 letture che vanno d'accordo, risale piano
                pt.agree = std::abs (f - pt.cand) < 0.06 * pt.cand ? pt.agree + 1 : 0;
                pt.cand = f;
                if (pt.fSet <= 0) { if (pt.agree >= 2) pt.fSet = f; }
                else if (f < pt.fSet) { if (pt.agree >= 2) pt.fSet += 0.3 * (f - pt.fSet); }
                else pt.fSet += 0.004 * (f - pt.fSet);
            }
        }
        if (pt.sinceCross > 0.06 * sr) pt.fInst = 0;   // niente onda bassa: niente pitch
        // per riconoscere un kick da un hat: quanta energia sotto i 700 Hz (un hat non ne ha)
        pt.g1 += cGate * (x - pt.g1); pt.g2 += cGate * (pt.g1 - pt.g2);
        pt.lowEnv = std::max (std::abs (pt.g2), pt.lowEnv * lowDec);
        if (sinceKick < (1 << 30)) ++sinceKick;
        pt.sign = sg;
        const int since = std::min (sinceHit, sinceTrig);
        double meas = 1.0;
        if (pt.fInst > 0 && pt.fSet > 0 && since < (int) (0.45 * sr)) meas = std::clamp (pt.fInst / pt.fSet, 1.0, 3.0);
        if (sinceTrig == 0) { pt.crossSinceTrig = 0; pt.lowAtTrig = pt.lowEnv; }
        if (kickCheck > 0)
        {
            // il metallo sale man mano che sale il basso del colpo: un kick lo porta subito in alto, un hat non lo muove
            // quanto del colpo nuovo sta sotto i 700 Hz: kick tanto, hat poco
            const double frac = (pt.lowEnv - pt.lowAtTrig) / std::max (env, 1.0e-4);
            const double g = std::clamp ((frac - 0.25) / 0.25, 0.0, 1.0);
            heldRatio = std::max (heldRatio, 1.0 + (prevPeakRatio - 1.0) * g);
            if (g >= 1.0 && pt.lowEnv > 0.3 * std::max (env, 1.0e-4))
            {   // è un kick: il suo picco di pitch servirà al prossimo
                kickCheck = 0;
                if (hitPeakRatio > 1.0) prevPeakRatio = hitPeakRatio;
                hitPeakRatio = 1.0; sinceKick = 0;
            }
            else --kickCheck;
        }
        // all'attacco la misura arriva tardi: parte dal picco del kick precedente (solo kick confermati, vedi onHit) e scende
        if (sinceKick < (int) (0.06 * sr)) hitPeakRatio = std::max (hitPeakRatio, meas);
        heldRatio = 1.0 + decHeld * (heldRatio - 1.0);
        const double target = std::max (meas, heldRatio);
        ratioSm = target + smRatio * (ratioSm - target);
    }

    // coefficienti di lastra e tubo: Key × caduta di pitch (Track) × scordatura (Spread)
    void updateTuned() noexcept
    {
        const double mult = std::pow (ratioSm, (double) p.track);
        spreadOn = p.spread > 0.001f;
        if (std::abs (mult - lastTrackMult) < 1.0e-4 && std::abs ((double) p.spread - lastSpread) < 1.0e-6) return;
        lastTrackMult = mult; lastSpread = p.spread;
        const double cents = 28.0 * p.spread;
        for (int ch = 0; ch < kMaxCh; ++ch)
        {
            // in mono il set principale resta intonato; in stereo L e R si scordano in direzioni opposte
            const double side = nch == 1 ? 0.0 : (ch == 0 ? 1.0 : -1.0), side2 = nch == 1 ? 1.0 : side;
            const double d1 = std::pow (2.0, side * cents * 0.25 / 1200.0), d2 = std::pow (2.0, -side2 * cents / 1200.0);
            for (int m = 0; m < kModes; ++m)
            {
                const double f = std::min (plateBase * modeRatio[m] * mult * d1, sr * 0.42);
                const double f2 = std::min (plateBase * modeRatio[m] * mult * d2 * (1.0 + 0.0021 * m), sr * 0.42);
                resG[ch][m] = Svf::gFor (sr, f);   resK[ch][m] = std::max (6.9078 / (kPi * modeT60[m]) / f, 0.0008);
                resG2[ch][m] = Svf::gFor (sr, f2); resK2[ch][m] = std::max (6.9078 / (kPi * modeT60[m] * 0.85) / f2, 0.0008);
            }
            // tubo: il giro deve durare un periodo della nota; tolgo il ritardo di fase dei due allpass e del passa basso
            const double fp = std::min (pipeBase * mult * std::pow (2.0, side * cents * 0.5 / 1200.0), sr * 0.2);
            combNow[ch] = std::clamp (sr / fp - loopPhaseDelay (fp), 8.0, 4000.0);
        }
    }
    // ritardo di fase (campioni) di due allpass del primo ordine + il passa basso a un polo del giro, alla frequenza f
    double loopPhaseDelay (double f) const noexcept
    {
        const double w = 2.0 * kPi * f / sr;
        const double phiAp = std::atan2 (-(1.0 - dispA * dispA) * std::sin (w), 2.0 * dispA + (1.0 + dispA * dispA) * std::cos (w));
        const double b = 1.0 - cCombLp;
        const double phiLp = -std::atan2 (b * std::sin (w), 1.0 - b * std::cos (w));
        return -(2.0 * phiAp + phiLp) / w;
    }

    // Room: 4 linee con matrice di Hadamard, smorzamento nel giro; ritorna il bagnato stereo
    void roomRun (double inL, double inR, double size, double t60, const double* baseMs, double& oL, double& oR) noexcept
    {
        double rd[kRoomLines];
        for (int l = 0; l < kRoomLines; ++l)
        {
            const double d = std::clamp (baseMs[l] * 0.001 * sr * size, 4.0, (double) (roomSize - 4));
            const double pos = (double) roomW - d; const int64_t i0 = (int64_t) std::floor (pos); const double f = pos - (double) i0;
            const auto& b = roomL[(size_t) l];
            const float a0 = b[(size_t) (i0 & roomMask)], a1 = b[(size_t) ((i0 + 1) & roomMask)];
            const double v = a0 + f * (a1 - a0);
            const double g = std::exp (-6.9078 * d / (sr * t60));
            roomLp[l] += cRoomLp * (v - roomLp[l]);            // metallo: brillante ma senza fruscio
            rd[l] = (0.7 * roomLp[l] + 0.3 * v) * g;
        }
        const double h0 = 0.5 * (rd[0] + rd[1] + rd[2] + rd[3]), h1 = 0.5 * (rd[0] - rd[1] + rd[2] - rd[3]);
        const double h2 = 0.5 * (rd[0] + rd[1] - rd[2] - rd[3]), h3 = 0.5 * (rd[0] - rd[1] - rd[2] + rd[3]);
        const double fb[kRoomLines] = { h0 + inL, h1 + inR, h2 + inL, h3 - inR };
        for (int l = 0; l < kRoomLines; ++l) roomL[(size_t) l][(size_t) (roomW & (uint32_t) roomMask)] = (float) std::clamp (fb[l], -4.0, 4.0);
        ++roomW;
        oL = rd[0] + rd[2] * 0.7 - rd[1] * 0.3; oR = rd[1] + rd[3] * 0.7 - rd[2] * 0.3;
    }

    void setResonator (double keyHz)
    {
        // nota della Key un'ottava sopra (la lamiera suona sopra il corpo del kick), modi alti che muoiono prima
        plateBase = keyHz * 2.0;
        pipeBase = keyHz * 2.0;   // tubo: un'ottava sopra la Key
        resHpC = 1.0 - std::exp (-2.0 * kPi * 300.0 / sr);
        lastTrackMult = -1;   // ricalcola subito i coefficienti
        updateTuned();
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
    double pipeBase = 349.2, combNow[kMaxCh] { 200, 200 }, plateBase = 349.2, dispA = -0.62;
    double resG2[kMaxCh][kModes] {}, resK2[kMaxCh][kModes] {};
    bool spreadOn = false;
    int sinceTrig = 1 << 30, coefCount = 0;
    double ratioSm = 1, lastSpread = -1, lastTrackMult = -1;
    struct PitchTrack { double lp1 = 0, lp2 = 0, lastCross = -1, sinceCross = 0, fInst = 0, fSet = 0, cand = 1, lowEnv = 0, lowAtTrig = 0, g1 = 0, g2 = 0; int sign = 0, agree = 0, crossSinceTrig = 0; };
    int sinceKick = 1 << 30, kickCheck = 0; double lowDec = 0.999, cGate = 0.09;
    PitchTrack pt;
    // Room: FDN a 4 linee (Hadamard), corta e brillante, solo sulla banda che arrugginisce
    static constexpr int kRoomLines = 4;
    // i tipi di stanza: ritardi delle 4 linee (ms), dimensione e coda che crescono con Rust, smorzamento, guadagno per pareggiare il volume
    struct RoomType { double ms[kRoomLines]; double size0, sizeR, t0, tR, lpHz, gain; };
    static constexpr RoomType kRoom[kRoomTypes] = {
        { {  7.3, 11.1, 13.7, 17.9 }, 0.7, 0.6, 0.25, 0.65, 6100.0, 1.0 },    // Metal: corta, brillante, un po' sbattuta
        { { 23.1, 29.7, 37.3, 43.9 }, 1.0, 0.3, 1.00, 1.60, 2400.0, 1.06 },    // Tank: cisterna d'acciaio, cupa e lunga
        { {  3.1,  3.3,  6.2,  9.4 }, 0.9, 0.3, 0.40, 0.80, 8000.0, 0.72 },    // Pipe: tubo stretto, eco metallica che fischia
        { {  2.3,  3.7,  4.9,  6.1 }, 0.8, 0.4, 0.15, 0.35, 9000.0, 0.75 },    // Container: piccolo, sbattuto, clangy
        { { 31.7, 41.3, 53.9, 67.1 }, 0.9, 0.4, 1.20, 1.80, 4500.0, 1.0 } };  // Warehouse: capannone, ampio
    double cRoomLpT[kRoomTypes] {};
    int lastRoomType = -1;
    double roomPitchSm = 1.0, roomWidth = 1.0, smPitch = 0.999, smW = 0.999;
    std::array<std::vector<float>, kRoomLines> roomL;
    int roomSize = 4096, roomMask = 4095;
    bool roomWasOn = false;
    uint32_t roomW = 0; double roomLp[kRoomLines] {}, roomHpL[2] {}, roomHpR[2] {}, roomAmtSm = 0, pWsm = 0;
    double cTrack = 0.03, smRatio = 0.99, cRoomHp = 0.03, cRoomLp = 0.55, cCombLp = 0.45, smRoom = 0.999, prevPeakRatio = 1, heldRatio = 1, hitPeakRatio = 1, decHeld = 0.999, pAtk = 0.04, pRel = 0.01;
    double biteDcC = 0.004, ratHpC = 0.15, ratLg = 0.4, ratPh = 0, pkRest = 0, pkFull = 0;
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
