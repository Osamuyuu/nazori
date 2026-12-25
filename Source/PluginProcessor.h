// The plug-in instance (VST3 component). Bound to ARA (an Event FX in Studio One) it renders its playback regions
// through NazoriPlaybackRenderer; not bound to ARA (an ordinary insert) it passes the audio through bit-exactly and the
// editor explains how to add Nazori as an Event FX. Zero latency. 32- and 64-bit processing.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

class NazoriAudioProcessor : public juce::AudioProcessor,
                             public juce::AudioProcessorARAExtension
{
public:
    NazoriAudioProcessor();
    ~NazoriAudioProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout&) const override;

    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlock (juce::AudioBuffer<double>&, juce::MidiBuffer&) override;
    bool supportsDoublePrecisionProcessing() const override { return true; }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override;

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}

    // ARA keeps the model state in its archives; the instance state only carries a version tag
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    juce::AudioProcessorARAExtension* getARAClientExtensions() override { return this; }

    /** Blocks processed since the start (the editor uses it to tell whether audio is running). */
    std::atomic<juce::uint32> blockCount { 0 };

private:
    template <typename Sample>
    void passThrough (juce::AudioBuffer<Sample>&);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NazoriAudioProcessor)
};
