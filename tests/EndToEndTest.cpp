/*
  ==============================================================================

    EndToEndTest.cpp
    Playlisted2

    Runs the real plugin (processor + editor) against the real PlaylistedEngine
    process, with a simulated host. No DAW needed.

        PlaylistedTest [--snapshot out.png] [--serial this-machine's-serial] [extra media files...]

    Every extra media file must contain a 440 Hz tone and last at least 5 seconds.
    Exit code 0 = everything passed.

  ==============================================================================
*/

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <cstdio>
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "UI/MediaFormats.h"
#include "RegistrationManager.h"

#if JUCE_MAC
 #include "NativeMediaPlayer_Apple.h"
 int  probeOpenPanelCanChooseFiles(); // -1: no open panel on screen, else 0 / 1
 void closeOpenPanels();
#endif

using namespace juce;

#if JUCE_WINDOWS
 static constexpr bool isVlc = true;   // only knows the length once playing
#else
 static constexpr bool isVlc = false;
#endif

static const double hostRate = 48000.0; // not the files' rate, so a rate mix-up shows as a wrong pitch

class TestApp : public JUCEApplication, private Thread
{
public:
    TestApp() : Thread("Test") {}

    const String getApplicationName() override    { return "PlaylistedTest"; }
    const String getApplicationVersion() override { return "1.0"; }
    bool moreThanOneInstanceAllowed() override    { return true; }

    void initialise(const String&) override { startThread(); }
    void shutdown() override                { stopThread(10000); }

private:
    //==============================================================================
    void log(const String& s)
    {
        std::printf("%s\n", s.toRawUTF8());
        std::fflush(stdout);
        if (reportFile != File()) reportFile.appendText(s + "\n");
    }

    bool check(bool ok, const String& what)
    {
        log((ok ? "  PASS  " : "  FAIL  ") + what);
        if (!ok) ++failures;
        return ok;
    }

    template <typename Fn>
    void onMessageThread(Fn&& fn)
    {
        WaitableEvent done;
        MessageManager::callAsync([&] { fn(); done.signal(); });
        done.wait();
    }

    template <typename Fn>
    bool waitUntil(int timeoutMs, Fn&& condition)
    {
        const auto end = Time::getMillisecondCounter() + (uint32)timeoutMs;

        while (Time::getMillisecondCounter() < end)
        {
            bool ok = false;
            onMessageThread([&] { ok = condition(); });
            if (ok) return true;
            Thread::sleep(20);
        }

        return false;
    }

    File writeTone(const File& dir, AudioFormat& format, const String& name, int channels, double seconds)
    {
        const double rate = 44100.0;
        AudioBuffer<float> buffer(channels, (int)(rate * seconds));

        for (int ch = 0; ch < channels; ++ch)
            for (int i = 0; i < buffer.getNumSamples(); ++i)
                buffer.setSample(ch, i, 0.5f * (float)std::sin(MathConstants<double>::twoPi * 440.0 * i / rate));

        auto file = dir.getChildFile(name);
        file.deleteFile();

        std::unique_ptr<AudioFormatWriter> writer(format.createWriterFor(new FileOutputStream(file), rate, (unsigned)channels, 16, {}, 0));
        writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
        return file;
    }

    // ---- simulated host: real time, with block sizes that vary below the announced maximum
    struct Capture { std::vector<float> left; };

    void runHost(double seconds, Capture* capture = nullptr)
    {
        Random random(1);
        AudioBuffer<float> buffer(2, 512);
        const auto start = Time::getMillisecondCounterHiRes();
        int64 processed = 0;

        while ((double)processed < seconds * hostRate)
        {
            const int n = 64 + random.nextInt(449);
            AudioBuffer<float> block(buffer.getArrayOfWritePointers(), 2, n);
            MidiBuffer midi;
            midi.swapWith(pendingMidi);
            processor->processBlock(block, midi);

            if (capture != nullptr)
                capture->left.insert(capture->left.end(), block.getReadPointer(0), block.getReadPointer(0) + n);

            processed += n;
            const auto due = start + 1000.0 * (double)processed / hostRate;
            while (Time::getMillisecondCounterHiRes() < due) Thread::sleep(1);
        }
    }

