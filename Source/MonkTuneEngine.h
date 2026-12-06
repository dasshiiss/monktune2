// MonkTuneEngine.h  --  low-latency, hard-tune capable pitch correction
// Header-only, no JUCE dependency, C++17.  One instance per audio channel.
//
// Pipeline
//   1. PitchTracker : NSDF (McLeod style) on a 4x decimated copy, refined at the
//                     full sample rate, with octave-jump protection, voicing
//                     hysteresis and a wide range (70 Hz .. 1.4 kHz) so high notes
//                     are not mis-detected.
//   2. Quantizer    : nearest allowed scale note with hysteresis (no note flicker),
//                     "retune speed" as a low-pass on the pitch ERROR (0 ms = hard tune).
//   3. Shifter      : pitch-synchronous overlap-add (time-domain, formants stay put).
//                     Grains are placed at FRACTIONAL sample positions, so the output
//                     period is exact even at 1 kHz (integer placement is a common
//                     cause of "messy" high notes).
//   Unvoiced sounds (s, t, breath) pass straight through, delayed by the same latency.
//
// Latency is constant = 2.9 periods of the lowest pitch you configure with
// setMinPitch() (e.g. 150 Hz @48k -> ~19 ms, 300 Hz -> ~9 ms).  Call
// getLatencySamples() after prepare()/setMinPitch() and report it to the host.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace monktune {

constexpr double kPi = 3.14159265358979323846;

// --------------------------------------------------------------------------------------
struct Biquad {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void lowpass(double fs, double fc, double q) {
        double w = 2 * kPi * fc / fs, c = std::cos(w), s = std::sin(w), al = s / (2 * q);
        double a0 = 1 + al;
        b0 = float((1 - c) / 2 / a0); b1 = float((1 - c) / a0); b2 = b0;
        a1 = float(-2 * c / a0);      a2 = float((1 - al) / a0);
    }
    float tick(float x) {
        float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void reset() { z1 = z2 = 0; }
};

// --------------------------------------------------------------------------------------
class PitchTracker {
public:
    static constexpr int kHistBits = 14;                 // full-rate history
    static constexpr int kHistSize = 1 << kHistBits;
    static constexpr int kHistMask = kHistSize - 1;

    void prepare(double sampleRate, double fMin = 70.0, double fMax = 1400.0) {
        fs = sampleRate;
        dec = std::max(1, int(std::lround(fs / 12000.0)));
        fd = fs / dec;
        fMinHz = fMin; fMaxHz = fMax;
        lagMinD = std::max(3, int(std::floor(fd / fMax)));
        lagMaxD = int(std::ceil(fd / fMin));
        W = 2 * lagMaxD + 8;
        hopD = std::max(16, int(std::lround(fd * 0.0045)));   // ~4.5 ms
        nsdf.assign(lagMaxD + 3, 0.f); cands.reserve(256); tmp.reserve(64);
        frame.assign(W, 0.f);
        dbuf.assign(2048, 0.f);
        hist.assign(kHistSize, 0.f);
        lp1.lowpass(fs, 0.40 * fd, 0.5412); lp2.lowpass(fs, 0.40 * fd, 1.3066);  // 4th-order Butterworth
        reset();
    }
    void reset() {
        lp1.reset(); lp2.reset();
        std::fill(dbuf.begin(), dbuf.end(), 0.f); std::fill(hist.begin(), hist.end(), 0.f);
        wp = 0; dp = 0; decCount = 0; hopCount = 0; dcZ = 0;
        period_ = 0; clarity_ = 0; voiced_ = false; havePrev = false; prevLagD = 0;
        pendingLag = 0; pendingCount = 0; hang = 0; updated_ = false;
    }

    // call once per input sample; returns true when a new estimate became available
    bool push(float x) {
        hist[wp & kHistMask] = x; ++wp;
        float y = lp2.tick(lp1.tick(x));
        if (++decCount < dec) return false;
        decCount = 0;
        // DC block on decimated stream
        float d = y - dcZ; dcZ += 0.01f * d;
        dbuf[dp & 2047] = d; ++dp;
        if (++hopCount < hopD) return false;
        hopCount = 0;
        analyse();
        return true;
    }

    bool  voiced() const { return voiced_; }
    float period() const { return period_; }      // full-rate samples (fractional)
    float clarity() const { return clarity_; }

private:
    struct Cand { int lag; float val; float frac; };

