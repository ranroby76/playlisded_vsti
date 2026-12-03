/*
  ==============================================================================

    NativeMediaPlayer_Apple.h
    Playlisted2 Engine

    Media player for macOS/iOS built on AVFoundation.

    - Audio is the master clock. It is pulled by the engine's pump thread through
      StreamingAudioPlayer: JUCE/CoreAudio readers for audio files, AVAssetReader
      for video containers.
    - Video is a muted AVPlayer that follows the audio clock. It lives entirely on
      the message thread, inside getCurrentVideoFrame().

    All transport calls come from the pump thread.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_graphics/juce_graphics.h>
#include "StreamingAudioPlayer.h"

class VideoFrameExtractor;

class NativeMediaPlayer_Apple
{
public:
    NativeMediaPlayer_Apple();
    ~NativeMediaPlayer_Apple();

    bool prepareToPlay(int samplesPerBlock, double sampleRate);
    void releaseResources();

    bool loadFile(const juce::String& path);
    void unload();

    void play()  { audio.play(); }
    void pause() { audio.pause(); }
    void stop()  { audio.stop(); }

    void setVolume(float newVolume) { audio.setVolume(newVolume); }
    float getVolume() const         { return audio.getVolume(); }
    void setRate(float newRate)     { audio.setRate(newRate); }
    float getRate() const           { return audio.getRate(); }

    bool hasFinished() const { return audio.hasFinished(); }
    bool isPlaying() const   { return audio.isPlaying(); }

    float getPosition() const;
    void setPosition(float pos);
    int64_t getLengthMs() const { return (int64_t)(audio.getLengthSeconds() * 1000.0); }

    void getNextAudioBlock(const juce::AudioSourceChannelInfo& info) { audio.render(info); }

    // How far the audio the listener hears is behind what has been rendered
    void setOutputLatencySeconds(double seconds) { outputLatencySeconds = seconds; }

    // Message thread only. Returns the frame to show now, or a null image for none.
    juce::Image getCurrentVideoFrame();

private:
    juce::AudioFormatManager formatManager;
    StreamingAudioPlayer audio;
    double currentSampleRate = 44100.0;
    std::atomic<double> outputLatencySeconds { 0.0 };

    // Handed from the pump thread to the message thread
    juce::CriticalSection videoRequestLock;
    juce::String requestedVideoPath;
    bool videoRequestChanged = false;

    std::unique_ptr<VideoFrameExtractor> video; // message thread

    JUCE_DECLARE_NON_COPYABLE (NativeMediaPlayer_Apple)
};