    static float rmsOf(const std::vector<float>& v)
    {
        double sum = 0.0;
        for (auto s : v) sum += (double)s * s;
        return v.empty() ? 0.0f : (float)std::sqrt(sum / (double)v.size());
    }

    static double frequencyOf(const std::vector<float>& v)
    {
        int crossings = 0;
        for (size_t i = 1; i < v.size(); ++i)
            if (v[i - 1] < 0.0f && v[i] >= 0.0f) ++crossings;
        return v.empty() ? 0.0 : crossings * hostRate / (double)v.size();
    }

    // Biggest sample-to-sample jump relative to a clean 440 Hz sine: gaps and skips show up here
    static float biggestStep(const std::vector<float>& v)
    {
        float m = 0.0f;
        for (size_t i = 1; i < v.size(); ++i) m = jmax(m, std::abs(v[i] - v[i - 1]));
        return m;
    }

    AudioEngine& engine()  { return processor->getAudioEngine(); }

    Component* findButton(Component& parent, const String& text)
    {
        for (auto* c : parent.getChildren())
        {
            if (auto* b = dynamic_cast<TextButton*>(c))
                if (b->getButtonText() == text) return b;

            if (auto* found = findButton(*c, text)) return found;
        }

        return nullptr;
    }

    void makeProcessorAndEditor(bool withEditor)
    {
        onMessageThread([&]
        {
            processor = std::make_unique<PlaylistedAudioProcessor>();
            processor->setPlayConfigDetails(0, 2, hostRate, 512);
            processor->prepareToPlay(hostRate, 512);

            if (withEditor) openEditor();
        });
    }

    void openEditor()
    {
        editor.reset(processor->createEditorIfNeeded());
        editor->addToDesktop(ComponentPeer::windowHasTitleBar);
        editor->setTopLeftPosition(100, 100);
        editor->setVisible(true);
    }

    void closeEditor()
    {
        if (editor != nullptr) processor->editorBeingDeleted(editor.get());
        editor.reset();
    }

    //==============================================================================
    void run() override
    {
        StringArray args = getCommandLineParameterArray();
        File snapshot;

        if (const int i = args.indexOf("--snapshot"); i >= 0) { snapshot = File(args[i + 1]); args.removeRange(i, 2); }
        if (const int i = args.indexOf("--report");   i >= 0) { reportFile = File(args[i + 1]); reportFile.deleteFile(); args.removeRange(i, 2); }

        String serial;
        if (const int i = args.indexOf("--serial");   i >= 0) { serial = args[i + 1]; args.removeRange(i, 2); }

        // The same picture twice: turned by a flag in the file, and with its pixels really turned
        File turned, upright;
        if (const int i = args.indexOf("--turned");   i >= 0) { turned = File(args[i + 1]); upright = File(args[i + 2]); args.removeRange(i, 3); }

        auto dir = File::getSpecialLocation(File::tempDirectory).getChildFile(String::fromUTF8("Playlisted Test \xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d"));
        dir.createDirectory();

        WavAudioFormat wav;
        AiffAudioFormat aiff;
        Array<File> media { writeTone(dir, wav, "tone stereo.wav", 2, 6.0),
                            writeTone(dir, aiff, "tone mono.aiff", 1, 6.0) };

        testFormats();
        testScanDoesNotLaunch();
        testImport(media, snapshot);

        for (auto& f : media)            testPlayback(f);
        for (auto& a : args)             if (File::isAbsolutePath(a)) testPlayback(File(a));

       #if JUCE_MAC
        if (turned != File()) testTurnedVideo(turned, upright);
       #endif

        testTransport(media[0]);
        testTwoInstances(media[0]);
        testEngineCrash(media[0]);
        testStateRestore(media);
        testMissingFile(dir);
        testRegistration(media[0], serial);

        onMessageThread([&] { closeEditor(); processor.reset(); });
        dir.deleteRecursively();

        log(failures == 0 ? "ALL PASSED" : String(failures) + " FAILED");
        setApplicationReturnValue(failures == 0 ? 0 : 1);
        MessageManager::callAsync([] { quit(); });
    }

