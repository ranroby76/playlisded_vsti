/*
  ==============================================================================

    AudioEngine.cpp
    Playlisted2

  ==============================================================================
*/

#include "AudioEngine.h"
#include "AppLogger.h"
#include "RegistrationManager.h"

#if JUCE_WINDOWS
    #include <windows.h>
#elif JUCE_MAC
    #include <dlfcn.h>
#endif

using namespace juce;

AudioEngine::AudioEngine()
{
    remotePlayer = std::make_unique<RemotePlayerFacade>(ipc);

    if (!ipc.createSession())
        LOG_ERROR("AudioEngine: could not create the shared memory session");

    startTimer(200);
}

AudioEngine::~AudioEngine()
{
    stopTimer();
    masterReference.clear();
    terminateEngine();
}

// ==============================================================================
// PITCH
// ==============================================================================

void AudioEngine::setPitchSemitones(int semitones)
{
    currentPitchFactor = std::pow(2.0f, (float)semitones / 12.0f);
    currentPitchSemitones = semitones;
}

void AudioEngine::processPitchShift(juce::AudioBuffer<float>& buffer)
{
    const int bufferLen = pitchDelayBuffer.getNumSamples();
    if (currentPitchSemitones.load() == 0 || bufferLen <= pitchWindowSize) return;

    const float pitchFactor = currentPitchFactor.load();
    const int numSamples = buffer.getNumSamples();
    const int numChannels = jmin(buffer.getNumChannels(), pitchDelayBuffer.getNumChannels());
    const int windowSize = pitchWindowSize;

    for (int ch = 0; ch < numChannels; ++ch)
    {
        auto* channelData = buffer.getWritePointer(ch);
        auto* delayData = pitchDelayBuffer.getWritePointer(ch);
        
        int localWrite = pitchWritePos;

        for (int i = 0; i < numSamples; ++i)
        {
            float inputSample = channelData[i];
            delayData[localWrite] = inputSample;
            localWrite = (localWrite + 1) % bufferLen;

            float phase = pitchCrossfade + ((float)i * (1.0f - pitchFactor) / (float)windowSize);
            phase = phase - std::floor(phase);

            float delaySamples = phase * (float)windowSize;
            float rA = (float)localWrite - delaySamples;
            if (rA < 0) rA += bufferLen;

            int iA = (int)rA % bufferLen;
            float fracA = rA - (int)rA;
            float sA = delayData[iA] * (1.0f - fracA) + delayData[(iA + 1) % bufferLen] * fracA;

            float phaseB = phase + 0.5f;
            if (phaseB >= 1.0f) phaseB -= 1.0f;
            float delaySamplesB = phaseB * (float)windowSize;

            float rB = (float)localWrite - delaySamplesB;
            if (rB < 0) rB += bufferLen;
            int iB = (int)rB % bufferLen;
            float fracB = rB - (int)rB;
            float sB = delayData[iB] * (1.0f - fracB) + delayData[(iB + 1) % bufferLen] * fracB;

            float gainA = 1.0f - std::abs(2.0f * phase - 1.0f);
            float gainB = 1.0f - std::abs(2.0f * phaseB - 1.0f);

            channelData[i] = (sA * gainA + sB * gainB);
        }
        
        if (ch == numChannels - 1)
        {
            pitchWritePos = localWrite;
            float phaseIncrement = (1.0f - pitchFactor) / (float)windowSize;
            pitchCrossfade += phaseIncrement * numSamples;
            pitchCrossfade = pitchCrossfade - std::floor(pitchCrossfade);
        }
    }
}

// ==============================================================================
// ENGINE PROCESS
// ==============================================================================

void AudioEngine::timerCallback()
{
    ipc.beatPlugin();
    superviseEngine();
    remotePlayer->updateStatus();
}

void AudioEngine::ensureEngineRunning()
{
    engineWanted = true;

    if (!ipc.isConnected())
    {
        // A user action: give an engine that previously failed a fresh set of attempts
        if (launchAttempts >= maxLaunchAttempts)
            launchAttempts = 0;

        if (getTimerInterval() != 40)
            startTimer(40);

        superviseEngine();
    }
}

