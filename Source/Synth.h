#pragma once
#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>

// Синт: настройки и волны приходят из интерфейса в виде JSON.
struct Patch
{
    static constexpr int levels = 4, size = 2048;
    float table[3][levels][size] {};
    float l1=.8f,l2=0,l3=0,o1=0,o2=0,o3=-12,fine=7,uni=3,det=14,wide=.5f,sub=0,noise=0,
          cut=8000,q=1,type=0,sdrv=0,fenv=0,fatt=.01f,fdec=.3f,att=.005f,dec=.2f,sus=.7f,rel=.2f,
          pamt=0,ptime=.1f,vib=0,lrate=4,lcut=0,mode=0,rate=4,gate=.6f,octs=1,bpm=170,
          dtime=.3f,dfb=.3f,dmix=.12f,rsize=2,rmix=.15f,drive=0,chorus=.1f,vol=.8f,fm=0,fmr=2,drift=.15f,swing=0,wob=0;
    std::vector<int> seq, chord { 0, 3, 7, 12 };   // -1000 = пауза

    static std::unique_ptr<Patch> fromJson(const juce::String& text)
    {
        const auto v = juce::JSON::parse(text);
        const auto P = v["P"];
        if (! P.isObject()) return nullptr;
        auto p = std::make_unique<Patch>();
        #define READ(n) if (P.hasProperty(#n)) p->n = (float) (double) P[#n];
        READ(l1) READ(l2) READ(l3) READ(o1) READ(o2) READ(o3) READ(fine) READ(uni) READ(det) READ(wide) READ(sub) READ(noise)
        READ(cut) READ(q) READ(type) READ(sdrv) READ(fenv) READ(fatt) READ(fdec) READ(att) READ(dec) READ(sus) READ(rel)
        READ(pamt) READ(ptime) READ(vib) READ(lrate) READ(lcut) READ(mode) READ(rate) READ(gate) READ(octs) READ(bpm)
        READ(dtime) READ(dfb) READ(dmix) READ(rsize) READ(rmix) READ(drive) READ(chorus) READ(vol) READ(fm) READ(fmr) READ(drift) READ(swing) READ(wob)
        #undef READ
        if (auto* s = v["seq"].getArray()) for (auto& x : *s) p->seq.push_back(x.isVoid() ? -1000 : (int) x);
        if (auto* c = v["chord"].getArray()) { p->chord.clear(); for (auto& x : *c) p->chord.push_back((int) x); }
        for (int w = 0; w < 3; ++w)
        {
            auto* src = v["tables"][w].getArray();
            if (src != nullptr && src->size() > 1) p->build(w, *src);
        }
        return p;
    }

private:
    void build(int w, const juce::Array<juce::var>& src)   // сглаженные таблицы без алиасинга
    {
        const int n = src.size();
        const int harmonics[levels] { 47, 23, 11, 5 };
        float re[48] {}, im[48] {};
        for (int h = 1; h < 48; ++h)
            for (int i = 0; i < n; ++i)
            {
                const float a = juce::MathConstants<float>::twoPi * (float) (h * i) / (float) n;
                re[h] += (float) (double) src[i] * std::cos(a) * 2.0f / (float) n;
                im[h] += (float) (double) src[i] * std::sin(a) * 2.0f / (float) n;
            }
        float norm = 1.0f;
        for (int lv = 0; lv < levels; ++lv)
        {
            for (int i = 0; i < size; ++i)
            {
                float y = 0;
                for (int h = 1; h <= harmonics[lv]; ++h)
                {
                    const float a = juce::MathConstants<float>::twoPi * (float) (h * i) / (float) size;
                    y += re[h] * std::cos(a) + im[h] * std::sin(a);
                }
                table[w][lv][i] = y;
            }
            if (lv == 0) { float peak = 0; for (float y : table[w][0]) peak = juce::jmax(peak, std::abs(y)); norm = peak > 0 ? 1.0f / peak : 1.0f; }
            for (auto& y : table[w][lv]) y *= norm;
        }
    }
};

class Synth
{
public:
    void prepare(double sampleRate)
    {
        sr = sampleRate;
        delayLine.setSize(2, (int) (sr * 2.0) + 1); delayLine.clear();
        chorusLine.setSize(2, (int) (sr * 0.05) + 1); chorusLine.clear();
        reverb.setSampleRate(sr);
        buffer.setSize(2, 8192);
        stop();
    }