    void testFormats()
    {
        log("Formats");
        for (auto* n : { "a.wav", "a.AIFF", "a.aif", "a.Mp3", "a.m4a", "a.mp4", "a.mov", "a.flac" })
            check(MediaFormats::isSupported(File::getSpecialLocation(File::tempDirectory).getChildFile(n)), String(n) + " accepted");
        check(!MediaFormats::isSupported(File::getSpecialLocation(File::tempDirectory).getChildFile("a.txt")), "a.txt refused");
    }

    void testScanDoesNotLaunch()
    {
        log("Plugin scan");
        makeProcessorAndEditor(false);
        Thread::sleep(1500);
        runHost(0.1);
        bool playing = true, problem = true;
        onMessageThread([&] { playing = engine().getMediaPlayer().isWindowOpen(); problem = engine().getProblemDescription().isNotEmpty(); });
        check(!playing && !problem, "constructing the plugin does not start the engine");
    }

    void testImport(const Array<File>& media, const File& snapshot)
    {
        log("Import");
        makeProcessorAndEditor(true);

        MainComponent* main = nullptr;
        onMessageThread([&]
        {
            for (auto* c : editor->getChildren())
                if (auto* m = dynamic_cast<MainComponent*>(c)) main = m;
        });

        if (!check(main != nullptr, "main component found")) return;

       #if JUCE_MAC
        Component* addButton = nullptr;
        onMessageThread([&] { addButton = findButton(*editor, "Add Media Files"); });
        check(addButton != nullptr, "Add Media Files button found");

        if (addButton != nullptr)
        {
            onMessageThread([&] { static_cast<TextButton*>(addButton)->triggerClick(); });

            int state = -1;
            for (int i = 0; i < 100 && state < 0; ++i)
            {
                Thread::sleep(100);
                onMessageThread([&] { state = probeOpenPanelCanChooseFiles(); });
            }

            check(state >= 0, "Add Media Files opens the macOS file panel");
            check(state == 1, "the macOS file panel allows choosing files");
            onMessageThread([] { closeOpenPanels(); });
            Thread::sleep(500);
        }
       #endif

        StringArray paths;
        for (auto& f : media) paths.add(f.getFullPathName());

        bool interested = false;
        size_t count = 0;
        int active = -1;

        onMessageThread([&]
        {
            interested = main->isInterestedInFileDrag(paths);
            main->fileDragEnter(paths, 10, 10);
            main->filesDropped(paths, 10, 10);
            count = engine().getPlaylist().size();
            active = engine().getActiveTrackIndex();
        });

        check(interested, "file drag accepted");
        check(count == (size_t)media.size(), "dropped files are in the playlist (" + String((int)count) + ")");
        check(active == 0, "first track selected");
        check(waitUntil(20000, [&] { return engine().getMediaPlayer().getLengthMs() > 5000 || isVlc; }), "engine started and loaded the track");

        Thread::sleep(1000);

        if (snapshot != File())
            onMessageThread([&]
            {
                auto image = editor->createComponentSnapshot(editor->getLocalBounds());
                snapshot.deleteFile();
                FileOutputStream out(snapshot);
                PNGImageFormat().writeImageToStream(image, out);
            });
    }

