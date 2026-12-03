/*
  ==============================================================================

    MainComponent.h
    Playlisted2

  ==============================================================================
*/

#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include "../AudioEngine.h"
#include "../IOSettingsManager.h"
#include "HeaderBar.h"
#include "MediaPage.h"
#include "StyledSlider.h" 

class MainComponent : public juce::Component,
                      public juce::FileDragAndDropTarget
{
public:
    MainComponent(AudioEngine& engine, IOSettingsManager& settings);
    ~MainComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // Media files or folders can be dropped anywhere on the plugin window
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

private:
    AudioEngine& audioEngine;
    IOSettingsManager& ioSettingsManager;
    
    std::unique_ptr<GoldenSliderLookAndFeel> goldenLookAndFeel;
    HeaderBar header;
    std::unique_ptr<MediaPage> mediaPage;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};