    void stop() { for (auto& v : voices) v.active = false; numHeld = 0; arpWait = 0; arpStep = 0; reverb.reset(); delayLine.clear(); }

    void noteOn(const Patch& p, int note, float velocity)
    {
        if (p.mode >= 0.5f)
        {
            if (numHeld == 0) { arpWait = 0; arpStep = 0; }
            noteOff(p, note);
            if (numHeld < 16) held[numHeld++] = note;
        }
        else start(p, note, velocity, -1);
    }

    void noteOff(const Patch&, int note)
    {
        int n = 0;
        for (int i = 0; i < numHeld; ++i) if (held[i] != note) held[n++] = held[i];
        numHeld = n;
        for (auto& v : voices) if (v.active && v.note == note && v.gateLeft < 0) v.released = true;
    }

    void render(const Patch& p, juce::AudioBuffer<float>& out, int from, int to, double hostBpm)
    {
        while (from < to)
        {
            int n = juce::jmin(32, to - from);
            if (p.mode >= 0.5f && numHeld > 0)
            {
                if (arpWait <= 0) arpNext(p, hostBpm);
                n = juce::jmin(n, juce::jmax(1, arpWait));
                arpWait -= n;
            }
            buffer.clear(0, 0, n); buffer.clear(1, 0, n);
            for (auto& v : voices) if (v.active) voice(p, v, n);
            effects(p, n);
            for (int c = 0; c < 2; ++c) out.addFrom(c, from, buffer, c, 0, n);
            from += n;
        }
    }

private:
    struct Voice
    {
        bool active = false, released = false;
        int note = 0, gateLeft = -1, age = 0;
        float velocity = 1, env = 0, releaseFrom = 0, cutMul = 1, time = 0, releaseTime = 0;
        double phase[3][7] {}, wobPhase = 0, subPhase = 0, modPhase = 0, lfoPhase = 0;
        float detune[3][7] {}, ic1[2] {}, ic2[2] {};
    };

    void start(const Patch& p, int note, float velocity, int gate)
    {
        Voice* v = &voices[0];
        for (auto& x : voices) { if (! x.active) { v = &x; break; } if (x.age < v->age) v = &x; }
        *v = Voice();
        v->active = true; v->note = note; v->velocity = velocity; v->gateLeft = gate; v->age = ++counter;
        v->cutMul = std::pow(2.0f, (random.nextFloat() - .5f) * p.drift * 2.0f);
        for (int w = 0; w < 3; ++w) for (int u = 0; u < 7; ++u)
        {
            v->phase[w][u] = u == 0 ? 0.0 : random.nextFloat();
            v->detune[w][u] = (random.nextFloat() - .5f) * p.drift * 30.0f;
        }
    }

    void arpNext(const Patch& p, double hostBpm)
    {
        const double bpm = hostBpm > 20.0 ? hostBpm : (double) p.bpm;
        const int len = juce::jmax(64, (int) (sr * 60.0 / bpm / juce::jmax(1, juce::roundToInt(p.rate))));
        const bool odd = (arpStep % 2) != 0;
        arpWait = len;
        int lowest = held[0];
        for (int i = 1; i < numHeld; ++i) lowest = juce::jmin(lowest, held[i]);
        const int mode = juce::roundToInt(p.mode);
        int note = -1000;
        if (mode == 5)
        {
            if (! p.seq.empty()) { const int s = p.seq[(size_t) arpStep % p.seq.size()]; if (s != -1000) note = lowest + s; }
        }
        else
        {
            int list[128]; int n = 0;
            int roots[16]; std::copy(held, held + numHeld, roots); std::sort(roots, roots + numHeld);
            for (int o = 0; o < juce::roundToInt(p.octs); ++o)
            {
                if (numHeld > 1) { for (int i = 0; i < numHeld && n < 64; ++i) list[n++] = roots[i] + o * 12; }
                else for (size_t i = 0; i < p.chord.size() && n < 64; ++i) list[n++] = roots[0] + p.chord[i] + o * 12;
            }
            if (mode == 2) std::reverse(list, list + n);
            if (mode == 3) for (int i = n - 2; i > 0 && n < 127; --i) list[n++] = list[i];
            if (n > 0) note = list[mode == 4 ? random.nextInt(n) : arpStep % n];
        }
        const int gate = (int) (len * (p.gate + (odd ? p.swing * .5f : 0.0f)));
        if (note != -1000) start(p, note, .8f + random.nextFloat() * .2f, juce::jmax(32, gate));
        if (p.swing > 0) arpWait += (int) ((odd ? -1 : 1) * len * p.swing * .5f);
        ++arpStep;
    }

