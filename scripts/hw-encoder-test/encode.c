/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* encode avc|hevc WIDTH HEIGHT FRAMES [hw] [FILE]: moving pictures through VideoToolbox, as a program does it. Says which encoder took them,
 * how many came back, and how long it took. "hw" takes the chip's encoder or none. FILE gets the stream (Annex B) to look at.
 *   clang -arch arm64 -O2 encode.c -o encode -framework VideoToolbox -framework CoreMedia -framework CoreVideo -framework CoreFoundation */
#include <VideoToolbox/VideoToolbox.h>
#include <mach/mach_time.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static atomic_int gBack, gBad, gKeys;
static atomic_long gBytes;
static _Atomic OSStatus gError;
static FILE *gFile;
static const uint8_t kStart[4] = {0, 0, 0, 1};

static void header(CMFormatDescriptionRef format, bool hevc)
{
    size_t count = 0;
    for (size_t i = 0; i == 0 || i < count; ++i) {
        const uint8_t *set; size_t size; int length;
        const OSStatus r = hevc ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(format, i, &set, &size, &count, &length)
                                : CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, i, &set, &size, &count, &length);
        if (r) return;
        fwrite(kStart, 1, 4, gFile); fwrite(set, 1, size, gFile);
    }
}
static void back(void *context, void *frame, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample)
{
    (void)frame; (void)flags;
    if (status || !sample) {gError = status; ++gBad; return;}
    CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
    const size_t size = CMBlockBufferGetDataLength(block);
    CFArrayRef list = CMSampleBufferGetSampleAttachmentsArray(sample, false);
    const bool key = !list || !CFDictionaryContainsKey(CFArrayGetValueAtIndex(list, 0), kCMSampleAttachmentKey_NotSync);
    if (key) ++gKeys;
    if (gFile) {
        uint8_t *bytes = malloc(size);
        CMBlockBufferCopyDataBytes(block, 0, size, bytes);
        if (key) header(CMSampleBufferGetFormatDescription(sample), *(bool *)context);
        for (size_t at = 0; at + 4 <= size;) {
            const uint32_t n = (uint32_t)bytes[at] << 24 | bytes[at + 1] << 16 | bytes[at + 2] << 8 | bytes[at + 3];
            if (at + 4 + n > size) break;
            fwrite(kStart, 1, 4, gFile); fwrite(bytes + at + 4, 1, n, gFile);
            at += 4 + n;
        }
        free(bytes);
    }
    gBytes += (long)size;
    ++gBack;
}
static double now(void)
{
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    return (double)mach_absolute_time() * base.numer / base.denom / 1e9;
}
static void number(VTCompressionSessionRef s, CFStringRef key, int value)
{
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &value);
    const OSStatus r = VTSessionSetProperty(s, key, n);
    if (r) {printf("a setting was refused: %d ", (int)r); fflush(stdout); CFShow(key);}
    CFRelease(n);
}

int main(int argc, char **argv)
{
    if (argc < 5) {fprintf(stderr, "encode avc|hevc WIDTH HEIGHT FRAMES [hw] [FILE]\n"); return 2;}
    alarm(25);   /* an encoder that never answers */
    static bool hevc;
    hevc = !strcmp(argv[1], "hevc");
    const int w = atoi(argv[2]), h = atoi(argv[3]), frames = atoi(argv[4]);
    const bool hw = argc > 5 && !strcmp(argv[5], "hw");
    if (argc > 6) gFile = fopen(argv[6], "wb");
    CFMutableDictionaryRef spec = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (hw) CFDictionarySetValue(spec, kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder, kCFBooleanTrue);
    CFMutableDictionaryRef attributes = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionaryRef surface = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(attributes, kCVPixelBufferIOSurfacePropertiesKey, surface);
    VTCompressionSessionRef s = NULL;
    OSStatus r = VTCompressionSessionCreate(NULL, w, h, hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264, spec, attributes, NULL, back, &hevc, &s);
    if (r) {printf("no encoder: %d\n", (int)r); return 1;}
    CFStringRef id = NULL;
    char name[128] = "?";
    if (!VTSessionCopyProperty(s, kVTCompressionPropertyKey_EncoderID, NULL, &id) && id) CFStringGetCString(id, name, sizeof name, kCFStringEncodingUTF8);
    printf("%s %dx%d by %s\n", argv[1], w, h, name); fflush(stdout);
    VTSessionSetProperty(s, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
    VTSessionSetProperty(s, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    number(s, kVTCompressionPropertyKey_AverageBitRate, w * h * 6);
    number(s, kVTCompressionPropertyKey_ExpectedFrameRate, 60);
    number(s, kVTCompressionPropertyKey_MaxKeyFrameInterval, 60);
    r = VTCompressionSessionPrepareToEncodeFrames(s);
    if (r) {printf("not ready: %d\n", (int)r); return 1;}
    CVPixelBufferRef buffers[4];
    for (int i = 0; i < 4; ++i)
        if (CVPixelBufferCreate(NULL, w, h, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, attributes, &buffers[i])) {printf("no picture\n"); return 1;}
    double began = now();
    int given = 0;
    for (int i = 0; i < frames; ++i) {
        CVPixelBufferRef p = buffers[i % 4];
        for (int wait = 0; given - gBack - gBad > 2 && wait < 1000; ++wait) usleep(500);   /* a buffer is painted again once its picture is through;
                                                                                          an encoder may hold pictures back, so not for ever */
        CVPixelBufferLockBaseAddress(p, 0);
        uint8_t *y = CVPixelBufferGetBaseAddressOfPlane(p, 0), *c = CVPixelBufferGetBaseAddressOfPlane(p, 1);
        const size_t ys = CVPixelBufferGetBytesPerRowOfPlane(p, 0), cs = CVPixelBufferGetBytesPerRowOfPlane(p, 1);
        for (int row = 0; row < h; ++row) memset(y + (size_t)row * ys, 16 + (((row + i * 4) / 32) * 37 & 127) + (row % 7), (size_t)w);
        for (int row = 0; row < h / 2; ++row) memset(c + (size_t)row * cs, 96 + ((row + i * 2) / 16 & 63), (size_t)w);
        CVPixelBufferUnlockBaseAddress(p, 0);
        r = VTCompressionSessionEncodeFrame(s, p, CMTimeMake(i, 60), CMTimeMake(1, 60), NULL, NULL, NULL);
        if (r) {printf("picture %d refused: %d\n", i, (int)r); break;}
        ++given;
    }
    r = VTCompressionSessionCompleteFrames(s, kCMTimeInvalid);
    const double took = now() - began;
    printf("%d given, %d back (%d key), %d failed (last %d), finish %d, %ld bytes, %.2f s, %.0f a second\n", given, gBack, gKeys, gBad, (int)gError, (int)r,
           gBytes, took, gBack / took);
    VTCompressionSessionInvalidate(s);
    if (gFile) fclose(gFile);
    return gBack == frames && !gBad ? 0 : 1;
}
