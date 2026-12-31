// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "LiuqinCameraClient.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double liuqinCliSharpness(const uint8_t *bgra, uint32_t w, uint32_t h, size_t stride, double *meanOut) {
    if (!bgra || w < 64 || h < 64) { if (meanOut) *meanOut = 0; return 0; }
    const int x0 = (int)w / 4, x1 = (int)w - (int)w / 4, y0 = (int)h / 4, y1 = (int)h - (int)h / 4;
    const int rad = 2;
    uint64_t grad = 0, luma = 0, n = 0;
    for (int y = y0; y < y1; y += 2) {
        const uint8_t *row = bgra + (size_t)y * stride;
        for (int x = x0; x < x1; x += 2) {
            const uint8_t *p = row + (size_t)x * 4u;
            int l = (54 * p[2] + 183 * p[1] + 19 * p[0] + 128) >> 8;
            int lx = (54 * p[2 + rad * 4] + 183 * p[1 + rad * 4] + 19 * p[0 + rad * 4] + 128) >> 8;
            int lm = (54 * p[2 - rad * 4] + 183 * p[1 - rad * 4] + 19 * p[0 - rad * 4] + 128) >> 8;
            const uint8_t *pu = p + (size_t)rad * stride;
            const uint8_t *pd = p - (size_t)rad * stride;
            int lyu = (54 * pu[2] + 183 * pu[1] + 19 * pu[0] + 128) >> 8;
            int lyd = (54 * pd[2] + 183 * pd[1] + 19 * pd[0] + 128) >> 8;
            grad += (uint64_t)(abs(lx - lm) + abs(lyu - lyd));
            luma += (uint64_t)l;
            ++n;
        }
    }
    if (!n) { if (meanOut) *meanOut = 0; return 0; }
    const double m = (double)luma / (double)n;
    if (meanOut) *meanOut = m;
    return (double)grad * 256.0 / ((double)luma + 1.0);
}

int main(int argc, const char **argv) { @autoreleasepool {
    unsigned sensor = 0, frames = 1;
    BOOL probe = NO, score = NO;
    long lens = -1;
    NSString *path = nil;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--probe")) probe = YES;
        else if (!strcmp(argv[i], "--score")) score = YES;
        else if (!strcmp(argv[i], "--lens") && i + 1 < argc) {
            char *end = NULL; errno = 0; long v = strtol(argv[++i], &end, 10);
            if (errno || !end || *end || v < 0 || v > 1023) return 2;
            lens = v;
        }
        else if (!strcmp(argv[i], "--rear") && i + 1 < argc) {
            sensor = kSm8475CameraRear;
            path = @(argv[++i]);
        } else if (!strcmp(argv[i], "--frames") && i + 1 < argc) {
            char *end = NULL; errno = 0; unsigned long n = strtoul(argv[++i], &end, 10);
            if (errno || !end || *end || !n || n > UINT32_MAX) return 2;
            frames = (unsigned)n;
        } else {
            fprintf(stderr, "Usage: liuqin-camera --probe | --rear PNG [--frames N] [--lens 0..1023] [--score]\n");
            return 2;
        }
    }
    if (!probe && !sensor) {
        fprintf(stderr, "Usage: liuqin-camera --probe | --rear PNG [--frames N] [--lens 0..1023] [--score]\n");
        return 2;
    }
    LiuqinCameraClient *client = [LiuqinCameraClient new];
    if (![client open]) { fprintf(stderr, "Camera open: 0x%x\n", client.lastError); return 1; }
    // ABI 2 probe takes a real frame and reports failure. It is not a
    // read-only survey; it powers the rear S5KJN1 and starts a stream.
    const uint64_t opened = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (![client start:kSm8475CameraRear]) { fprintf(stderr, "Camera start: 0x%x\n", client.lastError); return 1; }
    if (lens >= 0) {
        if (![client setLensPosition:(uint32_t)lens]) { fprintf(stderr, "Camera lens: 0x%x\n", client.lastError); return 1; }
        usleep(300000);
    }
    NSBitmapImageRep *image = nil;
    __block double sharpSum = 0, meanSum = 0;
    __block int sharpN = 0;
    for (unsigned n = 0; n < (probe ? 1 : frames); ++n) {
        NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:10];
        if (score) {
            do {
                image = [client frameWithVideoCallback:^(const uint8_t *bgra, uint32_t w, uint32_t h,
                                                          size_t stride, uint64_t t) {
                    (void)t;
                    double m = 0;
                    sharpSum += liuqinCliSharpness(bgra, w, h, stride, &m);
                    meanSum += m;
                    ++sharpN;
                }];
            } while (!image && client.lastError == kIOReturnTimeout && [deadline timeIntervalSinceNow] > 0);
        } else {
            do { image = [client frame]; }
            while (!image && client.lastError == kIOReturnTimeout && [deadline timeIntervalSinceNow] > 0);
        }
        if (!image) { fprintf(stderr, "Camera frame: 0x%x\n", client.lastError); return 1; }
        if (!n) {
            const double ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - opened) / 1e6;
            printf("first frame at %.0f ms\n", ms);
        }
    }
    if (probe) {
        printf("sensor=%u frame=%ldx%ld\n", kSm8475CameraRear, (long)image.pixelsWide, (long)image.pixelsHigh);
    } else if (score) {
        printf("lens=%ld score=%.2f mean=%.1f frames=%d\n", lens, sharpN ? sharpSum / sharpN : 0.0,
               sharpN ? meanSum / sharpN : 0.0, sharpN);
    } else {
        NSError *error = nil;
        NSData *data = [image representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        if (!data || ![data writeToFile:path options:NSDataWritingAtomic error:&error]) {
            fprintf(stderr, "PNG save: %s\n", error.localizedDescription.UTF8String ?: "encoding failed");
            return 1;
        }
    }
    [client close];
    return 0;
} }
