#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace
{
constexpr int kLines = 8;
constexpr float kTwoPi = 6.283185307f;
constexpr float kNorm = 0.353553391f; // 1 / sqrt(8)

struct Line
{
    std::vector<float> buf;
    int w = 0;

    void init (int n) { buf.assign ((size_t) std::max (n, 4), 0.0f); w = 0; }

    void push (float x)
    {
        buf[(size_t) w] = x;
        if (++w >= (int) buf.size()) w = 0;
    }

    float read (float delay) const
    {
        const int n = (int) buf.size();
        float p = (float) w - delay;
        while (p < 0.0f) p += (float) n;
        int i = (int) p;
        const float f = p - (float) i;
        if (i >= n) i -= n;
        const int j = (i + 1 >= n) ? 0 : i + 1;
        return buf[(size_t) i] + f * (buf[(size_t) j] - buf[(size_t) i]);
    }

    float allpass (float x, float g)
    {
        const float d = buf[(size_t) w];
        const float v = x + g * d;
        push (v);
        return d - g * v;
    }
};

float softLimit (float x)
{
    constexpr float knee = 0.9f;
    const float m = std::abs (x);
    if (m <= knee) return x;
    return std::copysign (knee + (1.0f - knee) * std::tanh ((m - knee) / (1.0f - knee)), x);
}
}

class BlackHoleDuck : public juce::AudioProcessor
{
public:
    BlackHoleDuck()
        : AudioProcessor (BusesProperties()
              .withInput ("Input", juce::AudioChannelSet::stereo(), true)
              .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
          state (*this, nullptr, "PARAMS", createLayout())
    {
    }

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout layout;
        auto add = [&layout] (const char* id, float lo, float hi, float step, float def)
        {
            layout.add (std::make_unique<juce::AudioParameterFloat> (
                juce::ParameterID { id, 1 }, id,
                juce::NormalisableRange<float> (lo, hi, step), def));
        };
        add ("decay", 0.90f, 0.9985f, 0.0001f, 0.995f);
        add ("damping", 0.10f, 0.90f, 0.01f, 0.39f);
        add ("predelay", 0.0f, 100.0f, 0.1f, 25.0f);
        add ("wet", -40.0f, 6.0f, 0.1f, -12.0f);
        add ("duckDepth", -24.0f, 0.0f, 0.1f, -10.0f);
        add ("duckThresh", -60.0f, -10.0f, 0.1f, -38.0f);
        add ("duckRelease", 50.0f, 2000.0f, 1.0f, 800.0f);
        add ("modDepth", 0.0f, 12.0f, 0.1f, 6.0f);
        add ("modRate", 0.05f, 3.0f, 0.01f, 0.9f);
        return layout;
    }

