/*
  ==============================================================================

    AudioEngine.h
    Playlisted2

    Plugin-side controller of the external PlaylistedEngine process.

    - The engine is only launched when it is really needed (editor opened, a track
      loaded, a project with tracks restored), never by the mere construction of the
      plugin: hosts construct plugins just to scan them.
    - The loaded track is remembered here and (re)sent whenever an engine connects,
      so nothing is lost if the engine is still starting up or had to be restarted.

  ==============================================================================
*/

#pragma once
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <atomic>
#include "IPC/SharedMemoryManager.h"
#include "UI/PlaylistDataStructures.h"

// ==============================================================================
// REMOTE PLAYER FACADE
// ==============================================================================
class RemotePlayerFacade
{
public:
    RemotePlayerFacade(SharedMemoryManager& manager) : ipc(manager) {}

    // Returns false if no engine received it
    bool loadFile(const juce::String& path, float vol, float rate, uint32_t loadId)
    {
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("type", "load");
        o->setProperty("path", path);
        o->setProperty("vol", vol);
        o->setProperty("speed", rate);
        o->setProperty("id", (juce::int64)loadId);
        return ipc.sendCommand(juce::JSON::toString(juce::var(o.get()), true));
    }

    void play()       { send("play"); }
    void pause()      { send("pause"); }
    void stop()       { send("stop"); }
    void unload()     { send("unload"); }
    void showWindow() { send("show_window"); }
    void quit()       { send("quit"); }

    void setPosition(float pos) { send("seek", "pos", pos); }
    void setVolume(float v)     { send("volume", "val", v); }
    void setRate(float r)       { send("rate", "val", r); }

    void updateStatus() { status = ipc.getEngineStatus(); }

    bool isPlaying()    const { return status.playing; }
    bool hasFinished()  const { return status.finished; }
    bool isWindowOpen() const { return status.winOpen; }
    float getPosition() const { return status.pos; }
    int64_t getLengthMs() const { return status.len; }

private:
    SharedMemoryManager& ipc;
    SharedMemoryManager::EngineStatus status;

    void send(const juce::String& type)
    {
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("type", type);
        ipc.sendCommand(juce::JSON::toString(juce::var(o.get()), true));
    }

    void send(const juce::String& type, const juce::String& key, float val)
    {
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("type", type);
        o->setProperty(key, val);
        ipc.sendCommand(juce::JSON::toString(juce::var(o.get()), true));
    }
};

class AudioEngine : private juce::Timer
{
public:
    AudioEngine();
    ~AudioEngine() override;

    void prepareToPlay(double sampleRate, int samplesPerBlockExpected);
    void releaseResources();
    void processPluginBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages);

    // Starts the external engine if it isn't running yet
    void ensureEngineRunning();

    // --- Transport (message thread) ---
    void loadTrack(const PlaylistItem& item);
    void unloadTrack();
    void play();
    void pause();
    void stopAllPlayback();
    void showVideoWindow();
    void setTrackVolume(float volume);
    void setTrackRate(float rate);
    void setPitchSemitones(int semitones);

    RemotePlayerFacade& getMediaPlayer() { return *remotePlayer; }
    std::vector<PlaylistItem>& getPlaylist() { return playlist; }

    // Text for the user when something is wrong, otherwise empty
    juce::String getProblemDescription() const;

    // Called on the message thread after the host restored a different playlist
    std::function<void()> onPlaylistReplaced;

    // Persistent Track Index Accessors
    int getActiveTrackIndex() const { return activeTrackIndex; }
    void setActiveTrackIndex(int i) { activeTrackIndex = i; }

    juce::XmlElement* getStateXml();
    void setStateXml(const juce::XmlElement* xml);

private:
    void applyState(const juce::XmlElement& xml);

    juce::File findEngineExecutable() const;
    void launchEngine();
    void terminateEngine();
    void superviseEngine();
    void engineConnected();
    void sendCurrentTrack();
    bool isEngineProcessGone();
    void handleMidi(juce::MidiBuffer& midiMessages);
    void timerCallback() override;

    // --- Pitch Shifter DSP ---
    void processPitchShift(juce::AudioBuffer<float>& buffer);
    juce::AudioBuffer<float> pitchDelayBuffer;
    int pitchWritePos = 0;
    int pitchWindowSize = 4096;
    std::atomic<int> currentPitchSemitones { 0 };
    std::atomic<float> currentPitchFactor { 1.0f };
    float pitchCrossfade = 0.0f;

    juce::AudioBuffer<float> ipcBuffer;
    SharedMemoryManager ipc { SharedMemoryManager::Mode::Plugin_Client };
    std::unique_ptr<RemotePlayerFacade> remotePlayer;

    // --- Engine process supervision (message thread) ---
    static constexpr int maxLaunchAttempts = 3;
    juce::ChildProcess engineProcess;
    bool engineWanted = false;
    bool engineWasConnected = false;
    bool launchedIndirectly = false;   // macOS "open": engineProcess is not the engine itself
    int launchAttempts = 0;
    juce::uint32 lastLaunchTime = 0;
    juce::uint32 connectedTime = 0;
    juce::uint32 lastEngineBeatTime = 0;
    uint32_t lastEngineBeat = 0;

    // --- What the engine should have loaded ---
    juce::String currentPath;
    float currentVolume = 1.0f;
    float currentRate = 1.0f;
    uint32_t currentLoadId = 0;
    bool playWhenConnected = false;

    std::vector<PlaylistItem> playlist;

    // Store the active track index here so it survives UI close/open
    int activeTrackIndex = -1;

    juce::CriticalSection pendingStateLock;
    std::shared_ptr<juce::XmlElement> pendingState;

    JUCE_DECLARE_WEAK_REFERENCEABLE(AudioEngine)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioEngine)
};