    void analyse() {
        // --- frame
        double e = 0;
        for (int i = 0; i < W; ++i) { frame[i] = dbuf[(dp - W + i) & 2047]; }
        for (int i = 0; i < W; ++i) e += double(frame[i]) * frame[i];
        float rms = float(std::sqrt(e / W));
        if (rms < 3e-4f) { setUnvoiced(); return; }                  // ~ -70 dBFS gate

        // --- NSDF
        const int maxLag = lagMaxD + 2;
        // m(tau) incremental
        double m = 2 * e;  // tau = 0
        for (int tau = 0; tau <= maxLag; ++tau) {
            if (tau > 0) m -= double(frame[tau - 1]) * frame[tau - 1] + double(frame[W - tau]) * frame[W - tau];
            double r = 0;
            const int n = W - tau;
            const float* a = frame.data(); const float* b = frame.data() + tau;
            for (int j = 0; j < n; ++j) r += a[j] * b[j];
            nsdf[tau] = m > 1e-12 ? float(2 * r / m) : 0.f;
        }
        // --- candidates: highest peak of every positive lobe
        cands.clear();
        int tau = 1;
        while (tau < maxLag && nsdf[tau] > 0) ++tau;                  // skip first lobe (around 0)
        while (tau < maxLag) {
            while (tau < maxLag && nsdf[tau] <= 0) ++tau;
            int best = -1; float bv = 0;
            while (tau < maxLag && nsdf[tau] > 0) { if (nsdf[tau] > bv) { bv = nsdf[tau]; best = tau; } ++tau; }
            if (best >= lagMinD && best <= lagMaxD && best > 0 && best < maxLag) {
                float a = nsdf[best - 1], b = nsdf[best], c = nsdf[best + 1];
                float den = a - 2 * b + c, fr = 0;
                if (den < -1e-9f) fr = 0.5f * (a - c) / den;
                fr = std::clamp(fr, -0.5f, 0.5f);
                cands.push_back({best, b - 0.25f * (a - c) * fr, fr});
            }
        }
        if (cands.empty()) { setUnvoiced(); return; }
        float P = 0; for (auto& c : cands) P = std::max(P, c.val);
        if (P < 0.45f) { setUnvoiced(); return; }

        // --- first candidate that is close to the best one (MPM rule)
        const Cand* chosen = nullptr;
        for (auto& c : cands) if (c.val >= 0.88f * P) { chosen = &c; break; }
        float lagD = chosen->lag + chosen->frac;

        // --- octave / jump protection
        if (havePrev) {
            float ratio = lagD / prevLagD;
            if (ratio < 0.84f || ratio > 1.19f) {
                const Cand* near = nullptr;
                for (auto& c : cands)
                    if (c.lag >= prevLagD * 0.86f && c.lag <= prevLagD * 1.16f && c.val >= 0.55f * P)
                        if (!near || c.val > near->val) near = &c;
                if (near) {
                    // a plausible candidate near the old pitch exists -> treat the jump as an
                    // octave error unless the new pitch persists for a few frames
                    if (pendingCount > 0 && std::fabs(lagD / pendingLag - 1.f) < 0.04f) ++pendingCount;
                    else { pendingLag = lagD; pendingCount = 1; }
                    if (pendingCount < 4) { chosen = near; lagD = near->lag + near->frac; }
                    else pendingCount = 0;
                } else pendingCount = 0;
            } else pendingCount = 0;
        }

        // --- refine at full rate
        float Lf = lagD * dec;
        int Li = int(std::lround(Lf));
        int Wf = std::min(int(3 * Li), kHistSize / 2 - 64);
        int lo = std::max(2, Li - dec - 2), hi = Li + dec + 2;
        float bestV = -2; int bestL = Li;
        tmp.assign(hi - lo + 3, 0.f);
        for (int L = lo - 1; L <= hi + 1; ++L) {
            double r = 0, mm = 0;
            const int64_t base = wp - Wf;       // start of window in absolute index
            for (int j = 0; j < Wf - L; ++j) {
                float a = hist[(base + j) & kHistMask], b = hist[(base + j + L) & kHistMask];
                r += a * b; mm += a * a + b * b;
            }
            tmp[L - (lo - 1)] = mm > 1e-12 ? float(2 * r / mm) : 0.f;
        }
        for (int L = lo; L <= hi; ++L) { float v = tmp[L - (lo - 1)]; if (v > bestV) { bestV = v; bestL = L; } }
        float a = tmp[bestL - 1 - (lo - 1)], b = tmp[bestL - (lo - 1)], c = tmp[bestL + 1 - (lo - 1)];
        float den = a - 2 * b + c, fr = 0;
        if (den < -1e-9f) fr = std::clamp(0.5f * (a - c) / den, -0.5f, 0.5f);
        float T = bestL + fr;
        float clar = std::max(bestV, 0.f);
        clar = std::min(1.f, 0.5f * (clar + std::min(P, 1.f)));       // blend coarse & fine evidence

        // --- voicing decision with hysteresis
        bool v;
        if (voiced_) v = clar >= 0.50f; else v = clar >= 0.66f;
        if (v) {
            hang = 3;
            period_ = T; clarity_ = clar; voiced_ = true; havePrev = true;
            prevLagD = T / dec;
        } else if (hang > 0) {                // keep last pitch for a couple of frames
            --hang; clarity_ = clar;
        } else setUnvoiced();
        updated_ = true;
    }
    void setUnvoiced() { voiced_ = false; clarity_ = 0; havePrev = false; pendingCount = 0; hang = 0; }

