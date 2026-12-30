// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "LiuqinCameraClient.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int main(int argc, const char **argv) { @autoreleasepool {
    unsigned sensor = 0, frames = 1;
    BOOL probe = NO;
    NSString *path = nil;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--probe")) probe = YES;
        else if (!strcmp(argv[i], "--rear") && i + 1 < argc) {
            sensor = kSm8475CameraRear;
            path = @(argv[++i]);
        } else if (!strcmp(argv[i], "--frames") && i + 1 < argc) {
            char *end = NULL; errno = 0; unsigned long n = strtoul(argv[++i], &end, 10);
            if (errno || !end || *end || !n || n > UINT32_MAX) return 2;
            frames = (unsigned)n;
        } else {
            fprintf(stderr, "Usage: liuqin-camera --probe | --rear PNG [--frames N]\n");
            return 2;
        }
    }
    if (!probe && !sensor) {
        fprintf(stderr, "Usage: liuqin-camera --probe | --rear PNG [--frames N]\n");
        return 2;
    }
    LiuqinCameraClient *client = [LiuqinCameraClient new];
    if (![client open]) { fprintf(stderr, "Camera open: 0x%x\n", client.lastError); return 1; }
    // ABI 2 probe takes a real frame and reports failure. It is not a
    // read-only survey; it powers the rear S5KJN1 and starts a stream.
    const uint64_t opened = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (![client start:kSm8475CameraRear]) { fprintf(stderr, "Camera start: 0x%x\n", client.lastError); return 1; }
    NSBitmapImageRep *image = nil;
    for (unsigned n = 0; n < (probe ? 1 : frames); ++n) {
        NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:10];
        do { image = [client frame]; }
        while (!image && client.lastError == kIOReturnTimeout && [deadline timeIntervalSinceNow] > 0);
        if (!image) { fprintf(stderr, "Camera frame: 0x%x\n", client.lastError); return 1; }
        if (!n) {
            const double ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - opened) / 1e6;
            printf("first frame at %.0f ms\n", ms);
        }
    }
    if (probe) {
        printf("sensor=%u frame=%ldx%ld\n", kSm8475CameraRear, (long)image.pixelsWide, (long)image.pixelsHigh);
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
