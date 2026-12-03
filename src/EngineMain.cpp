/*
  ==============================================================================

    EngineMain.cpp
    Playlisted2 Engine (Standalone Process)
    
    SINGLE DECK ARCHITECTURE - CROSS PLATFORM (Win/Mac)
    - Windows: Uses VLCMediaPlayer_Desktop (Direct HWND Rendering)
    - macOS: Uses NativeMediaPlayer_Apple (AVFoundation Image Extraction)
    
    Started by the plugin as:  PlaylistedEngine --ipc <session file>
    One engine per plugin instance; it quits when that plugin stops beating.

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_opengl/juce_opengl.h>
#include "IPC/SharedMemoryManager.h"
#include <fstream>


// --- PLATFORM INCLUDES ---
#if JUCE_WINDOWS
    #include "engine/VLCMediaPlayer_Desktop.h"
    using PlatformPlayer = VLCMediaPlayer_Desktop;
#elif JUCE_MAC
    #include "engine/NativeMediaPlayer_Apple.h"
    using PlatformPlayer = NativeMediaPlayer_Apple;
    void keepProcessResponsive();
#endif

// Never on the Desktop: that makes macOS ask the user for permission, and clutters it
static void logEngine(const juce::String& text)
{
    static const auto logFile = []
    {
        auto dir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                       .getChildFile("Playlisted").getChildFile("Logs");
        dir.createDirectory();

        auto f = dir.getChildFile("Playlisted_Engine_Log.txt");
        if (f.getSize() > 1024 * 1024) f.deleteFile();
        return f;
    }();

   #if JUCE_WINDOWS
    std::ofstream stream(logFile.getFullPathName().toWideCharPointer(), std::ios::app);
   #else
    std::ofstream stream(logFile.getFullPathName().toStdString(), std::ios::app);
   #endif

    if (stream.is_open())
        stream << "[" << juce::Time::getCurrentTime().toString(true, true, true, true).toStdString() << "] "
               << text.toStdString() << std::endl;
}

// ==============================================================================
// VIDEO COMPONENT (Handles Drawing)
// ==============================================================================
#if JUCE_MAC

// macOS: OpenGL-accelerated video rendering
class VideoComponent : public juce::Component, 
                       private juce::Timer,
                       private juce::OpenGLRenderer
{
public:
    VideoComponent() 
    { 
        setOpaque(true);
        
        // Attach OpenGL context to this component
        glContext.setRenderer(this);
        glContext.setContinuousRepainting(false); // We control repainting via timer
        glContext.setComponentPaintingEnabled(false); // We handle all rendering in GL
        glContext.attachTo(*this);
        
        logEngine("VideoComponent: OpenGL context attached");
    }
    
    ~VideoComponent() override
    {
        glContext.detach();
    }

    void setPlayer(PlatformPlayer* p) 
    { 
        player = p; 
        startTimerHz(30); 
    }

    void timerCallback() override 
    {
        if (player == nullptr) return;

        // Also while paused or stopped: a seek must still move the picture
        auto newFrame = player->getCurrentVideoFrame();

        if (newFrame.getPixelData().get() == shownFrame.getPixelData().get())
        {
            if (++idleTicks % 15 == 0) glContext.triggerRepaint(); // window resized, shown again...
            return;
        }

        shownFrame = newFrame;

        {
            const juce::ScopedLock sl(frameLock);
            pendingFrame = newFrame;
            hasNewFrame = true;
        }

        glContext.triggerRepaint();
    }
    
    // --- OpenGLRenderer callbacks ---
    
    void newOpenGLContextCreated() override
    {
        logEngine("VideoComponent: OpenGL context created");
        textureID = 0;
        textureWidth = 0;
        textureHeight = 0;
    }
    
    void openGLContextClosing() override
    {
        logEngine("VideoComponent: OpenGL context closing");
        if (textureID != 0)
        {
            juce::gl::glDeleteTextures(1, &textureID);
            textureID = 0;
        }
    }
    
    void renderOpenGL() override
    {
        using namespace juce::gl;
        
        // Check for new frame and upload to texture
        juce::Image frameToUpload;
        bool frameChanged = false;
        {
            const juce::ScopedLock sl(frameLock);
            if (hasNewFrame)
            {
                frameToUpload = pendingFrame;
                hasNewFrame = false;
                frameChanged = true;
            }
        }
        
        if (frameToUpload.isValid())
        {
            uploadTexture(frameToUpload);
        }
        else if (frameChanged && textureID != 0)
        {
            // Nothing to show any more (audio file loaded): back to black
            glDeleteTextures(1, &textureID);
            textureID = 0;
        }
        
        // Get actual pixel dimensions (retina-aware)
        const float scale = (float)glContext.getRenderingScale();
        const int viewW = (int)(getWidth() * scale);
        const int viewH = (int)(getHeight() * scale);
        
        glViewport(0, 0, viewW, viewH);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        
        if (textureID != 0 && textureWidth > 0 && textureHeight > 0)
        {
            // Calculate aspect-ratio-correct quad
            float srcAspect = (float)textureWidth / (float)textureHeight;
            float dstAspect = (float)viewW / (float)viewH;
            
            float quadX, quadY, quadW, quadH;
            if (srcAspect > dstAspect)
            {
                // Video is wider — letterbox top/bottom
                quadW = (float)viewW;
                quadH = quadW / srcAspect;
                quadX = 0.0f;
                quadY = ((float)viewH - quadH) * 0.5f;
            }
            else
            {
                // Video is taller — pillarbox left/right
                quadH = (float)viewH;
                quadW = quadH * srcAspect;
                quadX = ((float)viewW - quadW) * 0.5f;
                quadY = 0.0f;
            }
            
            // Convert to GL normalized coordinates (-1 to 1)
            float left   = (quadX / (float)viewW) * 2.0f - 1.0f;
            float right  = ((quadX + quadW) / (float)viewW) * 2.0f - 1.0f;
            float bottom = (quadY / (float)viewH) * 2.0f - 1.0f;
            float top    = ((quadY + quadH) / (float)viewH) * 2.0f - 1.0f;
            
            // Draw textured quad using fixed-function pipeline
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, textureID);
            
            glBegin(GL_QUADS);
                glTexCoord2f(0.0f, 0.0f); glVertex2f(left,  top);
                glTexCoord2f(1.0f, 0.0f); glVertex2f(right, top);
                glTexCoord2f(1.0f, 1.0f); glVertex2f(right, bottom);
                glTexCoord2f(0.0f, 1.0f); glVertex2f(left,  bottom);
            glEnd();
            
            glBindTexture(GL_TEXTURE_2D, 0);
            glDisable(GL_TEXTURE_2D);
        }
        else
        {
            // No texture — black screen is already cleared above
            // Could draw text here but keeping it simple
        }
    }
    
    void resized() override { glContext.triggerRepaint(); }

    // Fallback paint — only called if OpenGL fails to attach
    void paint(juce::Graphics& g) override 
    { 
        g.fillAll(juce::Colours::black);
        g.setColour(juce::Colours::grey);
        g.setFont(16.0f);
        g.drawText("Playlisted2 Video Output", getLocalBounds(), juce::Justification::centred);
    }

private:
    void uploadTexture(const juce::Image& image)
    {
        using namespace juce::gl;
        
        // Convert to ARGB format for GL upload
        juce::Image argbImage = image.convertedToFormat(juce::Image::ARGB);
        juce::Image::BitmapData bitmapData(argbImage, juce::Image::BitmapData::readOnly);
        
        int w = argbImage.getWidth();
        int h = argbImage.getHeight();
        
        // Create or resize texture if dimensions changed
        if (textureID == 0 || w != textureWidth || h != textureHeight)
        {
            if (textureID != 0)
                glDeleteTextures(1, &textureID);
            
            glGenTextures(1, &textureID);
            glBindTexture(GL_TEXTURE_2D, textureID);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, nullptr);
            
            textureWidth = w;
            textureHeight = h;
            
            logEngine("VideoComponent: Created GL texture " + juce::String(w) + "x" + juce::String(h));
        }
        else
        {
            glBindTexture(GL_TEXTURE_2D, textureID);
        }
        
        // Upload pixel data row by row (handles stride/padding differences)
        for (int y = 0; y < h; ++y)
        {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, w, 1, 
                           GL_BGRA_EXT, GL_UNSIGNED_BYTE, 
                           bitmapData.getLinePointer(y));
        }
        
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    
    juce::OpenGLContext glContext;
    juce::CriticalSection frameLock;
    juce::Image pendingFrame;
    juce::Image shownFrame; // message thread
    int idleTicks = 0;
    bool hasNewFrame = false;
    
    GLuint textureID = 0;
    int textureWidth = 0;
    int textureHeight = 0;
    
    PlatformPlayer* player = nullptr;
};

#else

// Windows: VLC renders directly to HWND — no OpenGL needed
class VideoComponent : public juce::Component, private juce::Timer
{
public:
    VideoComponent() { setOpaque(true); }
    
    void paint(juce::Graphics& g) override { g.fillAll(juce::Colours::black); }
    void timerCallback() override {}
};

#endif

// ==============================================================================
// VIDEO WINDOW
// ==============================================================================
class VideoWindow : public juce::DocumentWindow
{
public:
    VideoWindow() 
        : DocumentWindow("Playlisted2 Video Output", juce::Colours::black, DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar(true);
        videoComp = new VideoComponent();
        setContentOwned(videoComp, true);
        setResizable(true, true);
        setAlwaysOnTop(true);
        centreWithSize(640, 360);
        
        setVisible(true);
        toFront(true);
        
        logEngine("VideoWindow created and set visible");
    }
    
    void* getNativeHandle()
    {
        if (auto* peer = getPeer())
            return peer->getNativeHandle();
        return nullptr;
    }
    
    void bindPlayer(PlatformPlayer* player)
    {
        #if JUCE_MAC
        if (videoComp) 
        {
            videoComp->setPlayer(player);
            logEngine("VideoWindow: Player bound to VideoComponent (OpenGL)");
        }
        #else
        juce::ignoreUnused(player);
        #endif
    }
    
    void closeButtonPressed() override { 
        setVisible(false);
    }

    void visibilityChanged() override
    {
        juce::DocumentWindow::visibilityChanged();
        if (onVisibilityChange) onVisibilityChange(isVisible());
    }

    std::function<void(bool)> onVisibilityChange;

private:
    VideoComponent* videoComp = nullptr;
};

// ==============================================================================
// SINGLE DECK CLASS (WRAPPER)
// FIX: Added reconfigureSampleRate() to sync with DAW sample rate from IPC.
// ==============================================================================
class SingleDeckPlayer
{
public:
    SingleDeckPlayer()
    {
        player.prepareToPlay(512, 44100.0);
    }

    void setVideoWindow(VideoWindow* win)
    {
        window = win;
        
        #if JUCE_WINDOWS
            if (window && window->getNativeHandle()) 
                player.setWindowHandle(window->getNativeHandle());
        #elif JUCE_MAC
            if (window)
                window->bindPlayer(&player);
        #endif
    }

    // FIX: Called by the pump loop when DAW sample rate changes
    void reconfigureSampleRate(int newRate)
    {
        if (newRate == currentSampleRate || newRate < 8000) return;
        
        currentSampleRate = newRate;
        logEngine("SingleDeckPlayer: Reconfiguring to DAW sample rate: " + juce::String(newRate));
        player.prepareToPlay(512, (double)newRate);
    }
    
    int getCurrentSampleRate() const { return currentSampleRate; }

    bool load(const juce::String& path, float vol, float rate)
    {
        player.stop();
        
        #if JUCE_WINDOWS
        if (window && window->getNativeHandle()) 
            player.setWindowHandle(window->getNativeHandle());
        #endif

        logEngine("SingleDeckPlayer: Loading file: " + path);
        
        bool loaded = player.loadFile(path);
        if (loaded)
        {
            player.setVolume(vol);
            player.setRate(rate);
            logEngine("SingleDeckPlayer: File loaded successfully");
        }
        else
        {
            logEngine("SingleDeckPlayer: FAILED to load file!");
        }

        return loaded;
    }

    void unload()
    {
        player.stop();
        player.unload();
    }

    void play() { player.play(); }
    void pause() { player.pause(); }
    void stop() { player.stop(); }

    bool isPlaying() { return player.isPlaying(); }
    bool hasFinished() { return player.hasFinished(); }
    float getPosition() { return player.getPosition(); }
    int64_t getLengthMs() { return player.getLengthMs(); }
    
    void setVolume(float v) { player.setVolume(v); }
    void setRate(float r) { player.setRate(r); }
    void setPosition(float p) { player.setPosition(p); }
    
    // The audio pump. VLC (Windows) delivers audio at its own pace, so whatever it has produced is
    // passed on. The Apple player produces audio as fast as it is asked to, so it must only be asked
    // to keep the ring topped up - otherwise it races through the file.
    void pumpAudio(SharedMemoryManager& ipc, juce::AudioBuffer<float>& temp)
    {
        const int blockSize = temp.getNumSamples();
        juce::AudioSourceChannelInfo info(&temp, 0, blockSize);

       #if JUCE_WINDOWS
        if (player.getNumAudioSamplesAvailable() >= blockSize)
        {
            temp.clear();
            player.getNextAudioBlock(info);
            ipc.pushAudio(temp.getArrayOfReadPointers(), 2, blockSize);
        }
       #else
        const int target = juce::jlimit(4096, 32768, ipc.getDawBlockSize() * 3);

        while (player.isPlaying() && ipc.getNumFramesQueued() < target)
        {
            temp.clear();
            player.getNextAudioBlock(info);
            if (!ipc.pushAudio(temp.getArrayOfReadPointers(), 2, blockSize)) break;
        }

        player.setOutputLatencySeconds((double)ipc.getNumFramesQueued() / (double)currentSampleRate);
       #endif
    }

private:
    PlatformPlayer player;
    VideoWindow* window = nullptr;
    int currentSampleRate = 44100;
};

// ==============================================================================
// APPLICATION MAIN
// ==============================================================================
class PlaylistedEngineApplication : public juce::JUCEApplication, public juce::Thread
{
public:
    PlaylistedEngineApplication() : Thread("AudioPumpThread") {}

    const juce::String getApplicationName() override       { return "PlaylistedEngine"; }
    const juce::String getApplicationVersion() override    { return PLAYLISTED_VERSION; }
    bool moreThanOneInstanceAllowed() override             { return true; } // one per plugin instance
    
    void initialise(const juce::String&) override
    {
        logEngine("=== Engine Process Started ===");

        const auto args = getCommandLineParameterArray();
        const auto sessionPath = args[args.indexOf(IPCConfig::CommandLineFlag) + 1].unquoted();

        if (!args.contains(IPCConfig::CommandLineFlag)
            || !juce::File::isAbsolutePath(sessionPath)
            || !ipc.openSession(juce::File(sessionPath)))
        {
            logEngine("FATAL: no usable IPC session: " + sessionPath);
            setApplicationReturnValue(1);
            quit();
            return;
        }

       #if JUCE_MAC
        keepProcessResponsive();
       #endif

        const int dawRate = ipc.getDawSampleRate();
        logEngine("DAW sample rate from IPC: " + juce::String(dawRate));

        // Create video window on message thread
        videoWin = std::make_unique<VideoWindow>();
        videoWin->onVisibilityChange = [this](bool visible) { videoWinVisible = visible; };
        videoWinVisible = videoWin->isVisible();
        videoWin->toFront(true);
        
        logEngine("VideoWindow created, binding player...");
        
        // FIX: Configure player with DAW sample rate before binding
        player.reconfigureSampleRate(dawRate);
        player.setVideoWindow(videoWin.get());

        logEngine("Starting audio pump thread...");
        startThread(juce::Thread::Priority::highest);
        ipc.setEngineRunning(true);
        
        logEngine("Engine initialization complete");
    }

    void shutdown() override
    {
        logEngine("Engine shutting down...");
        signalThreadShouldExit();
        stopThread(5000);
        ipc.setEngineRunning(false); // lets the plugin know it must start a new one
        player.setVideoWindow(nullptr);
        videoWin = nullptr;
        logEngine("Engine shutdown complete");
    }

    void run() override
    {
        juce::AudioBuffer<float> tempBuffer(2, 512);
        int counter = 0;

        const juce::uint32 heartbeatTimeoutMs = 15000;
        auto lastPluginBeat = ipc.getPluginHeartbeat();
        auto lastPluginBeatTime = juce::Time::getMillisecondCounter();

        auto playToggles = ipc.getPlayToggleCount();
        auto stops       = ipc.getStopCount();
        auto showWindows = ipc.getShowWindowCount();

        while (!threadShouldExit())
        {
            for (auto cmdJson = ipc.getNextCommand(); cmdJson.isNotEmpty(); cmdJson = ipc.getNextCommand())
                handleCommand(cmdJson);

            // --- MIDI triggers from the plugin's audio thread ---
            if (const auto n = ipc.getPlayToggleCount(); n != playToggles)
            {
                playToggles = n;
                if (player.isPlaying()) player.pause(); else player.play();
            }

            if (const auto n = ipc.getStopCount(); n != stops)
            {
                stops = n;
                stopPlayer();
            }

            if (const auto n = ipc.getShowWindowCount(); n != showWindows)
            {
                showWindows = n;
                showVideoWindow();
            }

            player.pumpAudio(ipc, tempBuffer);

            if (counter % 8 == 0)
            {
                ipc.beatEngine();
                publishStatus();
            }

            if (counter % 500 == 0)
            {
                player.reconfigureSampleRate(ipc.getDawSampleRate()); // does nothing if unchanged

                const auto beat = ipc.getPluginHeartbeat();
                const auto now = juce::Time::getMillisecondCounter();

                if (beat != lastPluginBeat)
                {
                    lastPluginBeat = beat;
                    lastPluginBeatTime = now;
                }
                else if (now - lastPluginBeatTime > heartbeatTimeoutMs)
                {
                    logEngine("WATCHDOG: the plugin stopped responding. Quitting engine.");
                    juce::MessageManager::callAsync([this] { quit(); });
                    return;
                }
            }

            ++counter;
            wait(1);
        }
    }

private:
    void handleCommand(const juce::String& json)
    {
        auto var = juce::JSON::parse(json);
        if (!var.isObject()) return;
        juce::String type = var["type"];
        
        if (type == "load") {
            const juce::String path = var["path"];
            const float vol = var.hasProperty("vol") ? (float)var["vol"] : 1.0f;
            const float rate = var.hasProperty("speed") ? (float)var["speed"] : 1.0f;

            const bool ok = player.load(path, vol, rate);
            ipc.requestFlush();
            publishStatus();
            ipc.setLoadResult((uint32_t)(juce::int64)var["id"], ok);
            showVideoWindow(false);
        }
        else if (type == "unload") { player.unload(); ipc.requestFlush(); publishStatus(); }
        else if (type == "play")  { player.play(); }
        else if (type == "pause") { player.pause(); }
        else if (type == "stop")  { stopPlayer(); }
        else if (type == "seek")  { player.setPosition((float)var["pos"]); ipc.requestFlush(); }
        else if (type == "volume"){ player.setVolume((float)var["val"]); }
        else if (type == "rate")  { player.setRate((float)var["val"]); }
        else if (type == "show_window") { showVideoWindow(); }
        else if (type == "quit") {
            logEngine("Received quit command from plugin");
            juce::MessageManager::callAsync([this] { quit(); });
        }
    }

    void stopPlayer()
    {
        player.stop();
        ipc.requestFlush();
    }

    void publishStatus()
    {
        ipc.setEngineStatus(player.isPlaying(),
                            player.hasFinished(),
                            videoWinVisible.load(),
                            player.getPosition(),
                            player.getLengthMs());
    }

    void showVideoWindow(bool evenIfAlreadyVisible = true)
    {
        juce::MessageManager::callAsync([this, evenIfAlreadyVisible]
        {
            if (videoWin == nullptr || (videoWin->isVisible() && !evenIfAlreadyVisible)) return;

            if (videoWin->isMinimised()) videoWin->setMinimised(false);
            videoWin->setVisible(true);
            videoWin->toFront(true);
        });
    }

    SharedMemoryManager ipc { SharedMemoryManager::Mode::Engine_Server };
    SingleDeckPlayer player;
    std::unique_ptr<VideoWindow> videoWin;
    std::atomic<bool> videoWinVisible { false };
};
START_JUCE_APPLICATION(PlaylistedEngineApplication)
