/*
  ==============================================================================

    PlaylistComponent.cpp
    Playlisted2

  ==============================================================================
*/

#include "PlaylistComponent.h"
#include "MediaFormats.h"
#include "../RegistrationManager.h"

using namespace juce;

PlaylistComponent::PlaylistComponent(AudioEngine& engine, IOSettingsManager& settings)
    : audioEngine(engine), ioSettings(settings), playlist(engine.getPlaylist()) 
{
    addAndMakeVisible(headerLabel);
    headerLabel.setText("PLAYLIST", dontSendNotification);
    headerLabel.setFont(Font(18.0f, Font::bold));
    headerLabel.setColour(Label::textColourId, Colour(0xFFD4AF37));
    headerLabel.setJustificationType(Justification::centredLeft);

    addAndMakeVisible(autoPlayToggle);
    autoPlayToggle.setButtonText("Auto-Play");
    autoPlayToggle.setToggleState(true, dontSendNotification);
    autoPlayToggle.setColour(ToggleButton::textColourId, Colours::white);
    autoPlayToggle.setColour(ToggleButton::tickColourId, Colour(0xFFD4AF37));
    autoPlayToggle.onClick = [this] { autoPlayEnabled = autoPlayToggle.getToggleState(); };

    // --- BUTTON ROW INITIALIZATION (5 Buttons) ---
    
    // 1. Add Files
    addAndMakeVisible(addTrackButton);
    addTrackButton.setButtonText("Add Media Files");
    addTrackButton.setColour(TextButton::buttonColourId, Colour(0xFF404040));
    addTrackButton.onClick = [this] { browseForMedia(); };

    // 2. Clear
    addAndMakeVisible(clearButton);
    clearButton.setButtonText("Clear Playlist");
    clearButton.setColour(TextButton::buttonColourId, Colour(0xFF8B0000));
    clearButton.onClick = [this] { clearPlaylist(); };

    // 3. Save
    addAndMakeVisible(saveButton);
    saveButton.setButtonText("Save Playlist");
    saveButton.setColour(TextButton::buttonColourId, Colour(0xFF2A2A2A));
    saveButton.onClick = [this] { savePlaylist(); };

    // 4. Load
    addAndMakeVisible(loadButton);
    loadButton.setButtonText("Load Playlist");
    loadButton.setColour(TextButton::buttonColourId, Colour(0xFF2A2A2A));
    loadButton.onClick = [this] { loadPlaylist(); };

    // 5. Set Folder
    addAndMakeVisible(defaultFolderButton);
    defaultFolderButton.setButtonText("Set Playlist's Folder");
    defaultFolderButton.setColour(TextButton::buttonColourId, Colour(0xFF404040));
    defaultFolderButton.onClick = [this] { setDefaultFolder(); };

    addAndMakeVisible(viewport);
    viewport.setScrollBarsShown(true, false);
    viewport.setViewedComponent(&listContainer, false);

    rebuildList();
    
    audioEngine.onPlaylistReplaced = [this] { syncWithEngine(); };

    // [FIX] SMART RESTORE: Check if we have a persisted track index from the engine
    int savedIndex = audioEngine.getActiveTrackIndex();
    if (!playlist.empty())
    {
        if (savedIndex >= 0 && savedIndex < (int)playlist.size())
        {
            // Restore visual selection ONLY (Do NOT call selectTrack(index) because it triggers loadFile)
            currentTrackIndex = savedIndex;
            updateBannerVisuals();
            scrollToBanner(currentTrackIndex);
        }
        else
        {
            // First run or invalid state -> Default to 0 and load it
            currentTrackIndex = 0;
            selectTrack(0);
        }
    }

    startTimerHz(30);
}

PlaylistComponent::~PlaylistComponent()
{
    stopTimer();
    audioEngine.onPlaylistReplaced = nullptr;
    banners.clear();
}

