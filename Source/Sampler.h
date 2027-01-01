#pragma once
#include <juce_audio_formats/juce_audio_formats.h>

// Проигрывает файлы из User 1 и звуки, созданные интерфейсом. C5 (60) = исходная высота.
struct Sample
{
    juce::AudioBuffer<float> data;
    double rate = 44100.0;

    static std::shared_ptr<Sample> fromPcm(const juce::String& base64, double rate)
    {
        juce::MemoryOutputStream bytes;
        if (base64.isEmpty() || rate < 8000.0 || ! juce::Base64::convertFromBase64(bytes, base64)) return {};
        const int n = (int) (bytes.getDataSize() / 2);
        if (n < 2) return {};
        auto s = std::make_shared<Sample>();
        s->rate = rate;
        s->data.setSize(1, n);
        const auto* in = static_cast<const char*>(bytes.getData());
        for (int i = 0; i < n; ++i)
            s->data.setSample(0, i, (juce::int16) juce::ByteOrder::littleEndianShort(in + i * 2) / 32768.0f);
        return s;
    }

    static std::shared_ptr<Sample> fromFile(const juce::File& file)
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
        if (reader == nullptr || reader->lengthInSamples < 2 || reader->sampleRate <= 0) return {};
        const int n = (int) juce::jmin(reader->lengthInSamples, (juce::int64) (reader->sampleRate * 60.0));
        auto s = std::make_shared<Sample>();
        s->rate = reader->sampleRate;
        s->data.setSize((int) juce::jmin(2u, reader->numChannels), n);
        reader->read(&s->data, 0, n, 0, true, true);
        return s;
    }
};

class Sampler
{
public:
    bool hold = false;   // true: звук обрывается при отпускании ноты

    bool active() const { return sample != nullptr; }
    void set(std::shared_ptr<Sample> next) { stop(); old = std::move(sample); sample = std::move(next); }
    void stop() { for (auto& v : voices) v.on = false; }

    void noteOn(int note, float velocity)
    {
        Voice* v = &voices[0];
        for (auto& x : voices) { if (! x.on) { v = &x; break; } if (x.age < v->age) v = &x; }
        *v = { true, false, note, 0.0, std::pow(2.0, (note - 60) / 12.0), .8f * velocity, 1.0f, ++counter };
    }

    void noteOff(int note)
    {
        if (hold) for (auto& v : voices) if (v.on && v.note == note) v.released = true;
    }

    void render(juce::AudioBuffer<float>& out, int from, int to, double hostRate)
    {
        if (sample == nullptr) return;
        const int len = sample->data.getNumSamples(), channels = sample->data.getNumChannels();
        const float fall = (float) (1.0 / (0.03 * hostRate));
        for (auto& v : voices)
        {
            const double inc = v.step * sample->rate / hostRate;
            for (int i = from; v.on && i < to; ++i)
            {
                const int k = (int) v.pos;
                if (k >= len - 1 || v.env <= 0) { v.on = false; break; }
                const float f = (float) (v.pos - k);
                for (int c = 0; c < 2; ++c)
                {
                    const float* src = sample->data.getReadPointer(juce::jmin(c, channels - 1));
                    out.addSample(c, i, (src[k] + (src[k + 1] - src[k]) * f) * v.gain * v.env);
                }
                v.pos += inc;
                if (v.released) v.env -= fall;
            }
        }
    }

private:
    struct Voice { bool on = false, released = false; int note = 0; double pos = 0, step = 1; float gain = 0, env = 1; int age = 0; };
    Voice voices[16];
    std::shared_ptr<Sample> sample, old;   // old держит прошлый звук, чтобы он не удалялся в аудиопотоке
    int counter = 0;
};
