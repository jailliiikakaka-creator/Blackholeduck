#include <juce_audio_utils/juce_audio_utils.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

// CORE-BEGIN (plain C++, no JUCE)
struct Line
{
    std::vector<float> b;
    int w = 0;
    void init (int n) { b.assign ((size_t) std::max (n, 8), 0.0f); w = 0; }
    void push (float x) { b[(size_t) w] = x; if (++w >= (int) b.size()) w = 0; }

    // cubic (Hermite) read: keeps the highs alive over hundreds of passes
    float read (float d) const
    {
        const int n = (int) b.size();
        float p = (float) w - d;
        while (p < 0.0f) p += (float) n;
        const int i = (int) p;
        const float f = p - (float) i;
        const float y0 = b[(size_t) ((i - 1 + n) % n)], y1 = b[(size_t) (i % n)];
        const float y2 = b[(size_t) ((i + 1) % n)],     y3 = b[(size_t) ((i + 2) % n)];
        const float c1 = 0.5f * (y2 - y0);
        const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * f + c2) * f + c1) * f + y1;
    }

    float allpass (float x)
    {
        const float d = b[(size_t) w];
        const float v = x + 0.62f * d;
        push (v);
        return d - 0.62f * v;
    }
};

struct Params { float decay, damping, predelay, wet, duck, thresh, release, depth, rate; };

struct ReverbCore
{
    Line pre, ap[4], line[8];
    float sr = 48000, base[8] = {}, damp[8] = {}, hp[2][2] = {}, lp[2] = {};
    float env = 0, duckNow = 1, wetNow = 0, preNow = 0, phase = 0;
    int hold = 0;
    float gDecay = 0.995f, gDamp = 0.1f, preTo = 0, wetTo = 0, duckTo = 1, th = 0;
    float att = 0, fall = 0, rel = 0, hpA = 0, lpA = 0, depth = 0, step = 0, level = 0.1f;

    void prepare (float rate)
    {
        sr = rate;
        const int len[8] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
        const int apLen[4] = { 142, 107, 379, 277 };
        for (int i = 0; i < 8; ++i)
        {
            base[i] = (float) len[i] * sr / 48000.0f;
            line[i].init ((int) (base[i] + 12.0f * sr / 48000.0f) + 8);
            damp[i] = 0;
        }
        for (int i = 0; i < 4; ++i) ap[i].init ((int) ((float) apLen[i] * sr / 48000.0f));
        pre.init ((int) (0.1f * sr) + 16);
        for (int c = 0; c < 2; ++c) hp[c][0] = hp[c][1] = lp[c] = 0;
        env = 0; duckNow = 1; wetNow = 0; preNow = 0; phase = 0; hold = 0;
    }

    void set (const Params& p)
    {
        auto db = [] (float v) { return std::pow (10.0f, v / 20.0f); };
        auto coef = [this] (float s) { return std::exp (-1.0f / (s * sr)); };
        gDecay = p.decay;
        gDamp = 0.25f * p.damping;
        preTo = p.predelay * 0.001f * sr;
        wetTo = db (p.wet); duckTo = db (p.duck); th = db (p.thresh);
        att = coef (0.008f); fall = coef (0.02f); rel = coef (p.release * 0.001f);
        hpA = 1.0f - std::exp (-6.2831853f * 180.0f / sr);
        lpA = 1.0f - std::exp (-6.2831853f * 7000.0f / sr);
        depth = p.depth * sr / 48000.0f;
        step = 6.2831853f * p.rate / sr;
        level = 2.0f * std::sqrt (std::max (0.0f, 1.0f - gDecay * gDecay));
    }

    void process (float inL, float inR, float& outL, float& outR)
    {
        const float peak = std::max (std::abs (inL), std::abs (inR));
        env = peak + (peak > env ? att : fall) * (env - peak);
        if (env > th) hold = (int) (0.18f * sr);
        else if (hold > 0) --hold;
        const float target = hold > 0 ? duckTo : 1.0f;
        duckNow = target + (target < duckNow ? att : rel) * (duckNow - target);
        wetNow += 0.001f * (wetTo - wetNow);
        preNow += 0.001f * (preTo - preNow);

        pre.push (0.5f * (inL + inR));
        float x = pre.read (preNow + 3.0f);
        for (auto& a : ap) x = a.allpass (x);

        float v[8], l = 0, r = 0;
        for (int i = 0; i < 8; ++i)
        {
            const float y = line[i].read (base[i] + depth * std::sin (phase + 0.785398f * (float) i));
            damp[i] = y + gDamp * (damp[i] - y);
            l += (i & 1) ? -damp[i] : damp[i];
            r += (i & 2) ? -damp[i] : damp[i];
            v[i] = damp[i] * gDecay;
        }
        for (int s = 1; s < 8; s *= 2)
            for (int i = 0; i < 8; i += s * 2)
                for (int j = i; j < i + s; ++j)
                {
                    const float a = v[j], c = v[j + s];
                    v[j] = a + c;
                    v[j + s] = a - c;
                }
        const float n = 0.35355339f;
        for (int i = 0; i < 8; ++i) line[i].push ((v[i] + x) * n);
        phase += step;
        if (phase >= 6.2831853f) phase -= 6.2831853f;

        float wet[2] = { l * level, r * level };
        for (int c = 0; c < 2; ++c)
        {
            for (int k = 0; k < 2; ++k) // 2-stage low cut keeps the voice clear
            {
                hp[c][k] += hpA * (wet[c] - hp[c][k]);
                wet[c] -= hp[c][k];
            }
            lp[c] += lpA * (wet[c] - lp[c]);
            wet[c] = lp[c] * wetNow * duckNow;
        }
        outL = limit (inL + wet[0]);
        outR = limit (inR + wet[1]);
    }

