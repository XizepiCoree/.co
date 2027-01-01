#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include "BinaryData.h"
#include "Synth.h"
#include "Sampler.h"

// Интерфейс (ui/index.html) рассчитывает волну кика и присылает её сюда,
// а процессор играет её по MIDI-нотам через микшер FL Studio.
struct Kick { juce::AudioBuffer<float> data; double rate = 44100.0; };

class Processor : public juce::AudioProcessor
{
public:
    Processor() : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)) {}

    void prepareToPlay(double sr, int) override { hostRate = sr; pos = -1.0; synth.prepare(sr); }
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& l) const override
    { return l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo(); }

    void processBlock(juce::AudioBuffer<float>& out, juce::MidiBuffer& midi) override
    {
        out.clear();
        const juce::SpinLock::ScopedLockType guard(lock);   // под замком только обмен указателей

        const float ui = uiTrigger.exchange(0.0f);
        if (ui > 0.0f) start(ui, 1.0f);

        const bool useSample = synthMode && sampler.active();
        const bool useSynth = synthMode && patch != nullptr && ! useSample;
        if (useSample != wasSample) { sampler.stop(); synth.stop(); pos = -1.0; wasSample = useSample; }
        if (useSynth != wasSynth) { synth.stop(); pos = -1.0; wasSynth = useSynth; }

        double bpm = 0.0;
        if (auto* head = getPlayHead())
            if (const auto position = head->getPosition())
                if (const auto hostBpm = position->getBpm()) bpm = *hostBpm;

        // ноты, сыгранные клавиатурой в самом окне плагина
        for (int i = 0; i < 128; ++i)
        {
            const int event = uiNotes[i].exchange(0);
            if (event == 0 || ! (useSynth || useSample)) continue;
            if (useSample) { if (event > 0) sampler.noteOn(i, .9f); else sampler.noteOff(i); }
            else if (event > 0) synth.noteOn(*patch, i, .9f); else synth.noteOff(*patch, i);
        }

        int from = 0;
        for (const auto m : midi)
        {
            const auto msg = m.getMessage();
            if (useSample)
            {
                sampler.render(out, from, m.samplePosition, hostRate);
                from = m.samplePosition;
                if (msg.isNoteOn()) { sampler.noteOn(msg.getNoteNumber(), msg.getFloatVelocity()); midiHit = true; }
                else if (msg.isNoteOff()) sampler.noteOff(msg.getNoteNumber());
                else if (msg.isAllNotesOff() || msg.isAllSoundOff()) sampler.stop();
            }
            else if (useSynth)
            {
                synth.render(*patch, out, from, m.samplePosition, bpm);
                from = m.samplePosition;
                if (msg.isNoteOn()) { synth.noteOn(*patch, msg.getNoteNumber(), msg.getFloatVelocity()); midiHit = true; }
                else if (msg.isNoteOff()) synth.noteOff(*patch, msg.getNoteNumber());
                else if (msg.isAllNotesOff() || msg.isAllSoundOff()) synth.stop();
            }
            else if (msg.isNoteOn())
            {
                render(out, from, m.samplePosition);
                from = m.samplePosition;
                start(std::pow(2.0f, (msg.getNoteNumber() - 60) / 12.0f), msg.getFloatVelocity());
                hitNote = msg.getNoteNumber();
                midiHit = true;
            }
        }
        if (useSample) sampler.render(out, from, out.getNumSamples(), hostRate);
        else if (useSynth) synth.render(*patch, out, from, out.getNumSamples(), bpm);
        else render(out, from, out.getNumSamples());
    }

    void setPatch(const juce::String& text)
    {
        const auto v = juce::JSON::parse(text);
        auto next = Patch::fromJson(text);
        {
            const juce::SpinLock::ScopedLockType guard(lock);
            if (next != nullptr) std::swap(patch, next);
            synthMode = (bool) v["synth"];
        }
        chooseSample(v["smp"].toString(), (bool) v["hold"]);
        patchText = text;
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

    static juce::File userFolder()
    {
        auto folder = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("zepis.co").getChildFile("User 1");
        folder.createDirectory();
        return folder;
    }

    void setGenerated(const juce::String& base64, double rate)   // голоса и эффекты из интерфейса
    {
        if (auto next = Sample::fromPcm(base64, rate))
        {
            genText = base64; genRate = rate;
            generated = std::move(next);
            if (currentSmp.startsWith("gen:")) { const juce::SpinLock::ScopedLockType guard(lock); sampler.set(generated); }
        }
    }

    void chooseSample(const juce::String& smp, bool hold)
    {
        const bool changed = smp != currentSmp || smp.startsWith("gen:");
        currentSmp = smp;
        std::shared_ptr<Sample> next;
        if (smp.startsWith("gen:")) next = generated;
        else if (smp.startsWith("file:") && changed) next = Sample::fromFile(userFolder().getChildFile(juce::File::createLegalFileName(smp.substring(5))));

        const juce::SpinLock::ScopedLockType guard(lock);
        sampler.hold = hold;
        if (changed || smp.isEmpty()) sampler.set(next);
    }

    void getStateInformation(juce::MemoryBlock& dest) override
    {
        juce::ValueTree state("zepisco");
        state.setProperty("kick", kickText, nullptr);
        state.setProperty("rate", kick != nullptr ? kick->rate : 44100.0, nullptr);
        state.setProperty("ui", uiState, nullptr);
        state.setProperty("patch", patchText, nullptr);
        state.setProperty("gen", genText, nullptr);
        state.setProperty("genRate", genRate, nullptr);
        juce::MemoryOutputStream stream(dest, false);
        state.writeToStream(stream);
    }

    void setStateInformation(const void* data, int size) override
    {
        const auto state = juce::ValueTree::readFromData(data, (size_t) size);
        if (! state.isValid()) return;
        uiState = state.getProperty("ui").toString();
        setKick(state.getProperty("kick").toString(), state.getProperty("rate"));
        setGenerated(state.getProperty("gen").toString(), state.getProperty("genRate"));
        setPatch(state.getProperty("patch").toString());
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
    std::atomic<int> hitNote { 60 };
    std::atomic<int> uiNotes[128] {};
    juce::String uiState;

private:
    void start(float ratio, float velocity)
    {
        oldPos = pos; oldStep = step; oldGain = gain; fade = 128;
        pos = 0.0; step = ratio; gain = 0.7f * velocity;
    }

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
            float mix = v;
            if (fade > 0)
            {
                const int o = (int) oldPos;
                if (oldPos >= 0.0 && o < len - 1) mix += src[o] * oldGain * (float) fade / 128.0f;
                oldPos += oldStep * kick->rate / hostRate;
                --fade;
            }
            out.setSample(0, i, mix);
            out.setSample(1, i, mix);
            pos += inc;
        }
    }

    std::unique_ptr<Kick> kick;
    Sampler sampler;
    std::shared_ptr<Sample> generated;
    juce::String currentSmp, genText;
    double genRate = 22050.0;
    bool wasSample = false;
    std::unique_ptr<Patch> patch;
    Synth synth;
    juce::String patchText;
    bool synthMode = false, wasSynth = false;
    juce::String kickText;
    juce::SpinLock lock;
    double hostRate = 44100.0, pos = -1.0, step = 1.0;
    float gain = 0.7f, oldGain = 0.0f;
    double oldPos = -1.0, oldStep = 1.0;
    int fade = 0;
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), proc(p), web(options())
    {
        addAndMakeVisible(web);
        setResizable(true, true);
        setResizeLimits(520, 420, 1600, 1300);
        setSize(860, 720);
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
            .withWinWebView2Options(B::Options::WinWebView2{}
                .withBackgroundColour(juce::Colour(0xff1b130d))
                .withUserDataFolder(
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
            .withEventListener("sample", [this](juce::var v) { proc.setGenerated(v["data"].toString(), v["rate"]); })
            .withEventListener("files", [this](juce::var) { sendFiles(); })
            .withEventListener("folder", [](juce::var) { Processor::userFolder().startAsProcess(); })
            .withEventListener("addfile", [this](juce::var) { addFiles(); })
            .withEventListener("patch", [this](juce::var v) { proc.setPatch(v["data"].toString()); })
            .withEventListener("note", [this](juce::var v)
            {
                const int n = juce::jlimit(0, 127, (int) v["note"]);
                proc.uiNotes[n] = (bool) v["on"] ? 1 : -1;
            })
            .withEventListener("size", [this](juce::var v) { setSize((int) v["w"], (int) v["h"]); })
            .withEventListener("trig", [this](juce::var v) { proc.uiTrigger = (float) v["ratio"]; })
            .withEventListener("save", [this](juce::var v) { proc.uiState = v["state"].toString(); })
            .withEventListener("ready", [this](juce::var)
            {
                auto* o = new juce::DynamicObject();
                o->setProperty("state", proc.uiState);
                web.emitEventIfBrowserIsVisible("restore", juce::var(o));
            });
    }

    void sendFiles()
    {
        juce::Array<juce::var> list;
        for (const auto& f : Processor::userFolder().findChildFiles(juce::File::findFiles, false, "*.wav;*.mp3;*.aif;*.aiff;*.flac;*.ogg"))
            list.add(f.getFileName());
        auto* o = new juce::DynamicObject();
        o->setProperty("list", list);
        web.emitEventIfBrowserIsVisible("files", juce::var(o));
    }

    void addFiles()
    {
        chooser = std::make_unique<juce::FileChooser>("Add sounds to User 1", juce::File(), "*.wav;*.mp3;*.aif;*.aiff;*.flac;*.ogg");
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                                 | juce::FileBrowserComponent::canSelectMultipleItems,
            [this](const juce::FileChooser& fc)
            {
                for (const auto& f : fc.getResults()) f.copyFileTo(Processor::userFolder().getChildFile(f.getFileName()));
                sendFiles();
            });
    }

    std::unique_ptr<juce::FileChooser> chooser;

    void timerCallback() override
    {
        if (proc.midiHit.exchange(false)) web.emitEventIfBrowserIsVisible("hit", juce::var(proc.hitNote.load()));
    }

    Processor& proc;
    juce::WebBrowserComponent web;
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