    void voice(const Patch& p, Voice& v, int n)
    {
        const float dt = (float) (1.0 / sr), pi = juce::MathConstants<float>::pi;
        // огибающая громкости в начале и конце блока
        const float e0 = v.env;
        v.time += n * dt;
        if (v.gateLeft >= 0) { v.gateLeft -= n; if (v.gateLeft <= 0) { v.gateLeft = 0; v.released = true; } }
        if (v.released)
        {
            if (v.releaseTime == 0) v.releaseFrom = v.env;
            v.releaseTime += n * dt;
            v.env = v.releaseFrom * juce::jmax(0.0f, 1.0f - v.releaseTime / juce::jmax(.01f, p.rel));
        }
        else if (v.time < p.att) v.env = v.time / p.att;
        else v.env = 1.0f - (1.0f - p.sus) * juce::jmin(1.0f, (v.time - p.att) / juce::jmax(.01f, p.dec));

        const float lfo = std::sin(2 * pi * (float) v.lfoPhase);
        v.lfoPhase += p.lrate * n * dt; v.lfoPhase -= std::floor(v.lfoPhase);
        const float bend = -p.pamt * juce::jmax(0.0f, 1.0f - v.time / juce::jmax(.01f, p.ptime));   // полутоны
        v.wobPhase += (.25 + .4 * (v.age % 7) / 7.0) * n * dt; v.wobPhase -= std::floor(v.wobPhase);
        const float vib = lfo * p.vib * 2.0f + p.wob * .25f * std::sin(2 * pi * (float) v.wobPhase);

        const float fe = v.time < p.fatt ? v.time / p.fatt : juce::jmax(0.0f, 1.0f - (v.time - p.fatt) / juce::jmax(.02f, p.fdec));
        const float base = juce::jlimit(100.0f, 16000.0f, p.cut * v.cutMul);
        const float top = juce::jmin(18000.0f, base * (1 + p.fenv * 8));
        const float cutoff = juce::jlimit(30.0f, (float) sr * .45f, (base + (top - base) * fe) * std::pow(2.0f, lfo * p.lcut * 2.5f));
        const float g = std::tan(pi * cutoff / (float) sr), k = 1.0f / std::pow(10.0f, p.q / 20.0f);
        const float a1 = 1 / (1 + g * (g + k)), a2 = g * a1, a3 = g * a2;
        const int type = juce::roundToInt(p.type);

        const int uni = juce::jlimit(1, 7, juce::roundToInt(p.uni));
        const float level[3] { p.l1, p.l2, p.l3 }, semi[3] { p.o1, p.o2, p.o3 };
        float inc[3][7], gl[3][7], gr[3][7];
        int mip[3][7];
        for (int w = 0; w < 3; ++w) for (int u = 0; u < uni; ++u)
        {
            const float x = uni > 1 ? (float) u / (uni - 1) * 2 - 1 : 0.0f;
            const float midi = v.note + std::round(semi[w]) + bend + vib + (x * p.det + (w - 1) * p.fine + v.detune[w][u]) / 100.0f;
            const float hz = 440.0f * std::pow(2.0f, (midi - 69) / 12.0f);
            inc[w][u] = hz * dt;
            const float room = (float) sr * .48f / hz;
            mip[w][u] = room >= 47 ? 0 : room >= 23 ? 1 : room >= 11 ? 2 : 3;
            const float pan = (x * p.wide + 1) * pi / 4;
            gl[w][u] = std::cos(pan) * level[w] / std::sqrt((float) uni);
            gr[w][u] = std::sin(pan) * level[w] / std::sqrt((float) uni);
        }
        const float noteHz = 440.0f * std::pow(2.0f, (v.note + bend + vib - 69) / 12.0f);
        const float fmDepth = noteHz * p.fm * (.4f + 4.6f * std::exp(-4.0f * v.time / (p.dec + .05f)));
        const float drive = 1 + p.sdrv * 25, peak = .16f * v.velocity;

        auto* left = buffer.getWritePointer(0);
        auto* right = buffer.getWritePointer(1);
        for (int i = 0; i < n; ++i)
        {
            float l = 0, r = 0;
            const float mod = p.fm > 0 ? std::sin(2 * pi * (float) v.modPhase) * fmDepth * dt : 0.0f;
            v.modPhase += noteHz * p.fmr * dt; v.modPhase -= std::floor(v.modPhase);
            for (int w = 0; w < 3; ++w)
            {
                if (level[w] <= 0) continue;
                for (int u = 0; u < uni; ++u)
                {
                    auto& ph = v.phase[w][u];
                    const float pos = (float) ph * Patch::size;
                    const int a = (int) pos & (Patch::size - 1);
                    const float* t = p.table[w][mip[w][u]];
                    const float s = t[a] + (t[(a + 1) & (Patch::size - 1)] - t[a]) * (pos - std::floor(pos));
                    l += s * gl[w][u]; r += s * gr[w][u];
                    ph += inc[w][u] + mod; ph -= std::floor(ph);
                }
            }
            const float extra = std::sin(2 * pi * (float) v.subPhase) * p.sub * .7f + (random.nextFloat() * 2 - 1) * p.noise * .35f;
            v.subPhase += noteHz * .5f * dt; v.subPhase -= std::floor(v.subPhase);
            float in[2] { l + extra, r + extra };
            const float env = (e0 + (v.env - e0) * (float) i / n) * peak;
            for (int c = 0; c < 2; ++c)
            {
                if (p.sdrv > 0) in[c] = std::tanh(in[c] * drive);
                const float v3 = in[c] - v.ic2[c];
                const float v1 = a1 * v.ic1[c] + a2 * v3;
                const float v2 = v.ic2[c] + a2 * v.ic1[c] + a3 * v3;
                v.ic1[c] = 2 * v1 - v.ic1[c]; v.ic2[c] = 2 * v2 - v.ic2[c];
                in[c] = type == 0 ? v2 : type == 1 ? v1 : in[c] - k * v1 - v2;
            }
            left[i] += in[0] * env; right[i] += in[1] * env;
        }
        if (v.released && v.env <= 0) v.active = false;
    }

