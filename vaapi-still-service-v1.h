// SPDX-License-Identifier: MIT
#ifndef VAAPIVIDEO_STILL_SERVICE_H
#define VAAPIVIDEO_STILL_SERVICE_H
#include <cstddef>
#include <cstdint>

// In-process, same-architecture native plugin contract, not a network API.
// Call the named vaapivideo plugin's Service("VaapiVideo-Still-v1.0", &request).
// A true Service return means recognized; accepted is the operation result.
// Acquire: foreground VDR thread, current attached cControl, video-only mode.
// Begin: increasing sequence before enqueueing each new picture; invalidates old work.
// Present: worker thread, borrowed RGB48LE bytes valid for the duration of the call.
// Fallback: current sequence only; retire HDR and queue SDR black, keep the lease.
// A stale worker must never Release a newer request; Release is session teardown.
// Release: after stopping/joining the worker, or when closing the foreground OSD.
// No caller pointers retained; no private FFmpeg/C++ object crosses this boundary.
// A successful Present means queued, not physically displayed.
// Release retires repaint state and requests SDR black if an external picture was queued.
enum class VaapiStillOp : std::uint32_t { Acquire, Begin, Present, Fallback, Release };
struct VaapiStillRequest_v1_0 {
    std::uint32_t size{sizeof(VaapiStillRequest_v1_0)};
    VaapiStillOp op{VaapiStillOp::Acquire};
    const void *control{nullptr};
    std::uint64_t token{0};
    std::uint64_t sequence{0};
    const std::uint8_t *rgb{nullptr};
    std::size_t bytes{0};
    int width{0};
    int height{0};
    int stride{0};
    int primaries{0}; // CICP 9=BT.2020, 12=P3 D65
    int transfer{0};  // CICP 16=PQ, 18=HLG
    bool accepted{false};
};
#endif
