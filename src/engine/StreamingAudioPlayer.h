/*
  ==============================================================================

    StreamingAudioPlayer.h
    Playlisted2 Engine

    Pull-model audio player used by the macOS/iOS engine. Portable: it contains no
    Apple code, so it can be tested on any platform. Where the samples come from is
    hidden behind MediaAudioStream.

    Threading: everything is called from one thread (the engine's pump thread),
    except the const getters, which are safe from any thread.

  ==============================================================================
*/

#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <atomic>
#include <cmath>
#include <memory>

// ==============================================================================
class MediaAudioStream
{
public:
    virtual ~MediaAudioStream() = default;

    virtual double getSampleRate() const = 0;
    virtual double getLengthSeconds() const = 0;

    // Fills as many frames as it can. Returning less than numFrames means end of stream.
    virtual int read(float* left, float* right, int numFrames) = 0;
    virtual bool seek(double seconds) = 0;
};

// ==============================================================================
class FormatReaderStream : public MediaAudioStream
{
public:
    explicit FormatReaderStream(std::unique_ptr<juce::AudioFormatReader> r) : reader(std::move(r)) {}

    double getSampleRate() const override    { return reader->sampleRate; }
    double getLengthSeconds() const override { return (double)reader->lengthInSamples / reader->sampleRate; }

    int read(float* left, float* right, int numFrames) override
    {
        const auto remaining = juce::jmax((juce::int64)0, reader->lengthInSamples - position);
        const int toRead = (int)juce::jmin((juce::int64)numFrames, remaining);

        if (toRead > 0)
        {
            float* channels[] = { left, right };
            juce::AudioBuffer<float> dest(channels, 2, toRead);
            reader->read(&dest, 0, toRead, position, true, true);
            position += toRead;
        }

        return toRead;
    }

    bool seek(double seconds) override
    {
        position = juce::jlimit((juce::int64)0, reader->lengthInSamples, (juce::int64)(seconds * reader->sampleRate));
        return true;
    }

private:
    std::unique_ptr<juce::AudioFormatReader> reader;
    juce::int64 position = 0;
};

// ==============================================================================
// The clock for a video that has no sound
class SilentStream : public MediaAudioStream
{
public:
    SilentStream(double rate, double seconds) : sampleRate(rate), lengthSeconds(seconds) {}

    double getSampleRate() const override    { return sampleRate; }
    double getLengthSeconds() const override { return lengthSeconds; }

    int read(float* left, float* right, int numFrames) override
    {
        const auto remaining = juce::jmax((juce::int64)0, (juce::int64)(lengthSeconds * sampleRate) - position);
        const int n = (int)juce::jmin((juce::int64)numFrames, remaining);
        juce::FloatVectorOperations::clear(left, n);
        juce::FloatVectorOperations::clear(right, n);
        position += n;
        return n;
    }

    bool seek(double seconds) override
    {
        position = (juce::int64)(seconds * sampleRate);
        return true;
    }

private:
    const double sampleRate, lengthSeconds;
    juce::int64 position = 0;
};

// ==============================================================================
class StreamingAudioPlayer
{
public:
    void prepare(int samplesPerBlock, double sampleRate)
    {
        blockSize = juce::jmax(1, samplesPerBlock);
        outputRate = sampleRate > 1000.0 ? sampleRate : 44100.0;
        resampler.prepareToPlay(blockSize, outputRate);
        updateRatio();
    }

    void setStream(std::unique_ptr<MediaAudioStream> newStream)
    {
        playing = false;
        finished = false;
        source.stream = std::move(newStream);
        lengthSeconds = source.stream != nullptr ? source.stream->getLengthSeconds() : 0.0;
        source.reset(0.0);
        positionSeconds = 0.0;
        resampler.flushBuffers();
        updateRatio();
    }

    bool hasStream() const { return source.stream != nullptr; }

    void play()
    {
        if (!hasStream()) return;
        if (finished.load()) seek(0.0);
        playing = true;
    }

    void pause() { playing = false; }

    void stop()
    {
        playing = false;
        seek(0.0);
    }

    void seek(double seconds)
    {
        finished = false;
        if (!hasStream()) return;

        seconds = juce::jlimit(0.0, lengthSeconds.load(), seconds);
        source.stream->seek(seconds);
        source.reset(seconds);
        positionSeconds = seconds;
        resampler.flushBuffers();
    }

    // Varispeed: rate 2.0 plays twice as fast
    void setRate(float newRate)
    {
        rate = juce::jlimit(0.1f, 4.0f, newRate);
        updateRatio();
    }

    void setVolume(float newVolume) { volume = juce::jmax(0.0f, newVolume); }

    float getRate() const            { return rate.load(); }
    float getVolume() const          { return volume; }
    bool isPlaying() const           { return playing.load(); }
    bool hasFinished() const         { return finished.load(); }
    double getPositionSeconds() const { return positionSeconds.load(); }
    double getLengthSeconds() const  { return lengthSeconds.load(); }

    void render(const juce::AudioSourceChannelInfo& info)
    {
        if (!playing.load() || !hasStream())
        {
            info.clearActiveBufferRegion();
            return;
        }

        resampler.getNextAudioBlock(info);

        info.buffer->applyGainRamp(info.startSample, info.numSamples, lastVolume, volume);
        lastVolume = volume;

        positionSeconds = juce::jmin(source.getPositionSeconds(), lengthSeconds.load());

        if (source.endReached)
        {
            playing = false;
            finished = true;
        }
    }

private:
    // Adapts a MediaAudioStream to JUCE's resampler
    struct StreamSource : public juce::AudioSource
    {
        void prepareToPlay(int, double) override {}
        void releaseResources() override {}

        void reset(double seconds)
        {
            startSeconds = seconds;
            framesRead = 0;
            endReached = false;
        }

        double getPositionSeconds() const
        {
            return stream != nullptr ? startSeconds + (double)framesRead / stream->getSampleRate() : 0.0;
        }

        void getNextAudioBlock(const juce::AudioSourceChannelInfo& info) override
        {
            int done = 0;

            if (stream != nullptr && !endReached)
            {
                done = stream->read(info.buffer->getWritePointer(0, info.startSample),
                                    info.buffer->getWritePointer(1, info.startSample),
                                    info.numSamples);
                framesRead += done;
                endReached = done < info.numSamples;
            }

            if (done < info.numSamples)
                info.buffer->clear(info.startSample + done, info.numSamples - done);
        }

        std::unique_ptr<MediaAudioStream> stream;
        double startSeconds = 0.0;
        juce::int64 framesRead = 0;
        bool endReached = false;
    };

    void updateRatio()
    {
        if (hasStream())
            resampler.setResamplingRatio(source.stream->getSampleRate() * (double)rate.load() / outputRate);
    }

    StreamSource source;
    juce::ResamplingAudioSource resampler { &source, false, 2 };

    int blockSize = 512;
    double outputRate = 44100.0;
    float volume = 1.0f;
    float lastVolume = 1.0f;

    std::atomic<float> rate { 1.0f };
    std::atomic<bool> playing { false };
    std::atomic<bool> finished { false };
    std::atomic<double> positionSeconds { 0.0 };
    std::atomic<double> lengthSeconds { 0.0 };
};
