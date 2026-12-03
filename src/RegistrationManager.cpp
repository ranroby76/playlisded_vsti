/*
  ==============================================================================

    RegistrationManager.cpp
    Playlisted2

  ==============================================================================
*/

#include "RegistrationManager.h"
#include "BinaryData.h"

#if JUCE_WINDOWS
 #include <windows.h>
#elif JUCE_MAC
 #include <CoreFoundation/CoreFoundation.h>
 #include <IOKit/IOKitLib.h>
 #include <unistd.h>
 #include <uuid/uuid.h>
#elif JUCE_LINUX
 #include <fstream>
 #include <string>
#endif

juce::File RegistrationManager::getLicenceFile()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
               .getChildFile("Playlisted").getChildFile("license.key");
}

void RegistrationManager::checkRegistration()
{
    const juce::ScopedLock sl(lock);

    // The file is written only after a serial has been accepted, so it is small
    const auto file = getLicenceFile();
    if (!file.existsAsFile() || file.getSize() > 256)
    {
        registered = false;
        return;
    }

    registered = isValidSerial(cleanUp(file.loadFileAsString()));
}

bool RegistrationManager::tryRegister(const juce::String& serialInput)
{
    const juce::ScopedLock sl(lock);

    const auto serial = cleanUp(serialInput);
    if (!isValidSerial(serial)) return false;

    // If the file can't be written the session is still registered: the serial is
    // right, and the only cost is having to type it again next time.
    const auto file = getLicenceFile();
    file.getParentDirectory().createDirectory();
    file.replaceWithText(serial);

    registered = true;
    return true;
}

// Serials arrive pasted from emails and web pages, with spaces nobody can see
juce::String RegistrationManager::cleanUp(const juce::String& serial)
{
    juce::String result;

    for (auto p = serial.getCharPointer(); !p.isEmpty(); ++p)
    {
        const auto c = *p;
        const bool invisible = juce::CharacterFunctions::isWhitespace(c) || c < 32
                            || c == 0x00a0 || c == 0xfeff || (c >= 0x2000 && c <= 0x200f) || c == 0x202f;
        if (!invisible) result << juce::String::charToString(c);
    }

    return result;
}

bool RegistrationManager::isValidSerial(const juce::String& serial)
{
    if (serial.isEmpty() || !serial.containsOnly("0123456789.,")) return false;

    if (!ruleLoadAttempted)
    {
        ruleLoadAttempted = true;
        rule.load(reinterpret_cast<const uint8_t*>(BinaryData::ir_wav), (size_t)BinaryData::ir_wavSize);
    }

    const int id = getMachineIDNumber();
    int64_t tenths = 0;

    return id > 0 && rule.evaluate(id, tenths) && Licence::serialMatches(serial.toRawUTF8(), tenths);
}

juce::String RegistrationManager::getMachineIDString()
{
    const int id = getMachineIDNumber();
    return id > 0 ? juce::String(id) : juce::String("Unavailable");
}

int RegistrationManager::getMachineIDNumber()
{
    // It can't change while the process lives
    static const int id = []
    {
        const auto hardware = readHardwareId().toUpperCase();
        return hardware.isEmpty() ? 0 : Licence::idFromHardware(hardware.toRawUTF8());
    }();

    return id;
}

juce::String RegistrationManager::readHardwareId()
{
   #if JUCE_WINDOWS
    DWORD serialNum = 0;
    if (GetVolumeInformationW(L"C:\\", nullptr, 0, &serialNum, nullptr, nullptr, nullptr, 0))
        return juce::String::toHexString((int)serialNum);

    return {};

   #elif JUCE_MAC
    // The hardware UUID shown in System Information. Read straight from the registry:
    // running ioreg would mean starting processes inside the host, which Logic's
    // plug-in sandbox may refuse.
    juce::String uuid;

    if (auto device = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching("IOPlatformExpertDevice")))
    {
        if (auto value = IORegistryEntryCreateCFProperty(device, CFSTR("IOPlatformUUID"), kCFAllocatorDefault, 0))
        {
            if (CFGetTypeID(value) == CFStringGetTypeID())
                uuid = juce::String::fromCFString((CFStringRef)value);

            CFRelease(value);
        }

        IOObjectRelease(device);
    }

    // The same UUID from the kernel, for sandboxes that hide the registry
    if (uuid.isEmpty())
    {
        uuid_t bytes;
        const timespec timeout { 5, 0 };
        if (gethostuuid(bytes, &timeout) == 0)
            uuid = juce::String::toHexString(bytes, sizeof(uuid_t), 0);
    }

    // No constant to fall back on: that would be one ID shared by many Macs
    uuid = uuid.removeCharacters("-");
    return uuid.length() == 32 ? uuid : juce::String();

   #elif JUCE_LINUX
    std::ifstream file("/etc/machine-id");
    std::string line;
    if (file.is_open() && std::getline(file, line))
        return juce::String(line).substring(0, 8);

    return {};

   #else
    return "MAC0001";
   #endif
}
