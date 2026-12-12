// file_dialog.h on macOS: NSOpenPanel, run modally on the main thread
// (where Lua, and so mep.open_file_dialog, runs). Objective-C, not
// Objective-C++: the header is C (C_MIGRATION_PLAN.md D7).

#include "file_dialog.h"

#import <Cocoa/Cocoa.h>

bool file_dialog_available(void) { return true; }

bool file_dialog_open(StrView start_dir, Str *out) {
    str_clear(out);
    @autoreleasepool {
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        panel.title = @"Open File";
        if (start_dir.len > 0) {
            NSString *dir = [[NSString alloc] initWithBytes:start_dir.ptr
                                                     length:start_dir.len
                                                   encoding:NSUTF8StringEncoding];
            if (dir) panel.directoryURL = [NSURL fileURLWithPath:dir isDirectory:YES];
        }
        NSWindow *key = [NSApp keyWindow];
        const NSModalResponse r = [panel runModal];
        [key makeKeyAndOrderFront:nil];
        if (r != NSModalResponseOK || panel.URLs.count == 0) return false;
        const char *path = panel.URLs.firstObject.fileSystemRepresentation;
        if (!path) return false;
        str_append_cstr(out, path);
        return true;
    }
}
