/*
  ==============================================================================

    RegistrationManager.h
    Playlisted2

    Machine-locked serial. The licence file is never trusted: what it holds is
    checked against this machine's own ID every time, exactly like a typed serial,
    so a copied file does nothing on another computer.

    Anything missing or wrong (no hardware ID, altered carrier, bad serial) means
    "not registered".

  ==============================================================================
*/

#pragma once
#include <juce_core/juce_core.h>
#include <atomic>
#include "LicenceCore.h"

class RegistrationManager
{
public:
    static RegistrationManager& getInstance() {
        static RegistrationManager instance;
        return instance;
    }

    // Called by the processor's constructor: a project must be licensed even if the
    // plugin window is never opened.
    void checkRegistration();

    bool isProMode() const { return registered.load(); }

    // Without a licence only the first few tracks of a playlist can be used. Every
    // place that adds, loads or plays a track asks here.
    static constexpr int freeTrackLimit = 3;
    bool isTrackAllowed(int index) const { return isProMode() || index < freeTrackLimit; }

    bool tryRegister(const juce::String& serialInput);

    // What the user quotes when buying. "Unavailable" if the hardware can't be identified.
    juce::String getMachineIDString();

private:
    RegistrationManager() = default;
    ~RegistrationManager() = default;

    bool isValidSerial(const juce::String& cleanSerial);

    static juce::String cleanUp(const juce::String& serial);
    static juce::File getLicenceFile();
    static juce::String readHardwareId();
    static int getMachineIDNumber(); // 0 if unknown

    juce::CriticalSection lock;
    Licence::Rule rule;
    bool ruleLoadAttempted = false;
    std::atomic<bool> registered { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RegistrationManager)
};
