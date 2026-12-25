#include "PluginProcessor.h"

#include "DocumentController.h"
#include "PlaybackRenderer.h"
#include "PluginEditor.h"

NazoriAudioProcessor::NazoriAudioProcessor()
    : AudioProcessor (BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo(), true)
                                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
{
}

bool NazoriAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
        return false;
    // pass-through needs the same layout in and out (ARA ignores the input)
    return layouts.getMainInputChannelSet() == out || layouts.getMainInputChannelSet().isDisabled();
}

void NazoriAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    prepareToPlayForARA (sampleRate, samplesPerBlock, getMainBusNumOutputChannels(), getProcessingPrecision());
}

void NazoriAudioProcessor::releaseResources()
{
    releaseResourcesForARA();
}

double NazoriAudioProcessor::getTailLengthSeconds() const
{
    double tail = 0.0;
    if (getTailLengthSecondsForARA (tail))
        return tail;
    return 0.0;
}

template <typename Sample>
void NazoriAudioProcessor::passThrough (juce::AudioBuffer<Sample>& buffer)
{
    // the input is already in the buffer: leave it untouched (bit-exact); clear outputs that have no input
    for (int c = getTotalNumInputChannels(); c < buffer.getNumChannels(); ++c)
        buffer.clear (c, 0, buffer.getNumSamples());
}

void NazoriAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    blockCount.fetch_add (1, std::memory_order_relaxed);
    if (! processBlockForARA (buffer, isRealtime(), getPlayHead()))
        passThrough (buffer);
}

void NazoriAudioProcessor::processBlock (juce::AudioBuffer<double>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    blockCount.fetch_add (1, std::memory_order_relaxed);
    // JUCE's processBlockForARA() takes float buffers only: call the renderer directly in double precision
    if (isBoundToARA())
    {
        if (auto* r = getPlaybackRenderer<nazori::NazoriPlaybackRenderer>())
        {
            auto* ph = getPlayHead();
            const auto pos = ph != nullptr ? ph->getPosition().orFallback (juce::AudioPlayHead::PositionInfo{})
                                           : juce::AudioPlayHead::PositionInfo{};
            r->processBlock (buffer, isRealtime(), pos);
            return;
        }
    }
    passThrough (buffer);
}

void NazoriAudioProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    juce::MemoryOutputStream out (dest, false);
    out.writeString ("Nazori");
    out.writeInt (1);
}

void NazoriAudioProcessor::setStateInformation (const void*, int)
{
    // nothing per instance: roles and settings live in the ARA archive of each audio modification
}

juce::AudioProcessorEditor* NazoriAudioProcessor::createEditor()
{
    return new NazoriAudioProcessorEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new NazoriAudioProcessor();
}