// The host restored a state while the editor was open: every banner refers to a deleted item
void PlaylistComponent::syncWithEngine()
{
    waitingForTransition = false;
    finishDebounceCounter = 0;
    currentTrackIndex = audioEngine.getActiveTrackIndex();
    rebuildList();
    scrollToBanner(currentTrackIndex);
}

void PlaylistComponent::paint(Graphics& g)
{
    g.fillAll(Colour(0xFF222222));
}

void PlaylistComponent::resized()
{
    auto area = getLocalBounds().reduced(12);
    auto row1 = area.removeFromTop(35);
    headerLabel.setBounds(row1.removeFromLeft(120).reduced(5, 0));
    autoPlayToggle.setBounds(row1.removeFromRight(100).reduced(5, 0));

    // Button Row: 5 buttons evenly spaced
    auto row2 = area.removeFromTop(40);
    int numButtons = 5;
    int spacing = 4;
    int totalSpacing = (numButtons - 1) * spacing;
    int btnWidth = (row2.getWidth() - totalSpacing) / numButtons;

    addTrackButton.setBounds(row2.removeFromLeft(btnWidth));
    row2.removeFromLeft(spacing);
    clearButton.setBounds(row2.removeFromLeft(btnWidth));
    row2.removeFromLeft(spacing);
    saveButton.setBounds(row2.removeFromLeft(btnWidth));
    row2.removeFromLeft(spacing);
    loadButton.setBounds(row2.removeFromLeft(btnWidth));
    row2.removeFromLeft(spacing);
    defaultFolderButton.setBounds(row2.removeFromLeft(btnWidth));
    
    viewport.setBounds(area);
    rebuildList();
}

void PlaylistComponent::launchChooser(std::unique_ptr<FileChooser> newChooser, int flags,
                                      std::function<void(const FileChooser&)> onDone)
{
    chooser = std::move(newChooser);

    chooser->launchAsync(flags,
        [safeThis = SafePointer<PlaylistComponent>(this), onDone = std::move(onDone)](const FileChooser& fc)
        {
            if (safeThis != nullptr)
                onDone(fc);
        });
}

void PlaylistComponent::browseForMedia()
{
    File startDir = File::getSpecialLocation(File::userMusicDirectory);
    const String savedPath = ioSettings.getMediaFolder();

    if (File::isAbsolutePath(savedPath) && File(savedPath).isDirectory())
        startDir = File(savedPath);

    // canSelectFiles is mandatory. Windows ignores it, but macOS passes it straight to
    // NSOpenPanel.canChooseFiles: without it every file is greyed out and nothing can be imported.
    launchChooser(std::make_unique<FileChooser>("Select Media Files", startDir, MediaFormats::getWildcard(), true),
        FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles | FileBrowserComponent::canSelectMultipleItems,
        [this](const FileChooser& fc) { addFiles(fc.getResults()); });
}

void PlaylistComponent::setDefaultFolder()
{
    launchChooser(std::make_unique<FileChooser>("Choose Default Media Folder",
                                                File::getSpecialLocation(File::userMusicDirectory)),
        FileBrowserComponent::openMode | FileBrowserComponent::canSelectDirectories,
        [this](const FileChooser& fc) {
            auto result = fc.getResult();
            if (result.isDirectory()) {
                ioSettings.saveMediaFolder(result.getFullPathName());
                NativeMessageBox::showMessageBoxAsync(AlertWindow::InfoIcon, "Success",
                    "Default media folder set to:\n" + result.getFileName());
            }
        });
}