    double fs = 48000, fd = 12000, fMinHz = 70, fMaxHz = 1400;
    int dec = 4, lagMinD = 8, lagMaxD = 172, W = 360, hopD = 54;
    Biquad lp1, lp2;
    float dcZ = 0;
    std::vector<float> dbuf, hist, frame, nsdf;
    std::vector<Cand> cands; std::vector<float> tmp;
    int64_t wp = 0, dp = 0; int decCount = 0, hopCount = 0;
    float period_ = 0, clarity_ = 0; bool voiced_ = false, havePrev = false, updated_ = false;
    float prevLagD = 0, pendingLag = 0; int pendingCount = 0, hang = 0;
};

// --------------------------------------------------------------------------------------
struct Params {
    float retuneMs        = 10.f;    // 0 = instant "hard tune"; ~10-20 natural-but-tight; 100+ gentle
    float amount          = 1.f;     // 0..1 depth
    float hysteresisCents = 30.f;    // how far past the halfway point before the next note is chosen
    uint16_t scaleMask    = 0x0FFF;  // bit i = pitch class i (0 = C) allowed; 0x0FFF = chromatic
    float refA            = 440.f;
    bool  bypass          = false;
};

class Engine {
public:
    static constexpr int kBufBits = 14;
    static constexpr int kBufSize = 1 << kBufBits, kBufMask = kBufSize - 1;
    static constexpr int kMaxMarks = 32;

    void prepare(double sampleRate, float minPitchHz = 150.f) {
        fs = sampleRate;
        setMinPitch(minPitchHz);
        in.assign(kBufSize, 0.f); acc.assign(kBufSize, 0.f); ws.assign(kBufSize, 0.f);
        tracker.prepare(fs, 70.0, 1400.0);
        ref.reserve(4096); sc.reserve(4096);
        reset();
    }
    // lowest pitch that must be handled with full quality; sets latency
    void setMinPitch(float hz) { minPitch = std::clamp(hz, 70.f, 600.f); D = int(std::lround(2.9 * fs / minPitch)); }
    int  getLatencySamples() const { return D; }
    void setParams(const Params& p) { prm = p; }
    struct Dbg { float inMidi; int target; float corr; bool voiced; bool marks; float v; float Tloc; };
    Dbg dbg() const { return {inMidi, target, corr, tracker.voiced(), markActive, v, Tloc}; }

    void reset() {
        std::fill(in.begin(), in.end(), 0.f); std::fill(acc.begin(), acc.end(), 0.f); std::fill(ws.begin(), ws.end(), 0.f);
        tracker.reset();
        n = 0; nMarks = 0; markActive = false; v = 0; haveTarget = false; corr = 0; med[0] = med[1] = med[2] = 0; medFill = 0;
        unvoicedRun = 1 << 20; epoch = 0; lastEpoch = 0; Tloc = 0; nominalIn = 0;
    }

    float process(float x) {
        // ---- input
        in[n & kBufMask] = x; ++n;
        const int64_t h = n - 1;                          // host time of this sample
        bool upd = tracker.push(x);
        if (upd) onTracker();
        if (markActive) { generateMarks(); runGrains(h); }

        // ---- output
        const int idx = int(h & kBufMask);
        float wet = acc[idx], w = ws[idx];
        acc[idx] = 0; ws[idx] = 0;
        float dry = in[(h - D) & kBufMask];
        if (h - D < 0) dry = 0;
        float target = (markActive && tracker.voiced() && !prm.bypass && prm.amount > 0.001f) ? 1.f : 0.f;
        v += (target - v) * rateV;
        float c = std::min(1.f, w * 2.f);                  // coverage of the wet path
        float k = v * c;
        float wetS = w > 1e-4f ? wet / w : 0.f;
        return k * wetS + (1.f - k) * dry;
    }

private:
    // ------------------------------------------------ tracker -> quantizer
    static float hzToMidi(float f, float refA) { return 69.f + 12.f * std::log2(f / refA); }

