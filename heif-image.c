// SPDX-License-Identifier: GPL-2.0-or-later
#include "heif-image.h"
#include <cstring>
#include <strings.h>
#ifdef HAVE_LIBHEIF
#include <libheif/heif.h>
#include <cstdint>
#include <algorithm>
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
    const int sourceDepth = std::max(heif_image_handle_get_luma_bits_per_pixel(handle.get()),
                                     heif_image_handle_get_chroma_bits_per_pixel(handle.get()));
    const bool highDepth = sourceDepth > 8;
    heif_image *decoded = nullptr;
    const auto result = heif_decode_image(handle.get(), &decoded,
        heif_colorspace_RGB, highDepth ? heif_chroma_interleaved_RRGGBB_LE
                                      : heif_chroma_interleaved_RGB, nullptr);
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
    const int depth = heif_image_get_bits_per_pixel_range(image.get(), heif_channel_interleaved);
    const int pixelBytes = highDepth ? 6 : 3;
    if (!rgb || pitch < w * pixelBytes ||
        (highDepth ? (depth < 9 || depth > 16) : depth != 8))
        return nullptr;
    AVFrame *frame = av_frame_alloc();
    if (!frame)
        return nullptr;
    frame->format = highDepth ? AV_PIX_FMT_RGB48LE : AV_PIX_FMT_RGB24;
    frame->width = w;
    frame->height = h;
    frame->color_range = AVCOL_RANGE_JPEG;
    frame->colorspace = AVCOL_SPC_RGB;
    // NCLX uses the same CICP identifiers as FFmpeg. RGB conversion changes
    // matrix and range, not the source primaries or transfer function.
    heif_color_profile_nclx *rawProfile = nullptr;
    auto profileResult = heif_image_handle_get_nclx_color_profile(handle.get(), &rawProfile);
    if (profileResult.code != heif_error_Ok || !rawProfile) {
        if (rawProfile) heif_nclx_color_profile_free(rawProfile);
        rawProfile = nullptr;
        profileResult = heif_image_get_nclx_color_profile(image.get(), &rawProfile);
    }
    std::unique_ptr<heif_color_profile_nclx, decltype(&heif_nclx_color_profile_free)>
        profile(rawProfile, heif_nclx_color_profile_free);
    if (profileResult.code == heif_error_Ok && profile) {
        const int primaries = static_cast<int>(profile->color_primaries);
        const int transfer = static_cast<int>(profile->transfer_characteristics);
        if (primaries > 0 && primaries < AVCOL_PRI_NB)
            frame->color_primaries = static_cast<AVColorPrimaries>(primaries);
        if (transfer > 0 && transfer < AVCOL_TRC_NB)
            frame->color_trc = static_cast<AVColorTransferCharacteristic>(transfer);
    }
    if (av_frame_get_buffer(frame, 32) < 0) {
        av_frame_free(&frame);
        return nullptr;
    }
    // libheif stores 9–16-bit samples in 16-bit words, with the original
    // sample range. FFmpeg RGB48 uses the full 16-bit range. Normalize
    // without reducing the original precision or introducing an 8-bit stage.
    const std::uint32_t maxSample = (1u << depth) - 1u;
    for (int y = 0; y < h; ++y) {
        auto *dst = frame->data[0] + std::size_t(y) * frame->linesize[0];
        const auto *src = rgb + std::size_t(y) * pitch;
        if (!highDepth) {
            std::memcpy(dst, src, std::size_t(w) * 3);
            continue;
        }
        for (int x = 0; x < w * 3; ++x) {
            const std::uint32_t sample = src[2*x] | (std::uint32_t(src[2*x+1]) << 8);
            const auto value = (std::min(sample, maxSample) * 65535u + maxSample/2) / maxSample;
            dst[2*x] = static_cast<uint8_t>(value);
            dst[2*x+1] = static_cast<uint8_t>(value >> 8);
        }
    }
    return frame;
#else
    (void)path;
    return nullptr;
#endif
}