void PlaylistComponent::addFiles(const Array<File>& filesOrFolders)
{
    Array<File> files;
    StringArray unsupported;

    for (auto& f : filesOrFolders)
    {
        if (f.isDirectory())
        {
            auto children = f.findChildFiles(File::findFiles, true, MediaFormats::getWildcard());
            children.sort();
            files.addArray(children);
        }
        else if (MediaFormats::isSupported(f)) files.add(f);
        else                                   unsupported.add(f.getFileName());
    }

    if (files.isEmpty() && unsupported.isEmpty()) return;

    const bool wasEmpty = playlist.empty();
    int numOverLimit = 0;

    for (auto& f : files)
    {
        if (!RegistrationManager::getInstance().isTrackAllowed((int)playlist.size())) { ++numOverLimit; continue; }

        PlaylistItem item;
        item.filePath = f.getFullPathName();
        item.title = f.getFileNameWithoutExtension();
        playlist.push_back(item);
    }

    // push_back may have moved the items the banners refer to
    rebuildList();

    // Default Selection Logic: the first track ever added gets selected
    if (wasEmpty && !playlist.empty())
        selectTrack(0);

    if (!unsupported.isEmpty())
    {
        const int shown = jmin(10, unsupported.size());
        String names = unsupported.joinIntoString("\n", 0, shown);
        if (unsupported.size() > shown) names << "\n... and " << (unsupported.size() - shown) << " more";

        NativeMessageBox::showMessageBoxAsync(AlertWindow::WarningIcon, "Unsupported Files",
            "These files are not a supported media type:\n\n" + names);
    }

    if (numOverLimit > 0)
        showFreeModeMessage();
}

void PlaylistComponent::showFreeModeMessage()
{
    NativeMessageBox::showMessageBoxAsync(AlertWindow::InfoIcon, "Free Mode",
        "Free Mode is limited to " + String(RegistrationManager::freeTrackLimit)
            + " tracks maximum.\n\nPlease click 'REGISTER' to unlock Pro Mode and unlimited tracks.");
}

void PlaylistComponent::setDropHighlight(bool shouldHighlight)
{
    if (isDropHighlighted != shouldHighlight)
    {
        isDropHighlighted = shouldHighlight;
        repaint();
    }
}

void PlaylistComponent::paintOverChildren(Graphics& g)
{
    if (isDropHighlighted)
    {
        g.setColour(Colour(0xFFD4AF37).withAlpha(0.12f));
        g.fillRect(viewport.getBounds());
        g.setColour(Colour(0xFFD4AF37));
        g.drawRect(viewport.getBounds(), 2);
    }
    else if (playlist.empty())
    {
        g.setColour(Colours::grey);
        g.setFont(16.0f);
        g.drawText("Drop audio or video files here, or click \"Add Media Files\"",
                   viewport.getBounds(), Justification::centred, true);
    }
}

void PlaylistComponent::clearPlaylist()
{
    playlist.clear();
    banners.clear();
    currentTrackIndex = -1;
    audioEngine.setActiveTrackIndex(-1);
    // [FIX] Clear engine state too
    waitingForTransition = false;
    audioEngine.unloadTrack();
    rebuildList();
}

void PlaylistComponent::removeTrack(int index)
{
    if (index >= 0 && index < (int)playlist.size())
    {
        playlist.erase(playlist.begin() + index);

        if (currentTrackIndex == index) 
        {
            currentTrackIndex = -1;
            audioEngine.setActiveTrackIndex(-1);
            waitingForTransition = false;
            audioEngine.unloadTrack();
        }
        else if (currentTrackIndex > index)
        {
            currentTrackIndex--;
            audioEngine.setActiveTrackIndex(currentTrackIndex); // Sync decrement
        }
        rebuildList();
    }
}

void PlaylistComponent::selectTrack(int index)
{
    if (index < 0 || index >= (int)playlist.size()) return;
    if (!RegistrationManager::getInstance().isTrackAllowed(index)) return;
    
    currentTrackIndex = index;
    audioEngine.setActiveTrackIndex(index);
    // [FIX] Persist selection to Engine
    
    waitingForTransition = false;
    
    auto& item = playlist[index];
    audioEngine.loadTrack(item);
    
    updateBannerVisuals();
}

void PlaylistComponent::playTrack(int index)
{
    selectTrack(index); 
    audioEngine.play();
}