    void testPlayback(const File& file)
    {
        log("Playback: " + file.getFileName());

        onMessageThread([&]
        {
            PlaylistItem item;
            item.filePath = file.getFullPathName();
            engine().loadTrack(item);
            engine().play();
        });

        if (!check(waitUntil(20000, [&] { return engine().getMediaPlayer().isPlaying(); }), "starts playing"))
        {
            onMessageThread([&] { log("        " + engine().getProblemDescription()); });
            return;
        }

        runHost(1.0); // let it settle

        float pos1 = 0, pos2 = 0;
        int64 length = 0;
        Capture c;
        onMessageThread([&] { pos1 = engine().getMediaPlayer().getPosition(); });
        runHost(2.0, &c);
        onMessageThread([&] { pos2 = engine().getMediaPlayer().getPosition(); length = engine().getMediaPlayer().getLengthMs(); });

        const auto rms = rmsOf(c.left);
        const auto freq = frequencyOf(c.left);
        const auto advanced = (pos2 - pos1) * (double)length / 1000.0;

        check(rms > 0.25f && rms < 0.45f, "audio level " + String(rms, 3));
        check(std::abs(freq - 440.0) < 8.0, "pitch " + String(freq, 1) + " Hz");
        check(biggestStep(c.left) < 0.1f, "no gaps or skips (step " + String(biggestStep(c.left), 3) + ")");
        check(std::abs(advanced - 2.0) < 0.4, "advances in real time: " + String(advanced, 2) + " s in 2 s");

        onMessageThread([&] { engine().stopAllPlayback(); });
        runHost(0.3);
        Capture silence;
        runHost(0.3, &silence);
        check(rmsOf(silence.left) < 0.001f, "silent after stop");
    }

   #if JUCE_MAC
    // Asks the Mac player itself for its picture: what the engine draws can't be seen from here
    Image firstPictureOf(const File& file)
    {
        std::unique_ptr<NativeMediaPlayer_Apple> player;
        Image picture;

        onMessageThread([&]
        {
            player = std::make_unique<NativeMediaPlayer_Apple>();
            player->prepareToPlay(512, hostRate);
            player->loadFile(file.getFullPathName());
        });

        waitUntil(20000, [&] { picture = player->getCurrentVideoFrame(); return picture.isValid(); });
        onMessageThread([&] { player.reset(); });
        return picture;
    }

    void testTurnedVideo(const File& turned, const File& upright)
    {
        log("Turned video");
        const auto a = firstPictureOf(turned);
        const auto b = firstPictureOf(upright);

        if (!check(a.isValid() && b.isValid(), "both videos give a picture")) return;

        const auto size = [](const Image& i) { return String(i.getWidth()) + "x" + String(i.getHeight()); };
        check(b.getHeight() > b.getWidth(), "the upright video is a portrait one: " + size(b));

        if (!check(a.getBounds() == b.getBounds(), "the turned video comes out in the same shape: " + size(a))) return;

        double difference = 0.0;
        int points = 0;

        for (int y = 2; y < a.getHeight(); y += 5)
            for (int x = 2; x < a.getWidth(); x += 5, ++points)
            {
                const auto p = a.getPixelAt(x, y), q = b.getPixelAt(x, y);
                difference += std::abs(p.getRed() - q.getRed()) + std::abs(p.getGreen() - q.getGreen()) + std::abs(p.getBlue() - q.getBlue());
            }

        difference /= 3.0 * points;
        check(difference < 15.0, "and shows the same picture, the right way up (difference " + String(difference, 1) + " of 255)");
    }
   #endif