    void effects(const Patch& p, int n)
    {
        const float k = 1 + p.drive * 20, norm = 1.0f / std::tanh(k);
        const int dl = delayLine.getNumSamples(), cl = chorusLine.getNumSamples();
        const int delay = juce::jlimit(1, dl - 1, (int) (p.dtime * sr));
        for (int i = 0; i < n; ++i)
        {
            const float tap = (float) ((.022 + .004 * std::sin(chorusPhase)) * sr);
            chorusPhase += juce::MathConstants<double>::twoPi * .8 / sr;
            if (chorusPhase > juce::MathConstants<double>::twoPi) chorusPhase -= juce::MathConstants<double>::twoPi;
            for (int c = 0; c < 2; ++c)
            {
                float x = buffer.getSample(c, i);
                if (p.drive > 0) x = std::tanh(x * k) * norm;
                chorusLine.setSample(c, chorusPos, x);
                x += chorusLine.getSample(c, (chorusPos - (int) tap + cl) % cl) * p.chorus;
                const float echo = delayLine.getSample(c, (delayPos - delay + dl) % dl);
                delayLine.setSample(c, delayPos, x + echo * p.dfb);
                buffer.setSample(c, i, x + echo * p.dmix);
            }
            chorusPos = (chorusPos + 1) % cl;
            delayPos = (delayPos + 1) % dl;
        }
        juce::Reverb::Parameters rp;
        rp.roomSize = juce::jlimit(0.0f, 1.0f, .3f + p.rsize / 9.0f);
        rp.wetLevel = p.rmix * .6f; rp.dryLevel = .5f; rp.damping = .4f; rp.width = 1;
        reverb.setParameters(rp);
        reverb.processStereo(buffer.getWritePointer(0), buffer.getWritePointer(1), n);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < n; ++i)
                buffer.setSample(c, i, std::tanh(buffer.getSample(c, i) * p.vol));
    }

    Voice voices[16];
    juce::AudioBuffer<float> buffer, delayLine, chorusLine;
    juce::Reverb reverb;
    juce::Random random;
    double sr = 44100.0, chorusPhase = 0;
    int delayPos = 0, chorusPos = 0, held[16] {}, numHeld = 0, arpWait = 0, arpStep = 0, counter = 0;
};
