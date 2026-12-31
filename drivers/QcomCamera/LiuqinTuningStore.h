// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared camera look preset: built-in defaults from Sm8475CameraABI.h plus the
// optional system-wide file written by the LiuqinCamera floppy button and read
// by the app/CLI client and the CoreMediaIO camera extension.
#pragma once

#include "LiuqinCameraIsp.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define kLiuqinTuningDirectory "/Users/Shared/LiuqinCamera"
#define kLiuqinTuningPath "/Users/Shared/LiuqinCamera/tuning.conf"

static inline LiuqinIspTuning liuqinTuningBuiltinDefaults(void)
{
  LiuqinIspTuning t = {
      kSm8475CameraDefaultExposureEV, kSm8475CameraDefaultContrast,
      kSm8475CameraDefaultSaturation, kSm8475CameraDefaultBlackLevel,
      kSm8475CameraDefaultWhiteLevel,
      kSm8475CameraDefaultWBAuto, kSm8475CameraDefaultWBBalance,
      kSm8475CameraDefaultWBGreenRed, kSm8475CameraDefaultFlipH,
  };
  return t;
}

static inline void liuqinTuningClamp(LiuqinIspTuning *t)
{
  if (!t) return;
  if (!isfinite(t->exposure_ev)) t->exposure_ev = kSm8475CameraDefaultExposureEV;
  if (!isfinite(t->contrast)) t->contrast = kSm8475CameraDefaultContrast;
  if (!isfinite(t->saturation)) t->saturation = kSm8475CameraDefaultSaturation;
  if (!isfinite(t->black_level)) t->black_level = kSm8475CameraDefaultBlackLevel;
  if (!isfinite(t->white_level)) t->white_level = kSm8475CameraDefaultWhiteLevel;
  if (!isfinite(t->wb_auto)) t->wb_auto = kSm8475CameraDefaultWBAuto;
  if (!isfinite(t->wb_balance)) t->wb_balance = kSm8475CameraDefaultWBBalance;
  if (!isfinite(t->wb_green_red)) t->wb_green_red = kSm8475CameraDefaultWBGreenRed;
  if (!isfinite(t->flip_h)) t->flip_h = kSm8475CameraDefaultFlipH;
  if (t->exposure_ev < -2.0f) t->exposure_ev = -2.0f;
  if (t->exposure_ev > 2.0f) t->exposure_ev = 2.0f;
  if (t->contrast < 0.25f) t->contrast = 0.25f;
  if (t->contrast > 3.0f) t->contrast = 3.0f;
  if (t->saturation < 0.0f) t->saturation = 0.0f;
  if (t->saturation > 3.0f) t->saturation = 3.0f;
  if (t->black_level < 0.0f) t->black_level = 0.0f;
  if (t->black_level > 128.0f) t->black_level = 128.0f;
  if (t->white_level < 16.0f) t->white_level = 16.0f;
  if (t->white_level > 255.0f) t->white_level = 255.0f;
  if (t->white_level <= t->black_level + 1.0f) {
    t->black_level = 0.0f;
    t->white_level = 255.0f;
  }
  t->wb_auto = t->wb_auto >= 0.5f ? 1.0f : 0.0f;
  if (t->wb_balance < -1.0f) t->wb_balance = -1.0f;
  if (t->wb_balance > 1.0f) t->wb_balance = 1.0f;
  if (t->wb_green_red < -1.0f) t->wb_green_red = -1.0f;
  if (t->wb_green_red > 1.0f) t->wb_green_red = 1.0f;
  t->flip_h = t->flip_h >= 0.5f ? 1.0f : 0.0f;
}

// Returns 1 when a usable global tuning file was read, 0 when *out holds built-ins.
static inline int liuqinTuningLoadDefault(LiuqinIspTuning *out)
{
  LiuqinIspTuning t = liuqinTuningBuiltinDefaults();
  if (!out) return 0;
  *out = t;
  FILE *f = fopen(kLiuqinTuningPath, "r");
  if (!f) return 0;
  char line[256];
  int seen = 0;
  while (fgets(line, sizeof line, f)) {
    char *eq = strchr(line, '=');
    if (!eq) continue;
    *eq = 0;
    char *key = line;
    while (*key == ' ' || *key == '\t') ++key;
    char *kend = key + strlen(key);
    while (kend > key && (kend[-1] == ' ' || kend[-1] == '\t' || kend[-1] == '\r' || kend[-1] == '\n')) --kend;
    *kend = 0;
    char *val = eq + 1;
    while (*val == ' ' || *val == '\t') ++val;
    char *end = NULL;
    errno = 0;
    double v = strtod(val, &end);
    if (end == val || errno) continue;
    if (!strcmp(key, "saturation")) { t.saturation = (float)v; seen |= 1; }
    else if (!strcmp(key, "exposureEV") || !strcmp(key, "exposure")) { t.exposure_ev = (float)v; seen |= 2; }
    else if (!strcmp(key, "contrast")) { t.contrast = (float)v; seen |= 4; }
    else if (!strcmp(key, "black") || !strcmp(key, "blackLevel")) { t.black_level = (float)v; seen |= 8; }
    else if (!strcmp(key, "white") || !strcmp(key, "whiteLevel")) { t.white_level = (float)v; seen |= 16; }
    else if (!strcmp(key, "wbAuto")) { t.wb_auto = (float)v; seen |= 32; }
    else if (!strcmp(key, "wbBalance")) { t.wb_balance = (float)v; seen |= 64; }
    else if (!strcmp(key, "wbGreenRed")) { t.wb_green_red = (float)v; seen |= 128; }
    else if (!strcmp(key, "flipH") || !strcmp(key, "mirror")) { t.flip_h = (float)v; seen |= 256; }
  }
  fclose(f);
  if (!seen) return 0;
  liuqinTuningClamp(&t);
  *out = t;
  return 1;
}

// Write the global preset for every camera client. Returns 0 on success.
static inline int liuqinTuningSaveDefault(const LiuqinIspTuning *in)
{
  if (!in) return -1;
  LiuqinIspTuning t = *in;
  liuqinTuningClamp(&t);
  if (mkdir(kLiuqinTuningDirectory, 0755) != 0 && errno != EEXIST) return -1;
  char tmp[256];
  snprintf(tmp, sizeof tmp, "%s.tmp.%ld", kLiuqinTuningPath, (long)getpid());
  FILE *f = fopen(tmp, "w");
  if (!f) return -1;
  fprintf(f, "saturation=%.6f\nexposureEV=%.6f\ncontrast=%.6f\nblack=%.6f\nwhite=%.6f\n"
             "wbAuto=%.0f\nwbBalance=%.6f\nwbGreenRed=%.6f\nflipH=%.0f\n",
          t.saturation, t.exposure_ev, t.contrast, t.black_level, t.white_level,
          t.wb_auto, t.wb_balance, t.wb_green_red, t.flip_h);
  const int closerc = fclose(f);
  if (closerc != 0) { unlink(tmp); return -1; }
  chmod(tmp, 0644);
  if (rename(tmp, kLiuqinTuningPath) != 0) { unlink(tmp); return -1; }
  return 0;
}
