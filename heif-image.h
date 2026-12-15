// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef IMAGE_NEXT_HEIF_IMAGE_H
#define IMAGE_NEXT_HEIF_IMAGE_H
extern "C" {
#include <libavutil/frame.h>
}
// Primary-image decode including grid and container transforms.
// Caller owns RGB24 (8-bit) or full-range RGB48LE (>8-bit), with NCLX
// primaries/transfer when present. This alone is not HDR output or tone mapping.
bool IsHeifImage(const char *path);
AVFrame *DecodeHeifImage(const char *path);
#endif