    void testTransport(const File& file)
    {
        log("Transport");

        onMessageThread([&]
        {
            PlaylistItem item;
            item.filePath = file.getFullPathName();
            engine().loadTrack(item);
            engine().play();
        });

        check(waitUntil(5000, [&] { return engine().getMediaPlayer().isPlaying(); }), "playing");
        runHost(0.5);

        onMessageThread([&] { engine().getMediaPlayer().setPosition(0.5f); });
        runHost(0.5);
        float pos = 0;
        onMessageThread([&] { pos = engine().getMediaPlayer().getPosition(); });
        check(pos > 0.45f && pos < 0.75f, "seek to 50% -> " + String(pos, 2));

        pendingMidi.addEvent(MidiMessage::noteOn(1, 15, 1.0f), 0);
        runHost(0.5);
        bool playing = true;
        onMessageThread([&] { playing = engine().getMediaPlayer().isPlaying(); });
        check(!playing, "MIDI note 15 pauses");

        pendingMidi.addEvent(MidiMessage::noteOn(1, 15, 1.0f), 0);
        runHost(0.5);
        onMessageThread([&] { playing = engine().getMediaPlayer().isPlaying(); });
        check(playing, "MIDI note 15 resumes");

        onMessageThread([&] { engine().getMediaPlayer().setPosition(0.1f); engine().setTrackRate(2.0f); });
        runHost(0.5);
        float a = 0, b = 0;
        int64 length = 0;
        onMessageThread([&] { a = engine().getMediaPlayer().getPosition(); });
        runHost(1.0);
        onMessageThread([&] { b = engine().getMediaPlayer().getPosition(); length = engine().getMediaPlayer().getLengthMs(); });
        const auto speed = (b - a) * (double)length / 1000.0;
        check(speed > 1.5 && speed < 2.5, "rate 2.0 plays at " + String(speed, 2) + "x");

        onMessageThread([&] { engine().setTrackRate(1.0f); engine().getMediaPlayer().setPosition(0.95f); });
        bool finished = false;
        for (int i = 0; i < 30 && !finished; ++i)
        {
            runHost(0.1);
            onMessageThread([&] { finished = engine().getMediaPlayer().hasFinished(); });
        }
        check(finished, "reports the end of the track");

        pendingMidi.addEvent(MidiMessage::noteOn(1, 16, 1.0f), 0);
        runHost(0.5);
        onMessageThread([&] { playing = engine().getMediaPlayer().isPlaying(); });
        check(!playing, "MIDI note 16 stops");
    }

    void testTwoInstances(const File& file)
    {
        log("Two instances");

        std::unique_ptr<PlaylistedAudioProcessor> second;

        onMessageThread([&]
        {
            PlaylistItem item;
            item.filePath = file.getFullPathName();
            engine().loadTrack(item);
            engine().play();

            second = std::make_unique<PlaylistedAudioProcessor>();
            second->prepareToPlay(hostRate, 512);
            second->getAudioEngine().ensureEngineRunning();
        });

        check(waitUntil(20000, [&] { return second->getAudioEngine().getMediaPlayer().isWindowOpen(); }), "second instance has its own engine");

        bool secondPlaying = true;
        onMessageThread([&] { secondPlaying = second->getAudioEngine().getMediaPlayer().isPlaying(); second.reset(); });
        check(!secondPlaying, "second instance is independent");

        onMessageThread([&] { engine().getMediaPlayer().setPosition(0.1f); });
        runHost(0.5);
        bool stillPlaying = false;
        onMessageThread([&] { stillPlaying = engine().getMediaPlayer().isPlaying(); });
        check(stillPlaying, "closing the second instance leaves the first playing");
    }

    void testEngineCrash(const File& file)
    {
        log("Engine crash");

        onMessageThread([&]
        {
            PlaylistItem item;
            item.filePath = file.getFullPathName();
            engine().loadTrack(item);
        });
        Thread::sleep(500);

       #if JUCE_WINDOWS
        ChildProcess killer;
        killer.start("taskkill /F /IM PlaylistedEngine.exe");
       #else
        ChildProcess killer;
        killer.start("killall -9 PlaylistedEngine");
       #endif
        killer.waitForProcessToFinish(5000);

        check(waitUntil(10000, [&] { return !engine().getMediaPlayer().isWindowOpen(); }), "crash noticed");
        check(waitUntil(20000, [&] { return engine().getMediaPlayer().isWindowOpen(); }), "engine restarted");
        Thread::sleep(500);
        onMessageThread([&] { engine().play(); });
        check(waitUntil(10000, [&] { return engine().getMediaPlayer().isPlaying(); }), "the track was reloaded and plays");
        onMessageThread([&] { engine().stopAllPlayback(); });
    }

