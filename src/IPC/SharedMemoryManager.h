/*
  ==============================================================================

    SharedMemoryManager.h
    Playlisted2

    Inter-process communication between the plugin and PlaylistedEngine, through
    one memory-mapped file PER PLUGIN INSTANCE.

    Ownership:
      - The plugin (Plugin_Client) creates and zeroes the session file, and passes
        its absolute path to the engine on the command line ("--ipc <path>").
      - The engine (Engine_Server) only ever opens the path it was given.

    The two processes must never work the path out independently: on macOS JUCE's
    tempDirectory is ~/Library/Caches/<executable name>, which is a different folder
    for "Playlisted2" and "PlaylistedEngine", so they never found each other.

    The audio ring is single-producer (engine) / single-consumer (plugin audio
    thread): only the engine moves audioWritePos, only the reader moves audioReadPos.

  ==============================================================================
*/

#pragma once
#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <atomic>
#include <cstring>

namespace IPCConfig
{
    static const char* const SessionFilePrefix = "Playlisted2_IPC_v5_";
    static const char* const CommandLineFlag   = "--ipc";

    static const int NumChannels = 2;

    // Ring size in frames
    static const int AudioBufferSize   = 65536;
    static const int CommandQueueSize  = 64;
    static const int CommandBufferSize = 8192;
}

struct CommandSlot
{
    std::atomic<bool> ready { false };
    char data[IPCConfig::CommandBufferSize];
};

struct SharedMemoryLayout
{
    // --- STATUS (engine -> plugin) ---
    std::atomic<bool> isEngineRunning { false };
    std::atomic<bool> isPlaying { false };
    std::atomic<bool> hasFinished { false };
    std::atomic<bool> isWindowOpen { false };
    std::atomic<float> currentPosition { 0.0f };
    std::atomic<int64_t> currentLengthMs { 0 };
    std::atomic<uint32_t> engineHeartbeat { 0 };

    // Id of the last "load" command the engine finished, and how it went
    std::atomic<uint32_t> loadResultId { 0 };
    std::atomic<bool> loadSucceeded { false };

    // --- HOST INFO (plugin -> engine) ---
    std::atomic<int> dawSampleRate { 44100 };
    std::atomic<int> dawBlockSize { 512 };
    std::atomic<uint32_t> pluginHeartbeat { 0 };

    // Real-time-safe triggers: bumped by the plugin's audio thread (MIDI)
    std::atomic<uint32_t> midiPlayToggleCount { 0 };
    std::atomic<uint32_t> midiStopCount { 0 };
    std::atomic<uint32_t> midiShowWindowCount { 0 };

    // --- AUDIO ---
    std::atomic<int> audioWritePos { 0 };
    std::atomic<int> audioReadPos { 0 };

    // Flush request: the reader jumps to flushPos whenever flushCount changes
    std::atomic<int> flushPos { 0 };
    std::atomic<uint32_t> flushCount { 0 };

    float audioBuffer[IPCConfig::AudioBufferSize * IPCConfig::NumChannels];

    // --- COMMANDS (QUEUE) ---
    std::atomic<int> commandWriteIndex { 0 };
    std::atomic<int> commandReadIndex { 0 };
    CommandSlot commands[IPCConfig::CommandQueueSize];
};

static_assert (std::atomic<bool>::is_always_lock_free
            && std::atomic<int>::is_always_lock_free
            && std::atomic<float>::is_always_lock_free
            && std::atomic<int64_t>::is_always_lock_free,
               "IPC atomics must be lock-free to work across processes");

class SharedMemoryManager
{
public:
    enum class Mode { Plugin_Client, Engine_Server };

    explicit SharedMemoryManager(Mode mode) : currentMode(mode) {}

    ~SharedMemoryManager()
    {
        layout = nullptr;
        mappedFile.reset();

        if (currentMode == Mode::Plugin_Client && sessionFile != juce::File())
            sessionFile.deleteFile();
    }

    // Plugin side: create this instance's own session file and map it.
    // Call once, before audio starts: the mapping then never moves.
    bool createSession()
    {
        jassert (currentMode == Mode::Plugin_Client);
        if (layout != nullptr) return true;

        if (createSessionIn(juce::File::getSpecialLocation(juce::File::tempDirectory)))
            return true;

        return createSessionIn(juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                                   .getChildFile("Playlisted").getChildFile("Session"));
    }

    // Engine side: open the session the plugin created.
    bool openSession(const juce::File& file)
    {
        jassert (currentMode == Mode::Engine_Server);

        if (!file.existsAsFile() || file.getSize() != (juce::int64)sizeof(SharedMemoryLayout))
            return false;

        sessionFile = file;
        return mapFile();
    }

    const juce::File& getSessionFile() const { return sessionFile; }
    bool isMapped() const { return layout != nullptr; }

    bool isConnected() const
    {
        return layout != nullptr && layout->isEngineRunning.load();
    }

    void setEngineRunning(bool running)
    {
        if (layout) layout->isEngineRunning.store(running);
    }

