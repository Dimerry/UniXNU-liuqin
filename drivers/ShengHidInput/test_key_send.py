"""The keys a driver types through NativeHidInput: what reports they are, and that none stays pressed."""
import pathlib
import subprocess
import tempfile

source = pathlib.Path(__file__).with_name("NativeHidInput.cpp").read_text()
start = source.index("    IOReturn submitKey(")
methods = source[start:source.index("    static IOReturn keyAction(", start)]
harness = r"""
#include <cassert>
#include <cstdint>
#include <string>
#include <cstdio>
using IOReturn = int;
const IOReturn kIOReturnNoMemory = -1;
const int kIODirectionNone = 0;
struct IOBufferMemoryDescriptor {
    std::string bytes;
    static IOBufferMemoryDescriptor *withBytes(const void *b, size_t n, int) {return new IOBufferMemoryDescriptor{std::string(static_cast<const char *>(b), n)};}
};
#define OSSafeReleaseNULL(b) do {delete (b); (b) = nullptr;} while (0)
struct Timer {unsigned armed = 0; void setTimeoutMS(unsigned ms) {assert(ms == 20); ++armed;}};
struct Input {
    static constexpr unsigned kKeyMs = 20;
    Timer timer, *keyTimer = &timer;
    uint8_t keyModifiers = 0;
    bool keyDown = false, driver = true, refuse = false;
    std::string sent;
    bool hasEventDriverCached() {return driver;}
    IOReturn submitReport(IOBufferMemoryDescriptor *r) {
        assert(r->bytes.size() == 9 && r->bytes[0] == 1 && !r->bytes[2]);
        for (unsigned i = 4; i < 9; ++i) assert(!r->bytes[i]);
        char text[16]; std::snprintf(text, sizeof text, "%x:%02x ", uint8_t(r->bytes[1]), uint8_t(r->bytes[3]));
        sent += text;
        return refuse ? -5 : 0;
    }
    std::string take() {std::string s; s.swap(sent); return s;}
@METHODS@
};
int main() {
    Input i;
    i.typeKey(8, 0x1d); assert(i.take() == "8:00 8:1d " && i.timer.armed == 1);
    i.letKeyGo(); assert(i.take() == "8:00 0:00 ");
    i.letKeyGo(); assert(i.take().empty());
    i.typeKey(0, 0x4e); i.typeKey(8, 0x1d); assert(i.take() == "0:4e 0:00 8:00 8:1d ");   // the next before the time was over
    i.letKeyGo(); i.take();
    i.refuse = true; i.typeKey(0, 0x4b); i.take(); i.letKeyGo(); assert(i.take() == "0:00 ");
    i.driver = false; i.typeKey(0, 0x4b); i.letKeyGo(); assert(i.take().empty());
    std::puts("typed keys: PASS");
}
"""
with tempfile.TemporaryDirectory() as folder:
    path = pathlib.Path(folder, "t.cpp")
    path.write_text(harness.replace("@METHODS@", methods))
    subprocess.run(["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", path, "-o", path.with_suffix("")], check=True)
    subprocess.run([path.with_suffix("")], check=True)