    void testStateRestore(const Array<File>& media)
    {
        log("State restore");

        MemoryBlock state;
        onMessageThread([&]
        {
            engine().getPlaylist().clear();
            for (auto& f : media)
            {
                PlaylistItem item;
                item.filePath = f.getFullPathName();
                item.title = f.getFileNameWithoutExtension();
                engine().getPlaylist().push_back(item);
            }
            engine().setActiveTrackIndex(1);
            processor->getStateInformation(state);

            // Same size, editor open: the banners must not keep referring to the old items
            processor->setStateInformation(state.getData(), (int)state.getSize());
            editor->createComponentSnapshot(editor->getLocalBounds());
        });

        int active = -1;
        size_t count = 0;
        onMessageThread([&] { active = engine().getActiveTrackIndex(); count = engine().getPlaylist().size(); });
        check(count == (size_t)media.size() && active == 1, "playlist and active track restored with the editor open");

        // From another thread
        processor->setStateInformation(state.getData(), (int)state.getSize());
        MemoryBlock again;
        processor->getStateInformation(again);
        check(again.getSize() > 0, "state set from a background thread can be read back");
        Thread::sleep(300);

        // New instance, restored before its engine exists, editor never opened
        onMessageThread([&] { closeEditor(); processor.reset(); });
        makeProcessorAndEditor(false);
        onMessageThread([&] { processor->setStateInformation(state.getData(), (int)state.getSize()); engine().play(); });
        check(waitUntil(20000, [&] { return engine().getMediaPlayer().isPlaying(); }), "restored project plays, though play was pressed before the engine was up");
        onMessageThread([&] { engine().stopAllPlayback(); });
    }

    void testMissingFile(const File& dir)
    {
       #if ! JUCE_WINDOWS // VLC opens media lazily, so it can't tell at load time
        log("Missing file");
        onMessageThread([&]
        {
            PlaylistItem item;
            item.filePath = dir.getChildFile("not there.wav").getFullPathName();
            engine().loadTrack(item);
        });
        check(waitUntil(5000, [&] { return engine().getProblemDescription().startsWith("Cannot play"); }), "user is told");
       #else
        ignoreUnused(dir);
       #endif
    }

    // The user's own licence is put back whatever happens here
    struct LicenceFileGuard
    {
        LicenceFileGuard()  { existed = file.loadFileAsData(content) && file.existsAsFile(); file.deleteFile(); }
        ~LicenceFileGuard() { file.deleteFile(); if (existed) file.replaceWithData(content.getData(), content.getSize()); }

        File file = File::getSpecialLocation(File::userApplicationDataDirectory).getChildFile("Playlisted").getChildFile("license.key");
        MemoryBlock content;
        bool existed = false;
    };

