// SPDX-License-Identifier: BSD-2-Clause-Patent
// The compositor's frames on the panel, which shows one place in memory on its side, and on an external display, which shows one of two places
// upright. The display driver hands a frame out as soon as the compositor wants it shown; naming its surface puts the copy behind the job that
// draws it. What is refused here, the display driver copies with the CPU.
#include "coded_rows.h"
#include "device.h"
#include "screen_rows.h"

namespace adreno {

namespace {

struct Screen {
    Device *device;
    uint32_t id;
    Queue *queue;
    GpuScreen shape;
    Allocation pixels, record;
};

bool makeScreen(Device *d, uint32_t id, Screen *out) {
    *out = {.device = d, .id = id};
    if (kernel::call(GpuMethodScreen, GpuScreenAsk{.screen = id}, &out->shape) != KERN_SUCCESS || !canConvert(d) ||
        importScreen(d, id, &out->pixels) != KERN_SUCCESS)
        return false;
    if (uint64_t(out->shape.bytes_per_row) * out->shape.height <= out->pixels.bytes &&
        allocate(d, std::max(sizeof(ScreenRows), sizeof(CopiedRows)), alignof(ScreenRows), Storage::Shared, &out->record)) {
        if ((out->queue = makeQueue(d)))
            return true;
        free(d, out->record);
    }
    free(d, out->pixels);
    return false;
}

// Only a full frame on its side is turned, and only whole threadgroups of one are copied.
bool fits(const Screen &screen, const GpuFrame &frame) {
    if (screen.id == GpuScreenExternal)
        return frame.format == GpuFrameBgra && frame.width && frame.height && frame.width % conversionThreads == 0 &&
               frame.height % conversionThreads == 0 && frame.bytes_per_row % 4 == 0 && frame.bytes_per_row / 4 >= frame.width &&
               frame.target % 4 == 0 && frame.target_bytes_per_row % 4 == 0 && frame.target_bytes_per_row / 4 >= frame.width &&
               frame.target <= screen.pixels.bytes && uint64_t(frame.target_bytes_per_row) * frame.height <= screen.pixels.bytes - frame.target;
    const uint32_t pixel = frame.format == GpuFrameBgra ? 4 : 8;
    return (frame.format == GpuFrameBgra || frame.format == GpuFrameHalfLinear || frame.format == GpuFrameHalfEncoded) &&
           frame.width == screen.shape.height && frame.height == screen.shape.width && frame.width % screenBlock == 0 &&
           frame.height % screenBlock == 0 && frame.bytes_per_row / pixel >= frame.width && frame.bytes_per_row % 4 == 0;
}

bool show(const Screen &screen, const GpuFrame &frame) {
    Device *d = screen.device;
    Allocation pixels;
    if (!fits(screen, frame) || importFrame(d, frame.sequence, &pixels) != KERN_SUCCESS)
        return false;
    uint64_t value = 0;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    if (uint64_t(frame.bytes_per_row) * frame.height <= pixels.bytes)
        commands = begin(d, VK_COMMAND_BUFFER_LEVEL_PRIMARY, nullptr);
    if (commands) {
        // The job before was waited for, so nothing reads the record.
        if (screen.id == GpuScreenExternal) {
            *static_cast<CopiedRows *>(screen.record.contents) = {
                .from = pixels.address,
                .to = screen.pixels.address + frame.target,
                .bytesPerRowFrom = frame.bytes_per_row,
                .bytesPerRowTo = frame.target_bytes_per_row,
            };
            convert(d, commands, Conversion::Copy, screen.record.address, frame.width, frame.height);
        } else {
            *static_cast<ScreenRows *>(screen.record.contents) = {
                .frame = pixels.address,
                .screen = screen.pixels.address,
                .frameBytesPerRow = frame.bytes_per_row,
                .screenBytesPerRow = screen.shape.bytes_per_row,
                .width = screen.shape.width,
                .half = frame.format != GpuFrameBgra,
                .linear = frame.format == GpuFrameHalfLinear,
            };
            convert(d, commands, Conversion::Turn, screen.record.address, screen.shape.width / screenBlock, screen.shape.height / screenBlock);
        }
        const SurfaceUse use = {pixels.memory, false};
        if (vkEndCommandBuffer(commands) == VK_SUCCESS)
            value = submit(d, screen.queue, {&commands, 1}, {&use, 1}, {}, {});
    }
    const bool shown = value && wait(d, screen.queue, value, UINT64_MAX) && newestFault(screen.queue) < value;
    if (commands)
        recycle(d, commands);
    free(d, pixels);
    return shown;
}

}  // namespace

void showFrames(Device *d, bool external) {
    const uint32_t id = external ? GpuScreenExternal : GpuScreenPanel;
    Screen screen;
    if (!makeScreen(d, id, &screen))
        return;
    while (!lost(d)) {
        GpuFrame frame;
        const kern_return_t result = kernel::call(GpuMethodFrameWait, GpuFrameWait{.milliseconds = 1000, .screen = id}, &frame);
        if (result == kIOReturnTimeout)
            continue;
        if (result != KERN_SUCCESS)
            break;
        const kern_return_t status = show(screen, frame) ? KERN_SUCCESS : kIOReturnError;
        kernel::call(GpuMethodFrameDone, GpuFrameDone{.sequence = frame.sequence, .status = uint32_t(status), .screen = id});
    }
    kernel::call(GpuMethodFrameDone, GpuFrameDone{.screen = id});  // no more from here
    freeQueue(d, screen.queue);
    free(d, screen.record);
    free(d, screen.pixels);
}

}  // namespace adreno