    static float limit (float x)
    {
        const float m = std::abs (x);
        return m <= 0.9f ? x : std::copysign (0.9f + 0.1f * std::tanh ((m - 0.9f) * 10.0f), x);
    }
};
// CORE-END

struct HoleLook : juce::LookAndFeel_V4
{
    HoleLook()
    {
        setColour (juce::Slider::textBoxTextColourId, juce::Colour (0xffe9e4ff));
        setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    }

    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos,
                           float a0, float a1, juce::Slider&) override
    {
        const auto area = juce::Rectangle<int> (x, y, w, h).toFloat().reduced (6.0f);
        const float r = std::min (area.getWidth(), area.getHeight()) * 0.5f;
        const auto c = area.getCentre();
        const float angle = a0 + pos * (a1 - a0);

        g.setGradientFill (juce::ColourGradient (juce::Colour (0xff2a2145), c.x, c.y - r,
                                                 juce::Colour (0xff07060d), c.x, c.y + r, false));
        g.fillEllipse (c.x - r * 0.8f, c.y - r * 0.8f, r * 1.6f, r * 1.6f);

        juce::Path track, value;
        track.addCentredArc (c.x, c.y, r, r, 0.0f, a0, a1, true);
        value.addCentredArc (c.x, c.y, r, r, 0.0f, a0, angle, true);
        g.setColour (juce::Colour (0xff2c2740));
        g.strokePath (track, juce::PathStrokeType (3.0f));
        g.setColour (juce::Colour (0x55b26bff));
        g.strokePath (value, juce::PathStrokeType (8.0f));
        g.setGradientFill (juce::ColourGradient (juce::Colour (0xff5fd8ff), c.x - r, c.y,
                                                 juce::Colour (0xffff8a3d), c.x + r, c.y, false));
        g.strokePath (value, juce::PathStrokeType (3.5f));

        const auto dot = c.getPointOnCircumference (r * 0.58f, angle);
        g.setColour (juce::Colours::white);
        g.fillEllipse (dot.x - 3.0f, dot.y - 3.0f, 6.0f, 6.0f);
    }
};

class HoleEditor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    HoleEditor (juce::AudioProcessor& p, juce::AudioProcessorValueTreeState& s)
        : AudioProcessorEditor (p), state (s)
    {
        setLookAndFeel (&look);
        const char* ids[9]   = { "decay", "wet", "predelay", "damping", "modDepth",
                                 "duckDepth", "duckThresh", "duckRelease", "modRate" };
        const char* names[9] = { "DECAY", "WET dB", "PRE-DELAY ms", "DAMPING", "MOD DEPTH",
                                 "DUCK dB", "THRESHOLD dB", "RELEASE ms", "MOD Hz" };
        for (int i = 0; i < 9; ++i)
        {
            auto& k = knob[i];
            k.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            k.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 76, 18);
            addAndMakeVisible (k);
            link[i] = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (state, ids[i], k);
            label[i].setText (names[i], juce::dontSendNotification);
            label[i].setJustificationType (juce::Justification::centred);
            label[i].setColour (juce::Label::textColourId, juce::Colour (0xff9d93c4));
            addAndMakeVisible (label[i]);
        }
        setSize (660, 440);
        startTimerHz (30);
    }

    ~HoleEditor() override { setLookAndFeel (nullptr); }

    void resized() override
    {
        auto place = [this] (int i, int x, int y, int w, int h)
        {
            label[i].setBounds (x, y, w, 18);
            knob[i].setBounds (x, y + 16, w, h);
        };
        place (0, 225, 74, 210, 215);
        place (1, 30, 70, 110, 105);
        place (2, 30, 200, 110, 105);
        place (3, 520, 70, 110, 105);
        place (4, 520, 200, 110, 105);
        for (int i = 5; i < 9; ++i)
            place (i, 75 + (i - 5) * 135, 320, 105, 92);
    }

    void paint (juce::Graphics& g) override
    {
        g.setGradientFill (juce::ColourGradient (juce::Colour (0xff1b1236), 330.0f, 185.0f,
                                                 juce::Colour (0xff040308), 0.0f, 440.0f, true));
        g.fillAll();

        juce::Random rnd (7);
        for (int i = 0; i < 90; ++i)
        {
            g.setColour (juce::Colours::white.withAlpha (0.1f + 0.4f * rnd.nextFloat()));
            g.fillEllipse (rnd.nextFloat() * 660.0f, rnd.nextFloat() * 440.0f, 1.6f, 1.6f);
        }

        for (int i = 0; i < 4; ++i) // rotating accretion rings
        {
            const float r = 98.0f + (float) i * 9.0f;
            const float a = spin * (1.0f + 0.35f * (float) i) + (float) i * 1.7f;
            juce::Path arc;
            arc.addCentredArc (330.0f, 197.0f, r, r * 0.96f, 0.0f, a, a + 3.6f, true);
            g.setColour (juce::Colour (i % 2 == 0 ? 0xffff8a3d : 0xff8f6bff).withAlpha (0.5f - 0.1f * (float) i));
            g.strokePath (arc, juce::PathStrokeType (2.5f));
        }

        g.setColour (juce::Colours::white);
        g.setFont (juce::Font (26.0f, juce::Font::bold));
        g.drawText ("BLACKHOLE  DUCK", 0, 14, 660, 30, juce::Justification::centred);

        // estimated tail (RT60) at 1 kHz
        const float decay = state.getRawParameterValue ("decay")->load();
        const float c = 0.25f * state.getRawParameterValue ("damping")->load();
        const float w = 6.2831853f / 48.0f;
        const float h = (1.0f - c) / std::sqrt (1.0f - 2.0f * c * std::cos (w) + c * c);
        const float seconds = -60.0f / (20.0f * std::log10 (decay * h)) * 0.02872f;
        g.setColour (juce::Colour (0xff5fd8ff));
        g.setFont (14.0f);
        g.drawText ("TAIL ~ " + juce::String (seconds, 1) + " s", 0, 44, 660, 20, juce::Justification::centred);
    }