    // Plugin side, only while no engine is attached: forget anything a dead engine left behind.
    void resetForNewEngine()
    {
        if (!layout) return;
        layout->isEngineRunning.store(false);
        layout->isPlaying.store(false);
        layout->hasFinished.store(false);
        layout->isWindowOpen.store(false);
        layout->currentPosition.store(0.0f);
        layout->currentLengthMs.store(0);

        for (auto& slot : layout->commands)
            slot.ready.store(false);

        layout->commandReadIndex.store(layout->commandWriteIndex.load());
    }

    // ==============================================================================
    // HOST INFO / HEARTBEATS
    // ==============================================================================

    void setDawFormat(int rate, int blockSize)
    {
        if (!layout) return;
        if (rate > 1000)   layout->dawSampleRate.store(rate);
        if (blockSize > 0) layout->dawBlockSize.store(blockSize);
    }

    int getDawSampleRate() const
    {
        if (!layout) return 44100;
        const int rate = layout->dawSampleRate.load();
        return (rate > 1000) ? rate : 44100;
    }

    int getDawBlockSize() const { return layout ? layout->dawBlockSize.load() : 512; }

    void beatPlugin()                     { if (layout) layout->pluginHeartbeat.fetch_add(1); }
    void beatEngine()                     { if (layout) layout->engineHeartbeat.fetch_add(1); }
    uint32_t getPluginHeartbeat() const   { return layout ? layout->pluginHeartbeat.load() : 0; }
    uint32_t getEngineHeartbeat() const   { return layout ? layout->engineHeartbeat.load() : 0; }

    // ==============================================================================
    // REAL-TIME MIDI TRIGGERS
    // ==============================================================================

    void triggerPlayToggle()  { if (layout) layout->midiPlayToggleCount.fetch_add(1); }
    void triggerStop()        { if (layout) layout->midiStopCount.fetch_add(1); }
    void triggerShowWindow()  { if (layout) layout->midiShowWindowCount.fetch_add(1); }

    uint32_t getPlayToggleCount() const { return layout ? layout->midiPlayToggleCount.load() : 0; }
    uint32_t getStopCount() const       { return layout ? layout->midiStopCount.load() : 0; }
    uint32_t getShowWindowCount() const { return layout ? layout->midiShowWindowCount.load() : 0; }

    // ==============================================================================
    // AUDIO METHODS
    // ==============================================================================

    int getNumFramesQueued() const
    {
        if (!layout) return 0;
        const int w = layout->audioWritePos.load(std::memory_order_acquire);
        const int r = layout->audioReadPos.load(std::memory_order_acquire);
        return ((w - r + TotalFloats) % TotalFloats) / IPCConfig::NumChannels;
    }

    int getNumFramesFree() const
    {
        return IPCConfig::AudioBufferSize - 1 - getNumFramesQueued();
    }

    // Engine side: everything queued so far is stale, play only what follows.
    void requestFlush()
    {
        if (!layout) return;
        layout->flushPos.store(layout->audioWritePos.load());
        layout->flushCount.fetch_add(1);
    }

    // Plugin side, while the host is not processing.
    void discardQueuedAudio()
    {
        if (layout) layout->audioReadPos.store(layout->audioWritePos.load());
    }

    // Engine side. Returns false (and writes nothing) if the host is not draining the ring.
    bool pushAudio(const float* const* channelData, int numChannels, int numSamples)
    {
        if (!layout || numSamples > getNumFramesFree()) return false;

        int writePos = layout->audioWritePos.load(std::memory_order_relaxed);

        for (int i = 0; i < numSamples; ++i)
        {
            for (int ch = 0; ch < IPCConfig::NumChannels; ++ch)
            {
                layout->audioBuffer[writePos] = (ch < numChannels) ? channelData[ch][i] : 0.0f;
                if (++writePos >= TotalFloats) writePos = 0;
            }
        }

        layout->audioWritePos.store(writePos, std::memory_order_release);
        return true;
    }

    // Plugin audio thread. Reads exactly numSamples frames (silence on underrun).
    void popAudio(juce::AudioBuffer<float>& buffer, int numSamples)
    {
        numSamples = juce::jmin(numSamples, buffer.getNumSamples());

        if (!layout || buffer.getNumChannels() == 0) { buffer.clear(); return; }

        const uint32_t flushes = layout->flushCount.load(std::memory_order_acquire);
        if (flushes != lastFlushCount)
        {
            lastFlushCount = flushes;
            layout->audioReadPos.store(layout->flushPos.load(), std::memory_order_release);
        }

        int readPos = layout->audioReadPos.load(std::memory_order_relaxed);
        const int writePos = layout->audioWritePos.load(std::memory_order_acquire);
        const int available = ((writePos - readPos + TotalFloats) % TotalFloats) / IPCConfig::NumChannels;
        const int toRead = juce::jmin(available, numSamples);

        auto* l = buffer.getWritePointer(0);
        auto* r = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1) : nullptr;

        for (int i = 0; i < toRead; ++i)
        {
            l[i] = layout->audioBuffer[readPos];
            if (r) r[i] = layout->audioBuffer[readPos + 1];
            readPos += 2;
            if (readPos >= TotalFloats) readPos = 0;
        }