bool AudioEngine::isEngineProcessGone()
{
    const auto now = Time::getMillisecondCounter();
    const auto beat = ipc.getEngineHeartbeat();

    if (beat != lastEngineBeat)
    {
        lastEngineBeat = beat;
        lastEngineBeatTime = now;
    }

    if (launchedIndirectly)
        return now - lastEngineBeatTime > 15000;

    return !engineProcess.isRunning();
}

void AudioEngine::superviseEngine()
{
    const auto now = Time::getMillisecondCounter();

    if (ipc.isConnected())
    {
        if (isEngineProcessGone())
        {
            LOG_ERROR("AudioEngine: the engine process died");
            ipc.resetForNewEngine();
        }
        else
        {
            if (!engineWasConnected)
            {
                engineWasConnected = true;
                connectedTime = now;
                engineConnected();
            }
            else if (launchAttempts > 0 && now - connectedTime > 30000)
            {
                launchAttempts = 0; // stable
            }

            return;
        }
    }

    engineWasConnected = false;

    if (!engineWanted || !ipc.isMapped() || launchAttempts >= maxLaunchAttempts)
        return;

    if (launchAttempts > 0)
    {
        const auto elapsed = now - lastLaunchTime;

        // Still starting up (the OS may be verifying the executable for the first time)
        if (elapsed < 2000) return;
        if ((launchedIndirectly || engineProcess.isRunning()) && elapsed < 20000) return;
    }

    launchEngine();
}

File AudioEngine::findEngineExecutable() const
{
    Array<File> candidates;

   #if JUCE_WINDOWS
    HMODULE hModule = nullptr;
    static int dummyAnchor = 0;

    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)&dummyAnchor, &hModule))
    {
        HeapBlock<wchar_t> path(32768);

        if (GetModuleFileNameW(hModule, path, 32768) > 0)
            candidates.add(File(String(path.get())).getSiblingFile("PlaylistedEngine.exe"));
    }

    candidates.add(File::getSpecialLocation(File::currentApplicationFile).getSiblingFile("PlaylistedEngine.exe"));

   #elif JUCE_MAC
    Dl_info info;
    static int dummyAnchor = 0;

    if (dladdr((void*)&dummyAnchor, &info) != 0)
    {
        // <plugin bundle>/Contents/MacOS/Playlisted2
        const auto contents = File(String::fromUTF8(info.dli_fname)).getParentDirectory().getParentDirectory();
        const String appPath = "PlaylistedEngine.app/Contents/MacOS/PlaylistedEngine";

        candidates.add(contents.getChildFile("Resources").getChildFile(appPath));
        candidates.add(contents.getChildFile("Helpers").getChildFile(appPath));
    }
   #endif

    for (auto& f : candidates)
    {
        if (f.existsAsFile())
            return f;

        LOG_WARNING("AudioEngine: no engine at " + f.getFullPathName());
    }

    return {};
}

void AudioEngine::launchEngine()
{
    const auto engineExe = findEngineExecutable();

    ++launchAttempts;
    lastLaunchTime = Time::getMillisecondCounter();
    launchedIndirectly = false;

    if (engineExe == File())
    {
        LOG_ERROR("AudioEngine: CRITICAL - PlaylistedEngine was not found");
        launchAttempts = maxLaunchAttempts;
        return;
    }

    if (engineProcess.isRunning())
        engineProcess.kill();

    ipc.resetForNewEngine();
    lastEngineBeat = ipc.getEngineHeartbeat();
    lastEngineBeatTime = lastLaunchTime;

    StringArray args;

   #if JUCE_MAC
    // Run the engine directly, so that macOS treats it as part of the host and it inherits the
    // host's permission to read the user's files. Going through LaunchServices ("open") makes it
    // an app with no permissions of its own, so that is only the last resort.
    if (launchAttempts == maxLaunchAttempts)
    {
        launchedIndirectly = true;
        args.addArray({ "/usr/bin/open", "-n", "-a",
                        engineExe.getParentDirectory().getParentDirectory().getParentDirectory().getFullPathName(),
                        "--args" });
    }
    else
   #endif
    {
        args.add(engineExe.getFullPathName());
    }

    args.add(IPCConfig::CommandLineFlag);
    args.add(ipc.getSessionFile().getFullPathName());

    LOG_INFO("AudioEngine: launching (attempt " + String(launchAttempts) + "): " + args.joinIntoString(" "));

    // No output streams: nobody reads the pipe, and the engine would block once it filled up
    if (!engineProcess.start(args, 0))
        LOG_ERROR("AudioEngine: failed to start the engine process");
}

