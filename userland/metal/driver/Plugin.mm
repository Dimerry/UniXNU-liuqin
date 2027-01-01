// SPDX-License-Identifier: BSD-2-Clause-Patent
// The class the system finds by the accelerator's MetalPluginClassName. IOGPU.framework loads this bundle, makes one for each
// accelerator and gives Metal the device its initializer returns.
#import "Device.h"

#include <dlfcn.h>
#include <os/log.h>
#include <stdlib.h>

__attribute__((visibility("default")))
@interface TurnipMetalDevice : IOGPUMetalDevice
- (id)initWithAcceleratorPort:(io_service_t)port;
@end

namespace {

// Core Animation asks its settings and not the device whether to compress the surfaces it makes. Whoever turns the compositor's frames for the
// panel reads plain rows (SurfacePixels.h), so WindowServer makes none that are compressed. The layers of programs are only read by the GPU.
// Until 0.5.14 every program was told not to, and the setting stayed in its preferences: it is taken out again.
void chooseCompression() {
    const bool shows = !strcmp(getprogname(), "WindowServer");
    CFPreferencesSetAppValue(CFSTR("CAEnableFramebufferCompression"), kCFBooleanFalse, kCFPreferencesCurrentApplication);
    CFPreferencesSetAppValue(CFSTR("CAEnableIOSurfaceCompression"), shows ? kCFBooleanFalse : nullptr, kCFPreferencesCurrentApplication);
}

// While Core Animation compiles the shader a layer needs, it draws with a general one that serves all layers. Apple's libraries have that one
// compiled for Apple's GPUs. Here it is half a megabyte of code that takes ten seconds, in which the window system or the program stands
// still, and a special one takes 20 ms: Core Animation is told to wait for those. Asked by name, since the numbers change with the system.
void drawWithSpecialShaders() {
    auto *nameOf = reinterpret_cast<const char *(*)(uint32_t)>(dlsym(RTLD_DEFAULT, "CAGetDebugOptionEnvVariableName"));
    auto *set = reinterpret_cast<void (*)(uint32_t, bool)>(dlsym(RTLD_DEFAULT, "CASetDebugOption"));
    if (!nameOf || !set) return;                           // a program without Core Animation
    const char *name;
    for (uint32_t option = 0; (name = nameOf(option)); ++option)
        if (!strcmp(name, "CA_DISABLE_GENERIC_SHADERS")) return set(option, true);
    os_log_error(OS_LOG_DEFAULT, "Adreno Metal: Core Animation has no switch for its general shaders");
}

}  // namespace

@implementation TurnipMetalDevice

- (id)initWithAcceleratorPort:(io_service_t)port {
    static AdrenoDevice *device;
    static NSMutableArray *shells = [NSMutableArray array];
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        chooseCompression();
        drawWithSpecialShaders();
        device = [[AdrenoDevice alloc] initWithAccelerator:port];
        if (!device) os_log_error(OS_LOG_DEFAULT, "Adreno Metal: no device in %{public}s", getprogname());
        else if (!strcmp(getprogname(), "WindowServer")) {
            startThread("adreno-screen", [gpu = device->_gpu] {
                meetDeadlines();
                adreno::showFrames(gpu, false);
                adreno::note("takes no more frames for the panel");
            });
            startThread("adreno-external", [gpu = device->_gpu] {
                meetDeadlines();
                adreno::showFrames(gpu, true);
                adreno::note("takes no more frames for an external display");
            });
        }
    });
    // The superclass has no user client to open, and its dealloc would close one, so this object is never let go.
    @synchronized(shells) { [shells addObject:self]; }
    return (id)device;
}

@end
