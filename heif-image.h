// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef IMAGE_NEXT_HEIF_IMAGE_H
#define IMAGE_NEXT_HEIF_IMAGE_H
extern "C" {
#include <libavutil/frame.h>
}
// Primary-image decode including grid and container transforms.
// Caller owns the RGB24 frame. This is the existing SDR path, not HDR.
bool IsHeifImage(const char *path);
AVFrame *DecodeHeifImage(const char *path);
#endif
