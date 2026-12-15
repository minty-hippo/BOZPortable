// BOZportable (macOS): app activation between the launcher and the game it starts.
// Since macOS 14 activation is cooperative: an app in the background cannot make itself active, so the launcher's
// window, shown again once the game leaves its match, stayed behind whatever app macOS activated next. The game
// (the active app) hands activation to the launcher (its parent process) as it hides its window, and the launcher
// activates itself when it brings its window back.
#import <AppKit/AppKit.h>
#include <unistd.h>

extern "C" void BO1Mac_YieldActivationToParent()
{
    @autoreleasepool
    {
        NSRunningApplication *parent = [NSRunningApplication runningApplicationWithProcessIdentifier:getppid()];
        if (!parent)
            return;
        if (@available(macOS 14.0, *))
            [NSApp yieldActivationToApplication:parent];
        // the active app may activate another one directly as well
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [parent activateWithOptions:NSApplicationActivateAllWindows];
#pragma clang diagnostic pop
    }
}

extern "C" void BO1Mac_ActivateSelf()
{
    @autoreleasepool
    {
        if (@available(macOS 14.0, *))
            [NSApp activate];
        else
        {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            [NSApp activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop
        }
    }
}