void PlaylistComponent::scrollToBanner(int index)
{
    if (index < 0 || index >= banners.size()) return;
    if (auto* banner = banners[index])
    {
        viewport.setViewPosition(0, banner->getY());
    }
}

void PlaylistComponent::rebuildList()
{
    banners.clear();
    listContainer.removeAllChildren();
    
    int y = 0;
    for (size_t i = 0; i < playlist.size(); ++i)
    {
        auto& item = playlist[i];
        int currentH = item.isExpanded ? 170 : 44; 
        
        auto* banner = new TrackBannerComponent((int)i, item, 
            [this, i] { removeTrack((int)i); }, 
            [this, i] { 
                playlist[i].isExpanded = !playlist[i].isExpanded; 
                rebuildList(); 
            }, 
            // FIX: TRIANGLE CLICK (LOAD ONLY)
            // The green triangle now STRICTLY selects/loads the track.
            // It will NEVER start playback, ensuring Play/Stop buttons have exclusive transport control.
            [this, i] { 
                if (RegistrationManager::getInstance().isTrackAllowed((int)i)) selectTrack((int)i);
                else                                                          showFreeModeMessage();
            }, 
            [this, i](float vol) { 
                if (currentTrackIndex == (int)i) 
                    audioEngine.setTrackVolume(vol);
            },
            [this, i](int semitones) {
                if (currentTrackIndex == (int)i)
                    audioEngine.setPitchSemitones(semitones);
            },
            [this, i](float speed) {
                if (currentTrackIndex == (int)i) 
                    audioEngine.setTrackRate(speed);
            }
        );

        banner->setBounds(0, y, viewport.getWidth(), currentH);
        listContainer.addAndMakeVisible(banner);
        banners.add(banner);
        
        y += currentH + 2;
    }
    
    listContainer.setSize(viewport.getWidth(), y + 50);
    updateBannerVisuals();
}

void PlaylistComponent::updateBannerVisuals()
{
    for (int i = 0; i < banners.size(); ++i)
    {
        bool isCurrent = (i == currentTrackIndex);
        banners[i]->setPlaybackState(isCurrent, audioEngine.getMediaPlayer().isPlaying());
    }
}

void PlaylistComponent::timerCallback()
{
    if ((int)playlist.size() != banners.size())
    {
        rebuildList();
        // ENSURE DEFAULT SELECTION
        if (currentTrackIndex == -1 && !playlist.empty())
        {
            currentTrackIndex = 0;
            selectTrack(0);
        }
    }

    if (autoPlayEnabled && currentTrackIndex >= 0 && currentTrackIndex < (int)playlist.size())
    {
        auto& player = audioEngine.getMediaPlayer();
        bool hasFinished = player.hasFinished();
        
        if (waitingForTransition)
        {
            if (transitionCountdown > 0)
            {
                transitionCountdown--;
            }
            else
            {
                waitingForTransition = false;
                int nextIndex = currentTrackIndex + 1;
                if (nextIndex < (int)playlist.size() && RegistrationManager::getInstance().isTrackAllowed(nextIndex))
                {
                    playTrack(nextIndex);
                    if (autoPlayEnabled) scrollToBanner(nextIndex);
                }
                else
                {
                    audioEngine.stopAllPlayback();
                }
            }
            finishDebounceCounter = 0;
        }
        else if (hasFinished) 
        {
            finishDebounceCounter++;
            if (finishDebounceCounter > 6)
            {
                auto& currentItem = playlist[currentTrackIndex];
                int nextIndex = currentTrackIndex + 1;
                
                if (nextIndex < (int)playlist.size() && RegistrationManager::getInstance().isTrackAllowed(nextIndex))
                {
                    waitingForTransition = true;
                    player.pause(); 

                    int sec = currentItem.transitionDelaySec;
                    transitionCountdown = (sec > 0) ? (sec * 30) : 15;
                }
            }
        }
        else
        {
            finishDebounceCounter = 0;
        }
    }
    updateBannerVisuals();
}