void AudioEngine::engineConnected()
{
    LOG_INFO("AudioEngine: engine connected");

    sendCurrentTrack();

    if (playWhenConnected)
        remotePlayer->play();

    playWhenConnected = false;
    remotePlayer->showWindow();
}

void AudioEngine::terminateEngine()
{
    if (ipc.isConnected())
    {
        remotePlayer->stop();
        remotePlayer->quit();

        for (int i = 0; i < 100; ++i)
        {
            if (launchedIndirectly ? !ipc.isConnected() : !engineProcess.isRunning())
                return;

            Thread::sleep(20);
        }

        LOG_WARNING("AudioEngine: the engine did not quit by itself");
    }

    if (engineProcess.isRunning())
        engineProcess.kill();
}

String AudioEngine::getProblemDescription() const
{
    if (!ipc.isMapped())
        return "Could not create the media engine's shared memory";

    if (engineWanted && !ipc.isConnected() && launchAttempts >= maxLaunchAttempts
        && Time::getMillisecondCounter() - lastLaunchTime > 20000)
        return "The media engine could not be started - please reinstall Playlisted2";

    if (currentPath.isNotEmpty() && ipc.isConnected()
        && ipc.getLoadResultId() == currentLoadId && !ipc.getLoadSucceeded())
        return "Cannot play: " + File::createFileWithoutCheckingPath(currentPath).getFileName();

    return {};
}

// ==============================================================================
// TRANSPORT
// ==============================================================================

void AudioEngine::sendCurrentTrack()
{
    if (currentPath.isNotEmpty())
        remotePlayer->loadFile(currentPath, currentVolume, currentRate, currentLoadId);
}

void AudioEngine::loadTrack(const PlaylistItem& item)
{
    // Restored projects can hold more tracks than free mode may use
    for (size_t i = 0; i < playlist.size(); ++i)
    {
        if (&playlist[i] == &item && !RegistrationManager::getInstance().isTrackAllowed((int)i))
        {
            unloadTrack();
            return;
        }
    }

    currentPath = item.filePath;
    currentVolume = item.volume;
    currentRate = item.playbackSpeed;
    ++currentLoadId;
    playWhenConnected = false;
    setPitchSemitones(item.pitchSemitones);

    ensureEngineRunning();
    if (engineWasConnected) sendCurrentTrack(); // otherwise engineConnected() sends it
}

void AudioEngine::unloadTrack()
{
    currentPath.clear();
    playWhenConnected = false;
    remotePlayer->unload();
}

void AudioEngine::play()
{
    if (currentPath.isEmpty()) return;

    ensureEngineRunning();

    if (engineWasConnected) remotePlayer->play();
    else                    playWhenConnected = currentPath.isNotEmpty();
}

void AudioEngine::pause()
{
    playWhenConnected = false;
    remotePlayer->pause();
}

void AudioEngine::stopAllPlayback()
{
    playWhenConnected = false;
    remotePlayer->stop();
}

void AudioEngine::setTrackVolume(float volume)
{
    currentVolume = volume;
    remotePlayer->setVolume(volume);
}

void AudioEngine::setTrackRate(float rate)
{
    currentRate = rate;
    remotePlayer->setRate(rate);
}

void AudioEngine::showVideoWindow()
{
    ensureEngineRunning();
    remotePlayer->showWindow(); // engineConnected() also does this
}

// ==============================================================================
// AUDIO
// ==============================================================================

void AudioEngine::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    ipcBuffer.setSize(2, jmax(1, samplesPerBlock));
    
    pitchDelayBuffer.setSize(2, 16384);
    pitchDelayBuffer.clear();
    pitchWritePos = 0;
    pitchCrossfade = 0.0f;
    
    // The session exists from construction, so this reaches the engine whenever it starts
    ipc.setDawFormat(roundToInt(sampleRate), samplesPerBlock);
    ipc.discardQueuedAudio();
}

void AudioEngine::releaseResources() 
{
    ipcBuffer.setSize(2, 0);
    pitchDelayBuffer.setSize(2, 0);
}

