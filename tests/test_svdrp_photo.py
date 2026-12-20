#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the actual request parser and thread-safe queue without VDR."""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]


class SvdrpPhotoTests(unittest.TestCase):
    def test_parser_and_queue(self):
        with tempfile.TemporaryDirectory() as work:
            exe = pathlib.Path(work) / "test"
            subprocess.run(
                ["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror", "-pthread",
                 "-I", str(ROOT), "-x", "c++", "-", "-o", str(exe)],
                input=r'''
#include "svdrp-photo.h"
#include <cassert>
#include <thread>
int main() {
    using namespace imagenext;
    Play request;
    for (auto bad : {"", "0", "-1 a.jpg", "1x a.jpg", "2147483648 a.jpg",
                     "0 /etc/a.jpg", "0 ../a.jpg", "0 a/../b.jpg",
                     "0 a//b.jpg", "0 a/./b.jpg", "0 a.jpg/",
                     "0 a\\b.jpg", "0 a\nb.jpg"})
        assert(!ParseSvdrpPlay(bad, request));
    assert(!ParseSvdrpPlay(nullptr, request));
    assert(ParseSvdrpPlay("0 Album with spaces/picture.avif", request));
    assert(request.source == 0 && request.path == "Album with spaces/picture.avif");
    assert(!request.slideshow && !request.started);
    SvdrpPhotoQueue queue;
    assert(queue.Status() == "0 IDLE");
    auto id = queue.Submit(request);
    assert(id && queue.Status() == "1 QUEUED");
    assert(!queue.Submit(request));
    std::thread consumer([&]{
        Play play;
        uint64_t ticket = 0;
        assert(queue.Take(play, ticket) && ticket == id);
        assert(play.path == request.path);
        assert(queue.Status() == "1 STARTING");
        assert(!queue.Submit(request));
        queue.Finish(ticket + 1, false);
        assert(queue.Status() == "1 STARTING");
        queue.Finish(ticket, true);
    });
    consumer.join();
    assert(queue.Status() == "1 STARTED");
    auto second = queue.Submit(request);
    assert(second == 2);
    assert(queue.Take(request, id));
    queue.Finish(id, false);
    assert(queue.Status() == "2 FAILED");
    assert(!queue.Take(request, id));
}
''', text=True, check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
