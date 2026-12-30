import pathlib
import subprocess
import tempfile


source = pathlib.Path(__file__).with_name("NativeHidInput.cpp").read_text()
start = source.index("    void sendAndSchedule() {")
end = source.index("\n    // The button driver's thread", start)
method = source[start:end].replace(
    '__asm__ volatile("dmb ish":::"memory");',
    '__atomic_thread_fence(__ATOMIC_SEQ_CST);',
)

harness = r"""
#include <cassert>
#include <cstdint>
#include <cstring>
#include <set>
#include <vector>
#include <cstdio>

#define TOUCH_FINGERS 10
using IOReturn = int;
const IOReturn kIOReturnSuccess = 0, kIOReturnNoMemory = -1;
const int kIODirectionNone = 0;
uint32_t liuqin_hid_counts[3];
uint32_t native_touch_seq, native_touch_count, native_touch_hid_reports;
int native_touch_ids[12], native_touch_xs[12], native_touch_ys[12];
namespace edge { uint32_t native_touch_hid_multi[3]; }
static bool turned;
static bool pictureTurned() { return turned; }
static uint32_t touchRot;
static uint32_t currentTouchRotation() { return touchRot; }
static void applyTouchRotation(unsigned &x, unsigned &y, uint32_t rot) {
    const unsigned ox = x, oy = y;
    switch (rot) {
    case 90u:  x = 32767u - oy; y = ox; break;
    case 180u: x = 32767u - ox; y = 32767u - oy; break;
    case 270u: x = oy; y = 32767u - ox; break;
    default:   break;
    }
}
#define IOLog(...) do { if (false) std::printf(__VA_ARGS__); } while (0)
void native_hid_input_observed(unsigned, int) {}
struct IOBufferMemoryDescriptor {
    unsigned char data[62];
    static IOBufferMemoryDescriptor *withBytes(const void *bytes, size_t size, int) {
        assert(size == 62);
        auto *buffer = new IOBufferMemoryDescriptor;
        std::memcpy(buffer->data, bytes, size);
        return buffer;
    }
};
#define OSSafeReleaseNULL(buffer) do { delete (buffer); (buffer) = nullptr; } while (0)
struct NativeHidInput {
    uint32_t lastSeq = 0;
    uint32_t activeRot = 0;
    int prevIds[10] = {-1,-1,-1,-1,-1,-1,-1,-1,-1,-1};
    int prevX[10] = {}, prevY[10] = {};
    struct Timer {
        unsigned ms = 0;
        void setTimeoutMS(unsigned t) { ms=t; }
    } timer, *retryTimer = &timer;
    bool touchRetry = false;
    unsigned stationaryFrames = 0, retryCount = 0;
    uint32_t hasActiveSlots = 0;
    bool fail = false;
    std::vector<std::vector<unsigned char>> reports;
    bool hasEventDriverCached() { return true; }
    static unsigned transformCoordinate(int value, int maximum) {
        if (value < 0) value = 0;
        if (value >= maximum) value = maximum - 1;
        return static_cast<unsigned>(static_cast<long long>(value) * 32767 / (maximum - 1));
    }
    IOReturn submitReport(IOBufferMemoryDescriptor *buffer) {
        if (fail) return -2;
        reports.emplace_back(buffer->data, buffer->data + 62);
        return kIOReturnSuccess;
    }
"""