        for (int i = toRead; i < numSamples; ++i)
        {
            l[i] = 0.0f;
            if (r) r[i] = 0.0f;
        }

        layout->audioReadPos.store(readPos, std::memory_order_release);
    }

    // ==============================================================================
    // COMMAND METHODS (never call from the audio thread)
    // ==============================================================================

    bool sendCommand(const juce::String& jsonCommand)
    {
        const juce::ScopedLock sl(commandLock);

        if (!isConnected()) return false;

        const char* utf8Data = jsonCommand.toRawUTF8();
        const size_t numBytes = strlen(utf8Data); // bytes, not characters (Hebrew/Unicode paths)

        if (numBytes >= (size_t)IPCConfig::CommandBufferSize) return false;

        const int writeIdx = layout->commandWriteIndex.load();
        const int nextWriteIdx = (writeIdx + 1) % IPCConfig::CommandQueueSize;

        if (nextWriteIdx == layout->commandReadIndex.load()) return false; // full

        auto& slot = layout->commands[writeIdx];
        memcpy(slot.data, utf8Data, numBytes + 1);
        slot.ready.store(true);
        layout->commandWriteIndex.store(nextWriteIdx);
        return true;
    }

    juce::String getNextCommand()
    {
        if (!layout) return {};
        const int readIdx = layout->commandReadIndex.load();

        if (readIdx == layout->commandWriteIndex.load()) return {};
        auto& slot = layout->commands[readIdx];
        if (!slot.ready.load()) return {};

        auto cmd = juce::String::fromUTF8(slot.data);

        slot.ready.store(false);
        layout->commandReadIndex.store((readIdx + 1) % IPCConfig::CommandQueueSize);
        return cmd;
    }

    // ==============================================================================
    // STATUS SYNC
    // ==============================================================================

    void setEngineStatus(bool playing, bool finished, bool winOpen, float pos, int64_t len)
    {
        if (!layout) return;
        layout->isPlaying.store(playing);
        layout->hasFinished.store(finished);
        layout->isWindowOpen.store(winOpen);
        layout->currentPosition.store(pos);
        layout->currentLengthMs.store(len);
    }

    struct EngineStatus
    {
        bool playing = false, finished = false, winOpen = false;
        float pos = 0.0f;
        int64_t len = 0;
    };

    EngineStatus getEngineStatus() const
    {
        EngineStatus s;

        if (isConnected())
        {
            s.playing  = layout->isPlaying.load();
            s.finished = layout->hasFinished.load();
            s.winOpen  = layout->isWindowOpen.load();
            s.pos      = layout->currentPosition.load();
            s.len      = layout->currentLengthMs.load();
        }

        return s;
    }

    void setLoadResult(uint32_t id, bool ok)
    {
        if (!layout) return;
        layout->loadSucceeded.store(ok);
        layout->loadResultId.store(id);
    }

    uint32_t getLoadResultId() const { return layout ? layout->loadResultId.load() : 0; }
    bool getLoadSucceeded() const    { return layout && layout->loadSucceeded.load(); }

private:
    static constexpr int TotalFloats = IPCConfig::AudioBufferSize * IPCConfig::NumChannels;

    bool createSessionIn(const juce::File& dir)
    {
        if (!dir.isDirectory() && dir.createDirectory().failed())
            return false;

        deleteAbandonedSessions(dir);

        auto file = dir.getChildFile(IPCConfig::SessionFilePrefix + juce::Uuid().toString() + ".dat");
        juce::MemoryBlock zeros(sizeof(SharedMemoryLayout), true);

        if (!file.replaceWithData(zeros.getData(), zeros.getSize()))
            return false;

        sessionFile = file;

        if (mapFile())
        {
            layout->dawSampleRate.store(44100);
            layout->dawBlockSize.store(512);
            return true;
        }

        file.deleteFile();
        sessionFile = juce::File();
        return false;
    }

    // Left over from a host that crashed
    static void deleteAbandonedSessions(const juce::File& dir)
    {
        const auto cutoff = juce::Time::getCurrentTime() - juce::RelativeTime::days(7);

        for (auto& f : dir.findChildFiles(juce::File::findFiles, false,
                                          juce::String(IPCConfig::SessionFilePrefix) + "*.dat"))
            if (f.getLastModificationTime() < cutoff)
                f.deleteFile();
    }

    bool mapFile()
    {
        mappedFile = std::make_unique<juce::MemoryMappedFile>(sessionFile,
                                                              juce::MemoryMappedFile::readWrite);

        if (mappedFile->getData() == nullptr
            || mappedFile->getSize() < sizeof(SharedMemoryLayout))
        {
            mappedFile.reset();
            return false;
        }

        layout = static_cast<SharedMemoryLayout*>(mappedFile->getData());
        return true;
    }

    const Mode currentMode;
    juce::File sessionFile;
    std::unique_ptr<juce::MemoryMappedFile> mappedFile;
    SharedMemoryLayout* layout = nullptr;
    uint32_t lastFlushCount = 0;
    juce::CriticalSection commandLock;

    JUCE_DECLARE_NON_COPYABLE (SharedMemoryManager)
};
