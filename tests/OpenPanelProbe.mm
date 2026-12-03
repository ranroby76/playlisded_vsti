// Lets the end-to-end test look at the real macOS file panel

#import <Cocoa/Cocoa.h>

int probeOpenPanelCanChooseFiles()
{
    for (NSWindow* window in [NSApp windows])
        if ([window isKindOfClass: [NSOpenPanel class]] && [window isVisible])
            return [(NSOpenPanel*) window canChooseFiles] ? 1 : 0;

    return -1;
}

void closeOpenPanels()
{
    for (NSWindow* window in [NSApp windows])
        if ([window isKindOfClass: [NSOpenPanel class]])
            [(NSOpenPanel*) window cancel: nil];
}
