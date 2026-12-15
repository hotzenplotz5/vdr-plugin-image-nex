#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Decode generated HEIF primary images through the production RGB adapter."""
import pathlib
import shlex
import struct
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]

def u16(value):
    return struct.pack(">H", value)

def u32(value):
    return struct.pack(">I", value)

def atom(kind, payload):
    return u32(8 + len(payload)) + kind + payload

def full(kind, payload, version=0):
    return atom(kind, bytes((version, 0, 0, 0)) + payload)

def mp4_payload(path, kind):
    raw = path.read_bytes()
    marker = raw.index(kind)
    size = int.from_bytes(raw[marker-4:marker], "big")
    return raw[marker+4:marker-4+size]

def photo(red, blue, rotated, grid, avif=False, depth=8):
    codec = b"av01" if avif else b"hvc1"
    config = b"av1C" if avif else b"hvcC"
    brand = b"avif" if avif else b"heic"
    entries = [(1, codec, mp4_payload(red, b"mdat"))]
    if grid:
        entries.append((2, codec, mp4_payload(blue, b"mdat")))
        entries.append((3, b"grid", b"\x00\x00\x00\x01" + u16(128) + u16(64)))
    primary = 3 if grid else 1
    props = [atom(config, mp4_payload(red, config)),
             full(b"ispe", u32(64)+u32(64)),
             full(b"pixi", bytes((3, depth, depth, depth)))]
    if grid:
        props.append(full(b"ispe", u32(128)+u32(64)))
    if rotated:
        props.append(atom(b"irot", b"\x01"))
    association = u32(len(entries))
    for ident, kind, _ in entries:
        indices = [0x81, 2, 3] if kind == codec else [4, 3]
        if rotated and ident == primary:
            indices.append(len(props))
        association += u16(ident) + bytes([len(indices), *indices])
    properties = atom(b"iprp", atom(b"ipco", b"".join(props)) +
                      full(b"ipma", association))
    item_info = full(b"iinf", u16(len(entries)) + b"".join(
        full(b"infe", u16(i)+u16(0)+kind+b"\x00", version=2)
        for i, kind, _ in entries))
    handler = full(b"hdlr", u32(0)+b"pict"+bytes(12)+b"Image\x00")
    reference = full(b"iref", atom(b"dimg", u16(3)+u16(2)+u16(1)+u16(2))) if grid else b""
    header = atom(b"ftyp", brand+u32(0)+b"mif1"+brand)
    def metadata(offset):
        loc = b"\x44\x00" + u16(len(entries))
        for ident, _, payload in entries:
            loc += u16(ident)+u16(0)+u16(1)+u32(offset)+u32(len(payload))
            offset += len(payload)
        return full(b"meta", handler + full(b"pitm", u16(primary)) +
                    full(b"iloc", loc) + item_info + reference + properties)
    meta = metadata(len(header)+len(metadata(0))+8)
    return header+meta+atom(b"mdat", b"".join(p for _, _, p in entries))

