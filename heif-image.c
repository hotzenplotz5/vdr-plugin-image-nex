// SPDX-License-Identifier: GPL-2.0-or-later
#include "heif-image.h"
#include <cstring>
#include <strings.h>
#ifdef HAVE_LIBHEIF
#include <libheif/heif.h>
#include <cstdint>
#include <memory>

namespace {
constexpr int kMaxSide = 16384;
constexpr std::int64_t kMaxPixels = 64000000;
bool FitsImage(int w, int h)
{
    return w > 0 && h > 0 && w <= kMaxSide && h <= kMaxSide &&
           std::int64_t(w) * h <= kMaxPixels;
}
// Both workers share the library lifetime; each decode owns its context.
struct HeifLibrary {
    const bool ready = heif_init(nullptr).code == heif_error_Ok;
    ~HeifLibrary() { if (ready) heif_deinit(); }
};
}
#endif

bool IsHeifImage(const char *path)
{
    const char *ext = path ? std::strrchr(path, '.') : nullptr;
    return ext && (!strcasecmp(ext, ".heic") || !strcasecmp(ext, ".heif") || !strcasecmp(ext, ".avif"));
}

AVFrame *DecodeHeifImage(const char *path)
{
#ifdef HAVE_LIBHEIF
    if (!IsHeifImage(path))
        return nullptr;
    static const HeifLibrary library;
    if (!library.ready)
        return nullptr;
    std::unique_ptr<heif_context, decltype(&heif_context_free)>
        ctx(heif_context_alloc(), heif_context_free);
    if (!ctx)
        return nullptr;
    heif_context_set_maximum_image_size_limit(ctx.get(), kMaxSide);
    heif_context_set_max_decoding_threads(ctx.get(), 1);
    if (heif_context_read_from_file(ctx.get(), path, nullptr).code != heif_error_Ok)
        return nullptr;
    heif_image_handle *primary = nullptr;
    const auto primaryResult = heif_context_get_primary_image_handle(ctx.get(), &primary);
    std::unique_ptr<heif_image_handle, decltype(&heif_image_handle_release)>
        handle(primary, heif_image_handle_release);
    if (primaryResult.code != heif_error_Ok || !handle ||
        !FitsImage(heif_image_handle_get_width(handle.get()),
                   heif_image_handle_get_height(handle.get())))
        return nullptr;
    heif_image *decoded = nullptr;
    const auto result = heif_decode_image(handle.get(), &decoded,
        heif_colorspace_RGB, heif_chroma_interleaved_RGB, nullptr);
    std::unique_ptr<heif_image, decltype(&heif_image_release)>
        image(decoded, heif_image_release);
    if (result.code != heif_error_Ok || !image)
        return nullptr;
    const int w = heif_image_get_width(image.get(), heif_channel_interleaved);
    const int h = heif_image_get_height(image.get(), heif_channel_interleaved);
    if (!FitsImage(w, h))
        return nullptr;
    int pitch = 0;
    const uint8_t *rgb = heif_image_get_plane_readonly(image.get(),
        heif_channel_interleaved, &pitch);
    if (!rgb || pitch < w * 3)
        return nullptr;
    AVFrame *frame = av_frame_alloc();
    if (!frame)
        return nullptr;
    frame->format = AV_PIX_FMT_RGB24;
    frame->width = w;
    frame->height = h;
    frame->color_range = AVCOL_RANGE_JPEG;
    if (av_frame_get_buffer(frame, 32) < 0) {
        av_frame_free(&frame);
        return nullptr;
    }
    for (int y = 0; y < h; ++y)
        std::memcpy(frame->data[0] + std::size_t(y) * frame->linesize[0],
                    rgb + std::size_t(y) * pitch, std::size_t(w) * 3);
    return frame;
#else
    (void)path;
    return nullptr;
#endif
}