void AudioEngine::processPluginBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
{
    const int numSamples = buffer.getNumSamples();

    buffer.clear();
    ipc.beatPlugin();
    handleMidi(midiMessages);

    if (numSamples == 0 || !ipc.isConnected()) return;

    if (ipcBuffer.getNumSamples() < numSamples)
        ipcBuffer.setSize(2, numSamples, false, false, true);

    // Exactly this block's length: hosts may deliver blocks shorter than they announced
    ipc.popAudio(ipcBuffer, numSamples);

    for (int ch = 0; ch < jmin(2, buffer.getNumChannels()); ++ch)
        buffer.copyFrom(ch, 0, ipcBuffer, ch, 0, numSamples);

    processPitchShift(buffer);
}

// Audio thread: only bumps atomic counters in shared memory, the engine polls them every ms
void AudioEngine::handleMidi(juce::MidiBuffer& midiMessages)
{
    for (const auto metadata : midiMessages)
    {
        const auto message = metadata.getMessage();

        if (message.isNoteOn())
        {
            switch (message.getNoteNumber())
            {
                case 15: ipc.triggerPlayToggle(); break;
                case 16: ipc.triggerStop();       break;
                case 17: ipc.triggerShowWindow(); break;
                default: break;
            }
        }
    }
}

// ==============================================================================
// STATE
// ==============================================================================

XmlElement* AudioEngine::getStateXml()
{
    {
        const ScopedLock sl(pendingStateLock);
        if (pendingState != nullptr)
            return new XmlElement(*pendingState);
    }

    auto* xml = new XmlElement("OnStageState");
    xml->setAttribute("active", activeTrackIndex);

    auto* playlistXml = new XmlElement("Playlist");
    for (const auto& item : playlist)
    {
        auto* itemXml = new XmlElement("Item");
        itemXml->setAttribute("path", item.filePath);
        itemXml->setAttribute("title", item.title);
        itemXml->setAttribute("vol", item.volume);
        itemXml->setAttribute("pitch", item.pitchSemitones);
        itemXml->setAttribute("speed", item.playbackSpeed);
        itemXml->setAttribute("delay", item.transitionDelaySec);
        itemXml->setAttribute("xfade", item.isCrossfade);
        playlistXml->addChildElement(itemXml);
    }
    xml->addChildElement(playlistXml);
    return xml;
}

void AudioEngine::setStateXml(const XmlElement* xml)
{
    if (!xml) return;

    // The playlist belongs to the message thread (the open editor refers to its items),
    // but hosts may restore state from any thread.
    if (MessageManager::existsAndIsCurrentThread())
    {
        applyState(*xml);
        return;
    }

    auto copy = std::make_shared<XmlElement>(*xml);

    {
        const ScopedLock sl(pendingStateLock);
        pendingState = copy;
    }

    MessageManager::callAsync([weakThis = WeakReference<AudioEngine>(this), copy]
    {
        if (auto* engine = weakThis.get())
        {
            {
                const ScopedLock sl(engine->pendingStateLock);
                if (engine->pendingState != copy) return; // superseded by a newer state
                engine->pendingState.reset();
            }

            engine->applyState(*copy);
        }
    });
}

void AudioEngine::applyState(const XmlElement& xml)
{
    playlist.clear();
    
    if (auto* playlistXml = xml.getChildByName("Playlist"))
    {
        for (auto* itemXml : playlistXml->getChildIterator())
        {
            PlaylistItem item;
            item.filePath = itemXml->getStringAttribute("path");
            item.title = itemXml->getStringAttribute("title");
            item.volume = (float)itemXml->getDoubleAttribute("vol", 1.0);
            item.pitchSemitones = itemXml->getIntAttribute("pitch", 0);
            item.playbackSpeed = jlimit(0.1f, 2.1f, (float)itemXml->getDoubleAttribute("speed", 1.0));
            item.transitionDelaySec = itemXml->getIntAttribute("delay", 0);
            item.isCrossfade = itemXml->getBoolAttribute("xfade", false);
            playlist.push_back(item);
        }
    }

    if (playlist.empty())
    {
        activeTrackIndex = -1;
        unloadTrack();
    }
    else
    {
        activeTrackIndex = jlimit(0, (int)playlist.size() - 1, xml.getIntAttribute("active", 0));
        if (!RegistrationManager::getInstance().isTrackAllowed(activeTrackIndex)) activeTrackIndex = 0;
        loadTrack(playlist[(size_t)activeTrackIndex]);
    }

    if (onPlaylistReplaced)
        onPlaylistReplaced();
}
