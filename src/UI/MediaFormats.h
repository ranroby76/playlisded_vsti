/*
  ==============================================================================

    MediaFormats.h
    Playlisted2

    The one list of media types the plugin accepts, shared by the file picker and
    by drag & drop. macOS plays through CoreAudio/AVFoundation, which cannot decode
    everything VLC can, so each platform lists only what its engine really plays.

  ==============================================================================
*/

#pragma once
#include <juce_core/juce_core.h>

namespace MediaFormats
{
    inline juce::String getWildcard()
    {
       #if JUCE_MAC || JUCE_IOS
        return "*.mp3;*.wav;*.aif;*.aiff;*.aifc;*.caf;*.flac;*.ogg;*.m4a;*.aac;*.mp4;*.m4v;*.mov";
       #else
        return "*.mp3;*.wav;*.aif;*.aiff;*.flac;*.ogg;*.m4a;*.aac;*.wma;*.mp4;*.m4v;*.avi;*.mov;*.mkv;*.webm;*.mpg;*.mpeg;*.wmv";
       #endif
    }

    inline bool isSupported(const juce::File& file)
    {
        return file.hasFileExtension(getWildcard().replace("*", ""));
    }
}
