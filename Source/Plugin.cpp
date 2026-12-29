#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include "BinaryData.h"

// Интерфейс (ui/index.html) рассчитывает волну кика и присылает её сюда,
// а процессор играет её по MIDI-нотам через микшер FL Studio.
struct Kick { juce::AudioBuffer<float> data; double rate = 44100.0; };

class Processor : public juce::AudioProcessor
{
public:
    Processor() : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)) {}

    void prepareToPlay(double sr, int) override { hostRate = sr; pos = -1.0; }
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& l) const override
    { return l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo(); }

    void processBlock(juce::AudioBuffer<float>& out, juce::MidiBuffer& midi) override
    {
        out.clear();
        const juce::SpinLock::ScopedTryLockType guard(lock);
        if (! guard.isLocked()) return;

        const float ui = uiTrigger.exchange(0.0f);
        if (ui > 0.0f) start(ui, 1.0f);

        int from = 0;
        for (const auto m : midi)
        {
            const auto msg = m.getMessage();
            if (! msg.isNoteOn()) continue;
            render(out, from, m.samplePosition);
            from = m.samplePosition;
            start(std::pow(2.0f, (msg.getNoteNumber() - 60) / 12.0f), msg.getFloatVelocity());
            midiHit = true;
        }
        render(out, from, out.getNumSamples());
    }

    void setKick(const juce::String& base64, double rate)
    {
        juce::MemoryOutputStream bytes;
        if (! juce::Base64::convertFromBase64(bytes, base64)) return;
        const int n = (int) (bytes.getDataSize() / 2);
        if (n < 1 || rate < 8000.0) return;

        auto next = std::make_unique<Kick>();
        next->rate = rate;
        next->data.setSize(1, n);
        const auto* in = static_cast<const char*>(bytes.getData());
        for (int i = 0; i < n; ++i)
            next->data.setSample(0, i, (juce::int16) juce::ByteOrder::littleEndianShort(in + i * 2) / 32768.0f);

        {
            const juce::SpinLock::ScopedLockType guard(lock);
            std::swap(kick, next);
        }
        kickText = base64;
    }

    void getStateInformation(juce::MemoryBlock& dest) override
    {
        juce::ValueTree state("zepisco");
        state.setProperty("kick", kickText, nullptr);
        state.setProperty("rate", kick != nullptr ? kick->rate : 44100.0, nullptr);
        state.setProperty("ui", uiState, nullptr);
        juce::MemoryOutputStream stream(dest, false);
        state.writeToStream(stream);
    }

    void setStateInformation(const void* data, int size) override
    {
        const auto state = juce::ValueTree::readFromData(data, (size_t) size);
        if (! state.isValid()) return;
        uiState = state.getProperty("ui").toString();
        setKick(state.getProperty("kick").toString(), state.getProperty("rate"));
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "zepis.co"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 2.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    std::atomic<float> uiTrigger { 0.0f };
    std::atomic<bool> midiHit { false };
    juce::String uiState;

private:
    void start(float ratio, float velocity) { pos = 0.0; step = ratio; gain = 0.7f * velocity; }

    void render(juce::AudioBuffer<float>& out, int from, int to)
    {
        if (kick == nullptr || pos < 0.0) return;
        const float* src = kick->data.getReadPointer(0);
        const int len = kick->data.getNumSamples();
        const double inc = step * kick->rate / hostRate;

        for (int i = from; i < to; ++i)
        {
            const int k = (int) pos;
            if (k >= len - 1) { pos = -1.0; return; }
            const float f = (float) (pos - k);
            const float v = (src[k] + (src[k + 1] - src[k]) * f) * gain;
            out.setSample(0, i, v);
            out.setSample(1, i, v);
            pos += inc;
        }
    }

    std::unique_ptr<Kick> kick;
    juce::String kickText;
    juce::SpinLock lock;
    double hostRate = 44100.0, pos = -1.0, step = 1.0;
    float gain = 0.7f;
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), proc(p), web(options())
    {
        addAndMakeVisible(web);
        setResizable(true, true);
        setResizeLimits(700, 500, 1900, 1300);
        setSize(1116, 820);
        web.goToURL(juce::WebBrowserComponent::getResourceProviderRoot());
        startTimerHz(30);
    }

    void resized() override { web.setBounds(getLocalBounds()); }

private:
    juce::WebBrowserComponent::Options options()
    {
        using B = juce::WebBrowserComponent;
        return B::Options{}
            .withBackend(B::Options::Backend::webview2)
            .withWinWebView2Options(B::Options::WinWebView2{}.withUserDataFolder(
                juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("zepisco")))
            .withNativeIntegrationEnabled()
            .withKeepPageLoadedWhenBrowserIsHidden()
            .withResourceProvider([](const juce::String& path) -> std::optional<B::Resource>
            {
                if (path != "/" && path != "/index.html") return std::nullopt;
                const auto* first = reinterpret_cast<const std::byte*>(BinaryData::index_html);
                return B::Resource { std::vector<std::byte>(first, first + BinaryData::index_htmlSize), "text/html" };
            })
            .withEventListener("kick", [this](juce::var v) { proc.setKick(v["data"].toString(), v["rate"]); })
            .withEventListener("trig", [this](juce::var v) { proc.uiTrigger = (float) v["ratio"]; })
            .withEventListener("save", [this](juce::var v) { proc.uiState = v["state"].toString(); })
            .withEventListener("ready", [this](juce::var)
            {
                auto* o = new juce::DynamicObject();
                o->setProperty("state", proc.uiState);
                web.emitEventIfBrowserIsVisible("restore", juce::var(o));
            });
    }

    void timerCallback() override
    {
        if (proc.midiHit.exchange(false)) web.emitEventIfBrowserIsVisible("hit", juce::var(1));
    }

    Processor& proc;
    juce::WebBrowserComponent web;
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
