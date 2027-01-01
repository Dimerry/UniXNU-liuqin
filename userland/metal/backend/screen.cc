// SPDX-License-Identifier: BSD-2-Clause-Patent
// The compositor's frames on the panel, which shows one place in memory on its side, and on an external display, which shows one of two places
// upright. The display driver hands a frame out as soon as the compositor wants it shown; naming its surface puts the copy behind the job that
// draws it. What is refused here, the display driver copies with the CPU.
#include "coded_rows.h"
#include "device.h"
#include <algorithm>
#include "screen_rows.h"
#include <mach/mach_time.h>
#include <os/log.h>
#include <cstring>

namespace adreno {

namespace {

// Diagnostic only. The screen thread waits for completion before reusing this record.
struct FrameRecord {
    ScreenRows rows;
    uint64_t start, end;
};

struct FrameStats {
    uint64_t prepare = 0, queue = 0, turn = 0, finish = 0, submitCall = 0, afterSubmit = 0;
    uint64_t wall = 0, wallPrepare = 0, wallSubmit = 0, gpu = 0;
    unsigned wallLate = 0, gpuCount = 0;
    unsigned missing = 0, early = 0, reversed = 0, future = 0;
    unsigned count = 0, invalid = 0, late = 0, queueLate = 0, turnLate = 0, half = 0;

    void sample(Device *d, const Allocation &record, uint64_t before, uint64_t submitted,
                uint64_t returned, uint64_t done, bool isHalf) {
        FrameRecord ticks;
        std::memcpy(&ticks, record.contents, sizeof ticks);
        const uint64_t start = hostTime(d, ticks.start);
        const uint64_t end = hostTime(d, ticks.end);
        mach_timebase_info_data_t tb;
        mach_timebase_info(&tb);
        auto ns = [&](uint64_t t) { return t * tb.numer / tb.denom; };
        wall += ns(done - before);
        wallPrepare += ns(submitted - before);
        wallSubmit += ns(returned - submitted);
        wallLate += ns(done - before) > 8333333;
        const uint64_t elapsed = gpuDurationNs(ticks.start, ticks.end);
        const bool plausible = elapsed && elapsed <= ns(done - submitted) + 1000;
        if (plausible) {
            gpu += elapsed;
            ++gpuCount;
        }
        if (!plausible || start < submitted || end < start || end > done) {
            ++invalid;
            if (!ticks.start || !ticks.end) ++missing;
            else if (ticks.end <= ticks.start || end < start) ++reversed;
            else if (start < submitted) ++early;
            else ++future;
        } else {
            prepare += ns(submitted - before);
            queue += ns(start - submitted);
            submitCall += ns(returned - submitted);
            // The GPU may start before submit returns.
            if (start > returned) afterSubmit += ns(start - returned);
            turn += ns(end - start);
            finish += ns(done - end);
            late += ns(done - before) > 8333333;
            queueLate += ns(start - submitted) > 8333333;
            turnLate += ns(end - start) > 8333333;
            half += isHalf;
            ++count;
        }
        if (count + invalid == 120) {
            const unsigned divisor = count ? 1000 * count : 1;
            os_log(OS_LOG_DEFAULT, "liuqin-frame n=%u invalid=%u half=%u prepare_us=%llu submit_to_start_us=%llu turn_copy_us=%llu finish_us=%llu late=%u queue_late=%u turn_late=%u submit_call_us=%llu after_submit_us=%llu missing=%u early=%u reversed=%u future=%u",
                   count, invalid, half, prepare / divisor, queue / divisor, turn / divisor,
                   finish / divisor, late, queueLate, turnLate, submitCall / divisor, afterSubmit / divisor, missing, early, reversed, future);
            os_log(OS_LOG_DEFAULT, "liuqin-wall n=120 late=%u total_us=%llu prepare_us=%llu submit_call_us=%llu gpu_n=%u turn_total_ns=%llu",
                   wallLate, wall / 120000, wallPrepare / 120000, wallSubmit / 120000, gpuCount, gpu);
            *this = {};
        }
    }
};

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
        allocate(d, std::max(sizeof(FrameRecord), sizeof(CopiedRows)), alignof(FrameRecord), Storage::Shared, &out->record)) {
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

bool show(const Screen &screen, const GpuFrame &frame, FrameStats &stats) {
    const uint64_t before = mach_absolute_time();
    uint64_t submitted = 0, returned = 0;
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
            auto *record = static_cast<FrameRecord *>(screen.record.contents);
            record->start = record->end = 0;
            record->rows = {
                .frame = pixels.address,
                .screen = screen.pixels.address,
                .frameBytesPerRow = frame.bytes_per_row,
                .screenBytesPerRow = screen.shape.bytes_per_row,
                .width = screen.shape.width,
                .half = frame.format != GpuFrameBgra,
                .linear = frame.format == GpuFrameHalfLinear,
            };
            writeTimestamp(commands, screen.record.address + offsetof(FrameRecord, start), false);
            convert(d, commands, Conversion::Turn, screen.record.address, screen.shape.width / screenBlock, screen.shape.height / screenBlock);
            writeTimestamp(commands, screen.record.address + offsetof(FrameRecord, end), true);
        }
        const SurfaceUse use = {pixels.memory, false};
        if (vkEndCommandBuffer(commands) == VK_SUCCESS) {
            submitted = mach_absolute_time();
            value = submit(d, screen.queue, {&commands, 1}, {&use, 1}, {}, {});
            returned = mach_absolute_time();
        }
    }
    const bool shown = value && wait(d, screen.queue, value, UINT64_MAX) && newestFault(screen.queue) < value;
    if (commands)
        recycle(d, commands);
    free(d, pixels);
    if (shown && screen.id != GpuScreenExternal)
        stats.sample(d, screen.record, before, submitted, returned, mach_absolute_time(), frame.format != GpuFrameBgra);
    return shown;
}

}  // namespace

void showFrames(Device *d, bool external) {
    const uint32_t id = external ? GpuScreenExternal : GpuScreenPanel;
    Screen screen;
    FrameStats stats;
    if (!makeScreen(d, id, &screen))
        return;
    while (!lost(d)) {
        GpuFrame frame;
        const kern_return_t result = kernel::call(GpuMethodFrameWait, GpuFrameWait{.milliseconds = 1000, .screen = id}, &frame);
        if (result == kIOReturnTimeout)
            continue;
        if (result != KERN_SUCCESS)
            break;
        const kern_return_t status = show(screen, frame, stats) ? KERN_SUCCESS : kIOReturnError;
        kernel::call(GpuMethodFrameDone, GpuFrameDone{.sequence = frame.sequence, .status = uint32_t(status), .screen = id});
    }
    kernel::call(GpuMethodFrameDone, GpuFrameDone{.screen = id});  // no more from here
    freeQueue(d, screen.queue);
    free(d, screen.record);
    free(d, screen.pixels);
}

}  // namespace adreno