private:
    void timerCallback() override { spin += 0.012f; repaint (200, 40, 260, 290); }

    juce::AudioProcessorValueTreeState& state;
    HoleLook look;
    juce::Slider knob[9];
    juce::Label label[9];
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> link[9];
    float spin = 0.0f;
};

class BlackHoleDuck : public juce::AudioProcessor
{
public:
    BlackHoleDuck()
        : AudioProcessor (BusesProperties()
              .withInput ("Input", juce::AudioChannelSet::stereo(), true)
              .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
          state (*this, nullptr, "PARAMS", layout()) {}

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout l;
        auto add = [&l] (const char* id, float lo, float hi, float step, float def)
        {
            l.add (std::make_unique<juce::AudioParameterFloat> (
                juce::ParameterID { id, 1 }, id, juce::NormalisableRange<float> (lo, hi, step), def));
        };
        add ("decay", 0.95f, 0.9985f, 0.0001f, 0.995f);
        add ("damping", 0.1f, 0.9f, 0.01f, 0.4f);
        add ("predelay", 0.0f, 100.0f, 0.1f, 30.0f);
        add ("wet", -40.0f, 6.0f, 0.1f, -6.0f);
        add ("duckDepth", -24.0f, 0.0f, 0.1f, -16.0f);
        add ("duckThresh", -60.0f, -10.0f, 0.1f, -38.0f);
        add ("duckRelease", 50.0f, 2000.0f, 1.0f, 900.0f);
        add ("modDepth", 0.0f, 12.0f, 0.1f, 6.0f);
        add ("modRate", 0.05f, 3.0f, 0.01f, 0.8f);
        return l;
    }

    void prepareToPlay (double rate, int) override { core.prepare ((float) rate); }
    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& b) const override
    {
        const auto in = b.getMainInputChannelSet(), out = b.getMainOutputChannelSet();
        const auto mono = juce::AudioChannelSet::mono(), stereo = juce::AudioChannelSet::stereo();
        return (out == mono || out == stereo) && (in == out || (in == mono && out == stereo));
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        if (buffer.getNumChannels() < 1) return;
        auto v = [this] (const char* id) { return state.getRawParameterValue (id)->load(); };
        core.set ({ v ("decay"), v ("damping"), v ("predelay"), v ("wet"), v ("duckDepth"),
                    v ("duckThresh"), v ("duckRelease"), v ("modDepth"), v ("modRate") });

        float* left = buffer.getWritePointer (0);
        float* right = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : nullptr;
        const bool stereoIn = right != nullptr && getTotalNumInputChannels() > 1;

        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const float l = std::isfinite (left[n]) ? left[n] : 0.0f;
            const float r = stereoIn && std::isfinite (right[n]) ? right[n] : l;
            float outL, outR;
            core.process (l, r, outL, outR);
            left[n] = outL;
            if (right != nullptr) right[n] = outR;
        }
    }

    juce::AudioProcessorEditor* createEditor() override { return new HoleEditor (*this, state); }
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "BlackHoleDuck"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 90.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& data) override
    {
        if (auto xml = state.copyState().createXml()) copyXmlToBinary (*xml, data);
    }

    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size)) state.replaceState (juce::ValueTree::fromXml (*xml));
    }

private:
    juce::AudioProcessorValueTreeState state;
    ReverbCore core;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new BlackHoleDuck(); }