harness += method
harness += r"""
};

void frame(NativeHidInput &device, std::initializer_list<int> ids) {
    native_touch_count = ids.size();
    unsigned index = 0;
    for (int id : ids) {
        native_touch_ids[index] = id;
        native_touch_xs[index] = id * 100;
        native_touch_ys[index] = id * 200;
        ++index;
    }
    native_touch_seq += 2;
    device.touchSend();
}

void consume(const std::vector<unsigned char> &report, std::set<int> &active) {
    unsigned count = report[61];
    assert(count <= 10);
    std::set<int> seen;
    for (unsigned index = 0; index < count; ++index) {
        const unsigned char *finger = &report[1 + index * 6];
        assert(seen.insert(finger[1]).second);
        if (finger[0] & 1) active.insert(finger[1]);
        else assert(active.erase(finger[1]) == 1);
        assert(active.size() <= 10);
    }
}

int main() {
    {
        NativeHidInput device;
        frame(device, {1});
        for (int i=0;i<3;i++) frame(device, {1});
        assert(device.reports.size()==1 && liuqin_hid_counts[1]==3);
        frame(device, {1});
        assert(device.reports.size()==2);
        frame(device, {1});
        native_touch_seq+=2;
        native_touch_xs[0]+=1;
        device.touchSend();
        assert(device.reports.size()==3);
        frame(device, {});
        assert(device.reports.size()==4 && device.reports.back()[1]==2);
    }
    {
        NativeHidInput device;
        std::set<int> active;
        frame(device, {1,2,3,4,5,6,7,8,9,10});
        consume(device.reports.back(), active);
        frame(device, {2,3,4,5,6,7,8,9,10,11});
        auto report = device.reports.back();
        assert(report[1] == 2 && report[2] == 1 && report[61] == 10);
        consume(report, active);
        assert(active.size() == 9 && !active.count(1) && !active.count(11));
        frame(device, {2,3,4,5,6,7,8,9,10,11});
        consume(device.reports.back(), active);
        assert(active.size() == 10 && active.count(11));
    }
    {
        NativeHidInput device;
        frame(device, {1});
        auto previous = device.reports.back();
        device.fail = true;
        frame(device, {});
        assert(device.prevIds[0] == 1 && device.touchRetry && device.hasActiveSlots);
        device.fail = false;
        if (device.touchRetry) device.touchSend();
        auto report = device.reports.back();
        assert(report[61] == 1 && report[1] == 2 && report[2] == 1);
        assert(std::memcmp(&report[3], &previous[3], 4) == 0);
        assert(device.prevIds[0] == -1 && !device.touchRetry);
        // Combined device in touch-split mode never sets touchRetry, so tick must not emit duplicate reports.
        NativeHidInput combined;
        assert(!combined.touchRetry);
        if (combined.touchRetry) combined.touchSend();
        assert(combined.reports.empty());
    }
    {
        NativeHidInput device;
        frame(device, {});
        assert(device.reports.empty());
        frame(device, {1});
        assert(device.reports.back()[1] == 3);
        frame(device, {});
        assert(device.reports.back()[1] == 2);
        size_t count = device.reports.size();
        frame(device, {});
        assert(device.reports.size() == count);
    }
    {
        NativeHidInput device;
        frame(device, {1,2,3,4,5,6,7,8,9,10});
        frame(device, {});
        auto report = device.reports.back();
        assert(report[61] == 10);
        for (unsigned index = 0; index < 10; ++index)
            assert(report[1 + index * 6] == 2);
    }
    {
        NativeHidInput device;
        std::set<int> active;
        frame(device, {1,2,3,4,5,6,7,8,9,10});
        consume(device.reports.back(), active);
        frame(device, {11,12,1,2,3,4,5,6,7,8,9,10});
        auto report = device.reports.back();
        assert(report[61] == 10);
        consume(report, active);
        assert(active == (std::set<int>{1,2,3,4,5,6,7,8,9,10}));
    }
    {
        // Duplicate upstream ID must not occupy two slots or evict a still-down contact.
        NativeHidInput device;
        std::set<int> active;
        frame(device, {1,2,3,4,5,6,7,8,9,12});
        consume(device.reports.back(), active);
        frame(device, {12,12,2,3,4,5,6,7,8,9});
        auto report = device.reports.back();
        assert(report[61] == 10);
        consume(report, active);
        assert(active == (std::set<int>{2,3,4,5,6,7,8,9,12}));
    }
    {
        // Negative upstream ID must be ignored and never enter prevIds.
        NativeHidInput device;
        std::set<int> active;
        frame(device, {-1, 2});
        consume(device.reports.back(), active);
        assert(active == (std::set<int>{2}));
        frame(device, {});
        consume(device.reports.back(), active);
        assert(active.empty());
    }
    {
        // The panel's axes in tenths of a pixel (column, row) against the picture that is shown there: as the panel, then turned.
        struct {int column, row; unsigned x, y, turnedX, turnedY;} corners[] = {
            {0, 0, 0, 0, 0, 32767}, {17999, 0, 32767, 0, 0, 0}, {0, 28799, 0, 32767, 32767, 32767}, {17999, 28799, 32767, 32767, 32767, 0},
        };
        for (auto &corner : corners) for (bool now : {false, true}) {
            NativeHidInput device;
            turned = now;
            native_touch_count = 1; native_touch_ids[0] = 1; native_touch_xs[0] = corner.column; native_touch_ys[0] = corner.row;
            native_touch_seq += 2;
            device.touchSend();
            auto down = device.reports.back();
            const unsigned x = down[3] | down[4] << 8, y = down[5] | down[6] << 8;
            assert(x == (now ? corner.turnedX : corner.x) && y == (now ? corner.turnedY : corner.y));
            // The lift repeats the reported position; it is not turned again.
            native_touch_count = 0; native_touch_seq += 2;
            device.touchSend();
            auto up = device.reports.back();
            assert(up[1] == 2 && std::memcmp(&up[3], &down[3], 4) == 0);
        }
        // Same rule as the picture: pixel (px, py) of 2880 x 1800 is on panel column 1799-py, row px.
        turned = true;
        for (int px = 0; px < 2880; px += 13) for (int py = 0; py < 1800; py += 17) {
            NativeHidInput device;
            native_touch_count = 1; native_touch_ids[0] = 1;
            native_touch_xs[0] = (1799 - py) * 10 + 5; native_touch_ys[0] = px * 10 + 5; native_touch_seq += 2;
            device.touchSend();
            auto r = device.reports.back();
            const int gotX = (r[3] | r[4] << 8) * 2880 / 32768, gotY = (r[5] | r[6] << 8) * 1800 / 32768;
            assert(gotX == px && gotY == py);
        }
        turned = false;
    }
    {
        // Dynamic 4-way rotation (0/90/180/270) and mid-drag latch: new rotation takes effect only after lift.
        turned = true;
        // Landscape top-left (col=17999, row=0) -> base (0, 0).
        struct { uint32_t deg; unsigned ex, ey; } cases[] = {
            {0, 0, 0}, {90, 32767, 0}, {180, 32767, 32767}, {270, 0, 32767},
        };
        for (auto &tc : cases) {
            NativeHidInput device;
            touchRot = tc.deg;
            native_touch_count = 1; native_touch_ids[0] = 1; native_touch_xs[0] = 17999; native_touch_ys[0] = 0;
            native_touch_seq += 2;
            device.touchSend();
            auto r = device.reports.back();
            const unsigned gx = r[3] | r[4] << 8, gy = r[5] | r[6] << 8;
            assert(gx == tc.ex && gy == tc.ey);
            // Rotating mid-drag must stay latched until the finger lifts.
            touchRot = (tc.deg + 90) % 360;
            native_touch_xs[0] = 17999; native_touch_ys[0] = 100;
            native_touch_seq += 2;
            device.touchSend();
            assert(device.activeRot == tc.deg);
            native_touch_count = 0; native_touch_seq += 2;
            device.touchSend();
            assert(!device.hasActiveSlots);
        }
        touchRot = 0;
        turned = false;
    }
    {
        NativeHidInput device;
        frame(device, {1});
        native_touch_count = 0;
        ++native_touch_seq; // producer is still writing the last lift
        device.sendAndSchedule();
        assert(device.timer.ms == 8 && device.touchRetry && device.hasActiveSlots);
        ++native_touch_seq;
        device.fail = true;
        for (int i = 0; i < 5; ++i) {
            device.sendAndSchedule();
            assert(device.timer.ms == (i < 2 ? 16u : 1000u));
            assert(device.touchRetry && device.hasActiveSlots);
        }
        device.fail = false;
        device.sendAndSchedule();
        assert(!device.touchRetry && !device.hasActiveSlots && !device.retryCount);
        assert(device.reports.size() == 2 && device.reports.back()[1] == 2);
        device.sendAndSchedule();
        assert(device.reports.size() == 2);
    }
    std::puts("touchSend host regression: PASS");
}
"""

with tempfile.TemporaryDirectory() as directory:
    test_source = pathlib.Path(directory) / "test.cpp"
    executable = pathlib.Path(directory) / "test"
    test_source.write_text(harness)
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    str(test_source), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