    void testRegistration(const File& media, const String& serial)
    {
        log("Registration");
        auto& reg = RegistrationManager::getInstance();
        LicenceFileGuard guard;

        auto reload = [&] { reg.checkRegistration(); return reg.isProMode(); };
        check(!reload(), "no licence file: not registered");

        const int id = reg.getMachineIDString().getIntValue();
        check(id > 0, "machine has an ID");

       #if JUCE_MAC
        check(id != 41388, "the ID is not the one all Macs used to share");

        ChildProcess ioreg;
        if (check(ioreg.start(StringArray { "/usr/sbin/ioreg", "-rd1", "-c", "IOPlatformExpertDevice" }), "ioreg runs"))
        {
            const auto uuid = ioreg.readAllProcessOutput().fromFirstOccurrenceOf("IOPlatformUUID\" = \"", false, false)
                                   .upToFirstOccurrenceOf("\"", false, false).removeCharacters("-").toUpperCase();
            check(uuid.length() == 32 && Licence::idFromHardware(uuid.toRawUTF8()) == id, "the ID comes from this Mac's hardware UUID");
        }
       #endif

        for (auto* wrong : { "", "0", "1", "12345678901234567890", "abc", "-1", "0x10", "....", "1 OR 1" })
            check(!reg.tryRegister(wrong) && !reg.isProMode(), "refuses \"" + String(wrong) + "\"");

        check(!guard.file.existsAsFile(), "a refused serial writes nothing");

        // A project with more tracks than free mode allows, saved by a registered user
        auto fill = [&]
        {
            onMessageThread([&]
            {
                engine().stopAllPlayback();
                engine().getPlaylist().clear();
                for (int i = 0; i < 5; ++i)
                {
                    PlaylistItem item;
                    item.filePath = media.getFullPathName();
                    engine().getPlaylist().push_back(item);
                }
                engine().setActiveTrackIndex(4);
            });
        };

        auto playsTrack = [&](size_t index)
        {
            onMessageThread([&] { engine().stopAllPlayback(); });
            runHost(0.3);
            onMessageThread([&] { engine().loadTrack(engine().getPlaylist()[index]); engine().play(); });
            return waitUntil(3000, [&] { return engine().getMediaPlayer().isPlaying(); });
        };

        auto activeAfterRestore = [&]
        {
            MemoryBlock state;
            int active = -1;
            size_t count = 0;
            onMessageThread([&]
            {
                processor->getStateInformation(state);
                processor->setStateInformation(state.getData(), (int)state.getSize());
                active = engine().getActiveTrackIndex();
                count = engine().getPlaylist().size();
            });
            return count == 5 ? active : -100;
        };

        fill();
        check(activeAfterRestore() == 0, "free: restored project keeps its tracks but starts on an allowed one");
        check(playsTrack(2), "free: track 3 plays");
        check(!playsTrack(3), "free: track 4 does not");
        check(playsTrack(0), "free: an allowed track still plays afterwards");

        onMessageThread([&] { engine().unloadTrack(); });
        runHost(0.5);
        pendingMidi.addEvent(MidiMessage::noteOn(1, 15, 1.0f), 0);
        runHost(1.0);
        check(!engine().getMediaPlayer().isPlaying(), "nothing loaded: MIDI play does nothing");

        if (serial.isEmpty()) { log("        (no --serial: the registered half is skipped)"); return; }

        check(!reg.tryRegister(String(serial.getLargeIntValue() + 1)) && !reg.tryRegister(String(serial.getLargeIntValue() - 1)), "refuses neighbouring serials");
        check(reg.tryRegister("  " + serial.substring(0, 2) + " " + serial.substring(2) + String::fromUTF8("\xc2\xa0\r\n")), "accepts the serial, pasted with stray spaces");
        check(reg.isProMode(), "registered at once");
        check(reload(), "still registered after a restart");

        fill();
        check(activeAfterRestore() == 4, "registered: project restored on track 5");
        check(playsTrack(4), "registered: track 5 plays");

        guard.file.replaceWithText(String(serial.getLargeIntValue() + 100));
        check(!reload(), "another machine's licence file does nothing");
        check(!playsTrack(4), "and the limit is back");

        guard.file.replaceWithText(String::repeatedString("9", 100000));
        check(!reload(), "garbage licence file does nothing");

        guard.file.replaceWithText(serial + "\r\n");
        check(reload(), "licence file from an earlier version still works");

        { // a licensed session must not need the plugin window
            guard.file.replaceWithText("1");
            reload();
            guard.file.replaceWithText(serial);
            onMessageThread([&] { closeEditor(); processor.reset(); });
            makeProcessorAndEditor(false);
            check(reg.isProMode(), "licence is checked without opening the window");
        }

        onMessageThread([&] { engine().stopAllPlayback(); });
    }

    //==============================================================================
    std::unique_ptr<PlaylistedAudioProcessor> processor;
    std::unique_ptr<AudioProcessorEditor> editor;
    MidiBuffer pendingMidi;
    File reportFile;
    int failures = 0;
};

START_JUCE_APPLICATION(TestApp)