    void prepareToPlay (double sampleRate, int) override
    {
        sr = (float) sampleRate;
        const float scale = sr / 48000.0f;
        const int lengths[kLines] = { 1433, 1777, 2137, 2557, 2999, 3491, 4049, 4637 };
        const int apLengths[4] = { 142, 107, 379, 277 };

        for (int i = 0; i < kLines; ++i)
        {
            base[i] = (float) lengths[i] * scale;
            lines[i].init ((int) (base[i] + 12.0f * scale) + 8);
            damp[i] = 0.0f;
        }
        for (int i = 0; i < 4; ++i)
            ap[i].init ((int) ((float) apLengths[i] * scale));

        pre.init ((int) (0.1f * sr) + 8);
        hpState[0] = hpState[1] = lpState[0] = lpState[1] = 0.0f;
        env = 0.0f;
        duck = 1.0f;
        hold = 0;
        phase = 0.0f;
        wetSmooth.reset (sampleRate, 0.05);
        wetSmooth.setCurrentAndTargetValue (juce::Decibels::decibelsToGain (value ("wet")));
        preSmooth = value ("predelay") * 0.001f * sr;
    }

    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override
    {
        const auto in = layouts.getMainInputChannelSet();
        const auto out = layouts.getMainOutputChannelSet();
        const auto mono = juce::AudioChannelSet::mono();
        const auto stereo = juce::AudioChannelSet::stereo();
        if (out != mono && out != stereo) return false;
        return in == out || (in == mono && out == stereo);
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const int numIn = getTotalNumInputChannels();
        const int numOut = std::min (getTotalNumOutputChannels(), buffer.getNumChannels());
        if (numOut < 1 || numIn < 1) return;

        const float decay = value ("decay");
        const float damping = value ("damping");
        const float preTarget = value ("predelay") * 0.001f * sr;
        const float duckGain = juce::Decibels::decibelsToGain (value ("duckDepth"));
        const float thresh = juce::Decibels::decibelsToGain (value ("duckThresh"));
        const float modDepth = value ("modDepth") * sr / 48000.0f;
        const float phaseStep = kTwoPi * value ("modRate") / sr;
        wetSmooth.setTargetValue (juce::Decibels::decibelsToGain (value ("wet")));

        auto coef = [this] (float seconds) { return std::exp (-1.0f / (seconds * sr)); };
        const float attack = coef (0.008f);
        const float detectorFall = coef (0.020f);
        const float release = coef (value ("duckRelease") * 0.001f);
        const float hpA = std::exp (-kTwoPi * 180.0f / sr);
        const float lpA = std::exp (-kTwoPi * 7000.0f / sr);
        const int holdSamples = (int) (0.180f * sr);

        // decay 0.995 gives roughly a 25 s tail
        float gain[kLines];
        float average = 0.0f;
        for (int i = 0; i < kLines; ++i)
        {
            gain[i] = std::min (0.998f, std::pow (decay, base[i] / (0.01814f * sr)));
            average += gain[i] / (float) kLines;
        }
        const float level = std::sqrt (std::max (0.0f, 1.0f - average * average));

        float* left = buffer.getWritePointer (0);
        float* right = numOut > 1 ? buffer.getWritePointer (1) : nullptr;

        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            float inL = left[n];
            float inR = (right != nullptr && numIn > 1) ? right[n] : inL;
            if (! std::isfinite (inL)) inL = 0.0f;
            if (! std::isfinite (inR)) inR = 0.0f;

            // Ducking detector on the raw input
            const float peak = std::max (std::abs (inL), std::abs (inR));
            const float envCoef = peak > env ? attack : detectorFall;
            env = peak + envCoef * (env - peak);
            if (env > thresh) hold = holdSamples;
            else if (hold > 0) --hold;
            const float target = hold > 0 ? duckGain : 1.0f;
            const float duckCoef = target < duck ? attack : release;
            duck = target + duckCoef * (duck - target);

            preSmooth += 0.001f * (preTarget - preSmooth);
            pre.push (0.5f * (inL + inR));
            float x = pre.read (preSmooth + 1.0f);
            for (auto& a : ap)
                x = a.allpass (x, 0.62f);

            float v[kLines];
            float wetL = 0.0f, wetR = 0.0f;
            for (int i = 0; i < kLines; ++i)
            {
                const float mod = modDepth * std::sin (phase + (float) i * kTwoPi / (float) kLines);
                const float y = lines[i].read (base[i] + mod);
                damp[i] = y + damping * (damp[i] - y);
                wetL += (i & 1) ? -damp[i] : damp[i];
                wetR += (i & 2) ? -damp[i] : damp[i];
                v[i] = damp[i] * gain[i];
            }

            // 8x8 Hadamard feedback matrix
            for (int step = 1; step < kLines; step *= 2)
                for (int i = 0; i < kLines; i += step * 2)
                    for (int j = i; j < i + step; ++j)
                    {
                        const float a = v[j];
                        const float b = v[j + step];
                        v[j] = a + b;
                        v[j + step] = a - b;
                    }

            for (int i = 0; i < kLines; ++i)
                lines[i].push (v[i] * kNorm + x * kNorm);

            phase += phaseStep;
            if (phase >= kTwoPi) phase -= kTwoPi;

            float wet[2] = { wetL * kNorm * level, wetR * kNorm * level };
            const float wetGain = wetSmooth.getNextValue() * duck;
            for (int c = 0; c < 2; ++c)
            {
                hpState[c] += (1.0f - hpA) * (wet[c] - hpState[c]);
                lpState[c] += (1.0f - lpA) * ((wet[c] - hpState[c]) - lpState[c]);
                wet[c] = lpState[c] * wetGain;
            }

            left[n] = softLimit (inL + wet[0]);
            if (right != nullptr)
                right[n] = softLimit (inR + wet[1]);
        }
    }

    juce::AudioProcessorEditor* createEditor() override { return new juce::GenericAudioProcessorEditor (*this); }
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
        if (auto xml = state.copyState().createXml())
            copyXmlToBinary (*xml, data);
    }

    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size))
            state.replaceState (juce::ValueTree::fromXml (*xml));
    }

private:
    float value (const char* id) const { return state.getRawParameterValue (id)->load(); }

    juce::AudioProcessorValueTreeState state;
    juce::SmoothedValue<float> wetSmooth;
    Line pre, ap[4], lines[kLines];
    float base[kLines] = {}, damp[kLines] = {};
    float hpState[2] = {}, lpState[2] = {};
    float sr = 48000.0f, env = 0.0f, duck = 1.0f, phase = 0.0f, preSmooth = 0.0f;
    int hold = 0;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new BlackHoleDuck();
}