void PlaylistComponent::savePlaylist()
{
    launchChooser(std::make_unique<FileChooser>("Save Playlist",
                                                File::getSpecialLocation(File::userDocumentsDirectory), "*.json"),
        FileBrowserComponent::saveMode | FileBrowserComponent::canSelectFiles | FileBrowserComponent::warnAboutOverwriting,
        [this](const FileChooser& fc) {
            auto file = fc.getResult();
            if (file == File{}) return; 

            if (!file.hasFileExtension("json"))
                file = file.withFileExtension("json");

            DynamicObject::Ptr root = new DynamicObject();
            Array<var> tracks;
            
            for (const auto& item : playlist)
            {
                DynamicObject::Ptr obj = new DynamicObject();
                obj->setProperty("path", item.filePath);
                obj->setProperty("title", item.title);
                obj->setProperty("vol", item.volume);
                obj->setProperty("pitch", item.pitchSemitones);
                obj->setProperty("speed", item.playbackSpeed);
                obj->setProperty("delay", item.transitionDelaySec);
                obj->setProperty("xfade", item.isCrossfade);
                tracks.add(obj.get());
            }

            root->setProperty("tracks", tracks);
            if (file.replaceWithText(JSON::toString(var(root.get()))))
            {
                NativeMessageBox::showMessageBoxAsync(AlertWindow::InfoIcon, "Success", 
                    "Playlist saved successfully!");
            }
            else
            {
                NativeMessageBox::showMessageBoxAsync(AlertWindow::WarningIcon, "Error", 
                    "Could not write to file.");
            }
        });
}

void PlaylistComponent::loadPlaylist()
{
    launchChooser(std::make_unique<FileChooser>("Load Playlist",
                                                File::getSpecialLocation(File::userDocumentsDirectory), "*.json"),
        FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
        [this](const FileChooser& fc) {
            auto file = fc.getResult();
            if (!file.existsAsFile()) return;
            
            var json = JSON::parse(file);
            if (auto* root = json.getDynamicObject())
            {
                if (auto* tracks = root->getProperty("tracks").getArray())
                {
                    clearPlaylist();
                    
                    int count = 0;
                    int numMissing = 0;
                    
                    for (auto& t : *tracks)
                    {
                        if (!RegistrationManager::getInstance().isTrackAllowed(count)) break;
                        
                        if (auto* obj = t.getDynamicObject())
                        {
                            PlaylistItem item;
                            item.filePath = obj->getProperty("path").toString();
                            if (obj->hasProperty("title"))
                                item.title = obj->getProperty("title").toString();
                            else
                                item.ensureTitle();
                            
                            // A playlist saved on another OS may hold paths this one can't even parse
                            if (File::isAbsolutePath(item.filePath) && File(item.filePath).existsAsFile())
                            {
                                if (obj->hasProperty("vol")) item.volume = (float)obj->getProperty("vol");
                                if (obj->hasProperty("pitch")) item.pitchSemitones = (int)obj->getProperty("pitch");
                                if (obj->hasProperty("speed")) item.playbackSpeed = jlimit(0.1f, 2.1f, (float)obj->getProperty("speed"));
                                item.transitionDelaySec = (int)obj->getProperty("delay");
                                item.isCrossfade = (bool)obj->getProperty("xfade");
                                playlist.push_back(item);
                                count++;
                            }
                            else
                            {
                                numMissing++;
                            }
                        }
                    }
                    
                    rebuildList();
                    // Explicitly select first track after load
                    if (!playlist.empty()) selectTrack(0);

                    if (numMissing > 0)
                        NativeMessageBox::showMessageBoxAsync(AlertWindow::WarningIcon, "Missing Files",
                            String(numMissing) + " track(s) were skipped because the media file was not found on this computer.");
                }
            }
            else
            {
                NativeMessageBox::showMessageBoxAsync(AlertWindow::WarningIcon, "Error", 
                    "Failed to parse playlist file.");
            }
        });
}