/*
 * Single pending SVDRP photo request, handed off to the VDR main thread.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef VDR_IMAGE_NEXT_SVDRP_PHOTO_H
#define VDR_IMAGE_NEXT_SVDRP_PHOTO_H

#include "image-next-service-v1.h"
#include <climits>
#include <mutex>
#include <utility>

namespace imagenext {

inline bool ParseSvdrpPlay(const char *option, Play &request)
{
    if (!option || *option < '0' || *option > '9') return false;
    int index = 0;
    while (*option >= '0' && *option <= '9') {
        int digit = *option++ - '0';
        if (index > (INT_MAX - digit) / 10) return false;
        index = index * 10 + digit;
    }
    if (*option != ' ' && *option != '\t') return false;
    while (*option == ' ' || *option == '\t') ++option;
    std::string path(option);
    if (path.empty() || path.size() > 4096 || path.front() == '/' ||
        path.back() == '/' || path.find('\\') != std::string::npos)
        return false;
    for (unsigned char c : path)
        if (c < 32 || c == 127) return false;
    for (size_t start = 0; start < path.size();) {
        auto end = path.find('/', start);
        auto part = path.substr(start, end == std::string::npos ? end : end - start);
        if (part.empty() || part == "." || part == "..") return false;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    request = Play{};
    request.source = index;
    request.path = std::move(path);
    return true;
}

class SvdrpPhotoQueue {
    std::mutex mutex;
    Play pending;
    uint64_t id = 0;
    enum State { Idle, Queued, Starting, Started, Failed };
    State state = Idle;
public:
    uint64_t Submit(Play request)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == Queued || state == Starting) return 0;
        pending = std::move(request);
        state = Queued;
        if (++id == 0) ++id;
        return id;
    }

    bool Take(Play &request, uint64_t &ticket)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state != Queued) return false;
        request = std::move(pending);
        ticket = id;
        state = Starting;
        return true;
    }

    void Finish(uint64_t ticket, bool success)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == Starting && ticket == id)
            state = success ? Started : Failed;
    }

    std::string Status()
    {
        std::lock_guard<std::mutex> lock(mutex);
        const char *names[] = {"IDLE", "QUEUED", "STARTING", "STARTED", "FAILED"};
        return std::to_string(id) + " " + names[state];
    }
};

} // namespace imagenext
#endif