    void onTracker() {
        if (tracker.voiced()) {
            unvoicedRun = 0;
            Tloc = tracker.period();
            float midi = hzToMidi(float(fs) / Tloc, prm.refA);
            med[0] = med[1]; med[1] = med[2]; med[2] = midi; medFill = std::min(medFill + 1, 3);
            inMidi = medFill < 3 ? midi : std::max(std::min(med[0], med[1]), std::min(std::max(med[0], med[1]), med[2]));
            if (!markActive) startMarks();
            pickTarget();
        } else {
            unvoicedRun++;
            if (unvoicedRun > 8) { markActive = false; haveTarget = false; medFill = 0; }
        }
    }
    bool allowed(int note) const { return (prm.scaleMask >> (((note % 12) + 12) % 12)) & 1; }
    void pickTarget() {
        if (prm.scaleMask == 0) prm.scaleMask = 0x0FFF;
        int r = int(std::lround(inMidi));
        int nearest = r; float bd = 1e9f;
        for (int d = -7; d <= 7; ++d) { int nt = r + d; if (!allowed(nt)) continue;
            float dd = std::fabs(inMidi - nt); if (dd < bd) { bd = dd; nearest = nt; } }
        if (!haveTarget) { target = nearest; haveTarget = true; return; }
        float dc = std::fabs(inMidi - target);
        if (nearest != target && dc - bd > 2.f * prm.hysteresisCents / 100.f) target = nearest;
    }

    // ------------------------------------------------ marks (pitch epochs)
    inline float at(int64_t i) const { return in[i & kBufMask]; }
    inline float interp(double pos) const {
        int64_t i = int64_t(std::floor(pos)); float f = float(pos - double(i));
        float y0 = at(i - 1), y1 = at(i), y2 = at(i + 1), y3 = at(i + 2);
        return y1 + 0.5f * f * (y2 - y0 + f * (2.f * y0 - 5.f * y1 + 4.f * y2 - y3 + f * (3.f * (y1 - y2) + y3 - y0)));
    }
    void startMarks() {
        nMarks = 0; markActive = true; haveRef = false;
        const int64_t last = n - 1;
        // first mark: strongest positive peak of the low-passed signal in a window ~3 periods back
        int64_t a = last - int64_t(3.6 * Tloc), b = last - int64_t(2.6 * Tloc);
        float bv = -1e9f; int64_t bi = a;
        for (int64_t i = a; i <= b; ++i) {
            float s = 0.25f * at(i - 1) + 0.5f * at(i) + 0.25f * at(i + 1);
            if (s > bv) { bv = s; bi = i; }
        }
        pushMark(double(bi));
        epoch = 0; epochValid = false;
        corrInit = true;
    }
    void pushMark(double m) {
        if (nMarks == kMaxMarks) { std::memmove(marks, marks + 1, sizeof(double) * (kMaxMarks - 1)); --nMarks; }
        marks[nMarks++] = m;
        // reference segment for the next correlation search
        halfSeg = std::max(3, int(0.30 * Tloc)); segLen = 2 * halfSeg + 1;
        ref.resize(segLen); double e = 0;
        for (int k = -halfSeg; k <= halfSeg; ++k) { ref[k + halfSeg] = interp(m + k); e += ref[k + halfSeg] * ref[k + halfSeg]; }
        refEnergy = e; haveRef = true;
    }
    void generateMarks() {
        for (;;) {
            if (Tloc <= 1.f) return;
            double nominal = marks[nMarks - 1] + Tloc;
            int sw = std::max(2, int(0.18 * Tloc));
            int hs = halfSeg;
            int64_t center = int64_t(std::llround(nominal));
            if (center + sw + hs + 3 > n - 1) return;                     // not enough look-ahead yet
            if (!haveRef || refEnergy < 1e-12) { pushMark(nominal); continue; }
            sc.assign(2 * sw + 3, -2.f);
            int bestD = 0; float bestS = -2;
            for (int d = -sw - 1; d <= sw + 1; ++d) {
                int64_t c = center + d; double r = 0, e = 0;
                for (int k = -hs; k <= hs; ++k) { float s = at(c + k); r += ref[k + hs] * s; e += s * s; }
                float sco = e > 1e-12 ? float(r / std::sqrt(e * refEnergy)) : 0.f;
                sc[d + sw + 1] = sco;
                if (std::abs(d) <= sw) { float adj = sco - 0.03f * std::abs(d) / sw; if (adj > bestS) { bestS = adj; bestD = d; } }
            }
            float a = sc[bestD - 1 + sw + 1], b = sc[bestD + sw + 1], c2 = sc[bestD + 1 + sw + 1];
            float den = a - 2 * b + c2, fr = 0;
            if (den < -1e-9f) fr = std::clamp(0.5f * (a - c2) / den, -0.5f, 0.5f);
            double m = double(center + bestD) + fr;
            if (m <= marks[nMarks - 1] + 0.5 * Tloc) m = nominal;         // safety
            pushMark(m);
        }
    }