def run():
    with tempfile.TemporaryDirectory(prefix="image-next-heif-") as directory:
        root = pathlib.Path(directory)
        probe = root / "probe.cxx"
        probe.write_text(r'''
#include "heif-image.h"
#ifdef HAVE_LIBHEIF
#include "photo-color.h"
#include <libswscale/swscale.h>
#include <vector>
#endif
#include <cstdio>
#include <cstdlib>
int main(int argc, char **argv) {
    if ((argc != 2 && argc != 3) || !IsHeifImage(argv[1])) return 1;
    AVFrame *f = DecodeHeifImage(argv[1]);
    if (!f) return 2;
#ifdef HAVE_LIBHEIF
    if (argc == 3) {
        const auto profile = PhotoSdrProfileFor(f);
        const int expected = std::atoi(argv[2]);
        if (!profile.enabled || profile.primaries != AVCOL_PRI_BT2020 ||
            int(profile.transfer) != expected) {
            std::fprintf(stderr,"NCLX_MISMATCH enabled=%d primaries=%d transfer=%d expected=%d\n",
                         int(profile.enabled),int(profile.primaries),int(profile.transfer),expected);
            av_frame_free(&f); return 3;
        }
        std::vector<uint8_t> rgb(f->width*f->height*3);
        if (!ScaleTaggedPhoto(profile,static_cast<AVPixelFormat>(f->format),
                              f->data[0],f->linesize[0],f->width,f->height,
                              rgb.data(),f->width*3,f->width,f->height,false,SWS_BICUBIC)) {
            av_frame_free(&f); return 4;
        }
        std::printf("%d %d 3\n",f->width,f->height);
        std::fwrite(rgb.data(),1,rgb.size(),stdout);
        av_frame_free(&f);
        return 0;
    }
#endif
    const int bytes = f->format == AV_PIX_FMT_RGB48LE ? 6 : 3;
    std::printf("%d %d %d\n", f->width, f->height, bytes);
    for (int y = 0; y < f->height; ++y)
        std::fwrite(f->data[0] + y * f->linesize[0], bytes, f->width, stdout);
    av_frame_free(&f);
    return 0;
}
''')
        flags = shlex.split(subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "libheif", "libavutil", "libswscale"], text=True))
        exe = root / "probe"
        subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-DHAVE_LIBHEIF",
                        "-I", str(ROOT), str(probe), str(ROOT / "heif-image.c"),
                        str(ROOT / "photo-color.c"), "-o", str(exe), *flags], check=True, timeout=60)
        no_heif = root / "probe-no-heif"
        avutil = shlex.split(subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "libavutil"], text=True))
        subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra",
                        "-I", str(ROOT), str(probe), str(ROOT / "heif-image.c"),
                        "-o", str(no_heif), *avutil], check=True, timeout=60)
        color_test = root / "color-test"
        color_flags = shlex.split(subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "libswscale", "libavutil"], text=True))
        subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT), str(ROOT / "tests/photo-color-test.cxx"),
                        str(ROOT / "photo-color.c"), "-o", str(color_test),
                        *color_flags], check=True, timeout=60)
        subprocess.run([str(color_test)], check=True, timeout=30)
        for color in ("red", "blue"):
            subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i",
                            f"color={color}:size=64x64", "-frames:v", "1",
                            "-c:v", "libx265", "-x265-params",
                            "pools=1:frame-threads=1:log-level=error",
                            "-tag:v", "hvc1", str(root / (color + ".mp4"))],
                           check=True, timeout=45)
            subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i",
                            f"color={color}:size=64x64", "-frames:v", "1",
                            "-c:v", "libaom-av1", "-still-picture", "1",
                            "-cpu-used", "8", "-threads", "1", "-pix_fmt", "yuv420p",
                            str(root / (color + ".avif"))], check=True, timeout=45)
        for filename, grid, rotate, width, height in (
            ("single.HEIC", False, False, 64, 64),
            ("grid.heic", True, False, 128, 64),
            ("rotated.heif", True, True, 64, 128),
            ("single.AVIF", False, False, 64, 64),
            ("grid.avif", True, False, 128, 64),
            ("rotated.avif", True, True, 64, 128)):
            path = root / filename
            avif = path.suffix.lower() == ".avif"
            if avif and not grid:
                path.write_bytes((root / "red.avif").read_bytes())
            else:
                ext = ".avif" if avif else ".mp4"
                path.write_bytes(photo(root/("red"+ext), root/("blue"+ext), rotate, grid, avif))
            assert subprocess.run([str(no_heif), str(path)], timeout=10).returncode == 2
            result = subprocess.check_output([str(exe), str(path)], timeout=15)
            size, rgb = result.split(b"\n", 1)
            assert size == f"{width} {height} 3".encode(), size
            assert len(rgb) == width*height*3
            def pixel(x, y):
                index = 3*(y*width+x)
                return rgb[index:index+3]
            def red(p):
                return p[0] > 200 and p[2] < 40
            def blue(p):
                return p[2] > 200 and p[0] < 40
            if rotate:
                assert blue(pixel(30, 20)) and red(pixel(30, 100))
            elif grid:
                assert red(pixel(20, 30)) and blue(pixel(100, 30))
            else:
                assert red(pixel(30, 30))
        # Lossless 10-bit AV1 still, with a luma ramp that exercises the
        # low two bits. A reduction to RGB24 would lose this precision.
        ramp = root / "ramp.yuv"
        luma = [64 + (y*64+x) % 877 for y in range(64) for x in range(64)]
        ramp.write_bytes(struct.pack("<" + "H" * (64*64+2*32*32),
                                    *(luma + [512]*(2*32*32))))
        ten = root / "ten.avif"
        subprocess.run(["ffmpeg", "-v", "error", "-f", "rawvideo",
                        "-pixel_format", "yuv420p10le", "-video_size", "64x64",
                        "-i", str(ramp), "-frames:v", "1", "-c:v", "libaom-av1",
                        "-still-picture", "1", "-crf", "0", "-b:v", "0",
                        "-cpu-used", "8", "-threads", "1", "-color_range", "tv",
                        "-colorspace", "bt709", "-color_primaries", "bt709",
                        "-color_trc", "bt709", str(ten)], check=True, timeout=45)
        reference = None
        for name, grid, rotated, w, h in (
            ("ten.avif", False, False, 64, 64),
            ("ten-grid.avif", True, False, 128, 64),
            ("ten-rotated.avif", True, True, 64, 128)):
            p = root / name
            if grid:
                p.write_bytes(photo(ten, ten, rotated, grid, True, 10))
            out = subprocess.check_output([str(exe), str(p)], timeout=15)
            size, pixels = out.split(b"\n", 1)
            assert size == f"{w} {h} 6".encode(), size
            assert len(pixels) == w*h*6
            samples = struct.unpack("<" + "H" * (w*h*3), pixels)
            assert max(samples) > 50000, max(samples)
            assert min(samples) < 5000, min(samples)
            assert len(set(samples[::3])) > 256, "lost original 10-bit gradations"
            if not grid:
                reference = samples
            else:
                for x, y in ((5, 5), (35, 18), (60, 53)):
                    expected = reference[3*(y*64+x)]
                    # irot=1 rotates counter-clockwise; both tiles are identical.
                    dx, dy = (y, 127-x) if rotated else (x, y)
                    assert abs(samples[3*(dy*w+dx)] - expected) < 512
        print("IMAGE_NEXT_AVIF_10BIT_PRIMARY_GRID=PASS")
        # Real tagged AVIF sources: carry decoder NCLX into the shared
        # thumbnail/full-picture SDR transform, not just synthetic frames.
        bars = root / "hdr-bars.yuv"
        levels = [64, 160, 280, 400, 520, 640, 780, 940]
        bars.write_bytes(struct.pack("<" + "H" * (64*64+2*32*32),
                        *([levels[x//8] for y in range(64) for x in range(64)] +
                          [512]*(2*32*32))))
        for transfer, code in (("smpte2084", 16), ("arib-std-b67", 18)):
            hdr = root / (transfer + ".avif")
            subprocess.run(["ffmpeg", "-v", "error", "-f", "rawvideo",
                            "-pixel_format", "yuv420p10le", "-video_size", "64x64",
                            "-i", str(bars), "-frames:v", "1",
                            "-vf", "setparams=range=limited:color_primaries=bt2020:"
                                   "color_trc=" + transfer + ":colorspace=bt2020nc",
                            "-c:v", "libaom-av1",
                            "-still-picture", "1", "-crf", "0", "-b:v", "0",
                            "-cpu-used", "8", "-threads", "1", "-color_range", "tv",
                            "-colorspace", "bt2020nc", "-color_primaries", "bt2020",
                            "-color_trc", transfer, str(hdr)], check=True, timeout=45)
            # Verify the muxed container actually declares the desired color
            # profile before attributing a mismatch to the production decoder.
            colr = mp4_payload(hdr, b"colr")
            assert colr[:4] == b"nclx", colr.hex()
            actual = struct.unpack(">HHH", colr[4:10])
            assert actual == (9, code, 9), (transfer, actual, colr.hex())
            result = subprocess.check_output([str(exe), str(hdr), str(code)], timeout=15)
            size, rgb = result.split(b"\n", 1)
            assert size == b"64 64 3" and len(rgb) == 64*64*3
            samples = [rgb[3*(32*64+8*i+4)] for i in range(8)]
            assert samples == sorted(samples) and len(set(samples)) >= 7, samples
            assert samples[-1] >= 245 and samples[0] <= 5, samples
        print("IMAGE_NEXT_AVIF_NCLX_SDR=PASS")

        bad = root / "bad.heic"
        bad.write_bytes(b"invalid")
        result = subprocess.run([str(exe), str(bad)], capture_output=True, timeout=10)
        assert result.returncode == 2 and not result.stdout
        print("IMAGE_NEXT_HEIF_AVIF_PRIMARY_GRID_ROTATION=PASS")

if __name__ == "__main__":
    run()
