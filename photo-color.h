// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef IMAGE_NEXT_PHOTO_COLOR_H
#define IMAGE_NEXT_PHOTO_COLOR_H
extern "C" {
#include <libavutil/frame.h>
}
// Explicit NCLX profiles only; unsupported/untagged sources use the old path.
// Peak is a conservative full-image channel bound in units of 203 cd/m2.
struct PhotoSdrProfile {
    AVColorPrimaries primaries = AVCOL_PRI_UNSPECIFIED;
    AVColorTransferCharacteristic transfer = AVCOL_TRC_UNSPECIFIED;
    double peak = 1.0;
    bool enabled = false;
};
PhotoSdrProfile PhotoSdrProfileFor(const AVFrame *frame);
bool ScaleTaggedPhoto(const PhotoSdrProfile &profile, AVPixelFormat format,
                      const uint8_t *source, int stride, int width, int height,
                      uint8_t *destination, int destinationStride,
                      int outputWidth, int outputHeight, bool bgra, int flags);
#endif