    // ------------------------------------------------ grains
    float currentPeriodOut(double dt) {
        float e = inMidi - float(target);
        float alpha = prm.retuneMs <= 0.01f ? 1.f : 1.f - std::exp(-float(dt / fs * 1000.0) / prm.retuneMs);
        if (corrInit) { corr = prm.retuneMs <= 20.f ? e : 0.f; corrInit = false; }
        else corr += alpha * (e - corr);
        corr = std::clamp(corr, -12.f, 12.f);
        float out = inMidi - std::clamp(prm.amount, 0.f, 1.f) * corr;
        float f = prm.refA * std::exp2((out - 69.f) / 12.f);
        return float(fs / f);
    }
    int pickMark(double a) const {
        // marks usable as grain centres: need neighbours on both sides
        int jmax = nMarks - 2, best = -1; double bd = 1e18;
        for (int j = jmax; j >= 1; --j) {
            double d = std::fabs(marks[j] - a);
            if (d < bd) { bd = d; best = j; } else if (marks[j] < a) break;
        }
        return best;
    }
    void runGrains(int64_t h) {
        if (nMarks < 3) return;
        for (int guard = 0; guard < 8; ++guard) {
            if (!epochValid) {
                // first epoch: aligned to the mark time-line, but never earlier than we can still output
                double s0 = marks[nMarks - 2] + D;
                epoch = std::max(s0, double(h) + 1.0 + Tloc);
                epochValid = true; lastEpoch = epoch - Tloc;
            }
            double a = epoch - D;
            int j = pickMark(a);
            if (j < 1) return;
            double PL = marks[j] - marks[j - 1], PR = marks[j + 1] - marks[j];
            if (epoch - PL > double(h) + 1.0) return;                         // not due yet
            double Tout = currentPeriodOut(epoch - lastEpoch);
            placeGrain(epoch, marks[j], PL, PR, h);
            lastEpoch = epoch;
            epoch += Tout;
        }
    }
    void placeGrain(double s, double m, double PL, double PR, int64_t h) {
        int64_t i0 = int64_t(std::ceil(s - PL)), i1 = int64_t(std::floor(s + PR));
        if (i0 < h) i0 = h;
        for (int64_t i = i0; i <= i1; ++i) {
            double t = double(i) - s;
            float w = t < 0 ? 0.5f * (1.f + std::cos(float(kPi * t / PL))) : 0.5f * (1.f + std::cos(float(kPi * t / PR)));
            float xs = interp(m + t);
            acc[i & kBufMask] += w * xs; ws[i & kBufMask] += w;
        }
    }

    // ------------------------------------------------ state
    double fs = 48000; float minPitch = 150; int D = 0;
    Params prm;
    PitchTracker tracker;
    std::vector<float> in, acc, ws;
    int64_t n = 0;
    float v = 0; const float rateV = 1.f / 96.f;
    // quantizer
    float med[3] = {0, 0, 0}; int medFill = 0; float inMidi = 69; int target = 69; bool haveTarget = false;
    float corr = 0; bool corrInit = true; int unvoicedRun = 0;
    // marks
    double marks[kMaxMarks]; int nMarks = 0; bool markActive = false;
    std::vector<float> ref, sc; double refEnergy = 0; int halfSeg = 8, segLen = 17; bool haveRef = false;
    float Tloc = 0; double nominalIn = 0;
    double epoch = 0, lastEpoch = 0; bool epochValid = false;
};

} // namespace monktune
