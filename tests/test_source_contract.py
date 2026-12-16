#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Dependency-free source contract checks for the VDR image-next fork.

Run: python3 -m unittest discover -s tests -v
These checks do not replace compilation or an OSD integration test.
"""
from pathlib import Path
import re
import unittest
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]


def source(name):
    return (ROOT / name).read_text(encoding="utf-8")


class ImageGridContractTests(unittest.TestCase):
    def test_skindesigner_template_matches_registered_view(self):
        plugin = source("image.c")
        name = re.search(r'structure->name\s*=\s*"([^"]+)"', plugin).group(1)
        view = re.search(r'RegisterRootView\("([^"]+)"\)', plugin).group(1)
        template = ROOT / "skindesigner" / f"plug-{name}-{view}.xml"
        self.assertTrue(template.is_file())
        root = ET.parse(template).getroot()
        self.assertEqual(root.tag, "displayplugin")
        self.assertEqual([e.attrib["name"] for e in root.findall("grid")], ["imagegrid"])
        self.assertEqual(
            [e.attrib["name"] for e in root.findall("viewelement")],
            ["background", "header"],
        )

        for grid in root.findall("grid"):
            for area in grid.findall("area"):
                for attr in ("x", "y", "width", "height", "layer"):
                    self.assertIn(attr, area.attrib)

        required = ("{title}", "{thumbnail}", "{albumname}", "{is_folder}", "{current}")
        for token in required:
            self.assertIn(token, plugin)
        for token in ("{title}", "{thumbnail}", "{albumname}", "{current}"):
            self.assertIn(token, template.read_text(encoding="utf-8"))

    def test_grid_geometry_uses_normalized_coordinates(self):
        grid = source("menu-image.c")
        self.assertIn("double itemWidth = 1.0 / columns", grid)
        self.assertIn("double itemHeight = 1.0 / rows", grid)
        self.assertNotIn("double itemWidth = 100.0 / columns", grid)
        self.assertIn("imagegrid->SetGrid(idxOnPage, x, y, itemWidth, itemHeight)", grid)
        self.assertIn("int firstVisible = startRow * columns", grid)

    def test_native_fallback_is_not_skindesigner_dependent(self):
        plugin = source("image.c")
        grid = source("menu-image.c")
        self.assertIn("return new cMenuImageGrid(ImageSources.GetSource())", plugin)
        self.assertIn("fallbackGrid = new cMenuImageGrid(source)", grid)
        self.assertIn("if (fallbackGrid) return fallbackGrid->ProcessKey(Key)", grid)
        self.assertIn("#ifdef HAVE_SKINDESIGNER", source("menu-image.h"))

    def test_thumbnails_are_bounded_and_refreshable(self):
        grid = source("menu-image.c")
        self.assertIn("MAX_CACHE_BYTES = 64U * 1024U * 1024U", grid)
        self.assertIn("ThumbCacheKey(req.path, req.w, req.h) != req.key", grid)
        self.assertIn("req.generation != g_CacheGeneration.load()", grid)
        self.assertIn("mkstemp(tempThumbPath)", grid)
        self.assertNotIn("/tmp/vdr_thumb_%u_%zu.jpg", grid)

    def test_exif_orientation_reaches_all_image_displays(self):
        player = source("player-image.c")
        self.assertEqual(player.count("DefaultRotate()"), 3)
        self.assertEqual(player.count("DefaultMirror()"), 3)
        self.assertIn("if (pShell->nMirror == 1)", player)
        self.assertIn("else if (pShell->nMirror == 2)", player)
        self.assertIn("GetRotationFromExifData(path, rotation, mirror)", source("menu-image.c"))

    def test_no_implicit_root_source_or_folder_cover_writes(self):
        self.assertNotIn('new cFileSource("/", "Root"', source("image.c"))
        data = source("data.c")
        self.assertNotIn("ExtractExifThumbnail(firstJpgPath", data)
        self.assertNotIn("ExifThread->AddTask", data)

    def test_direct_osd_uses_foreground_thread(self):
        control = source("control-image.c")
        player = source("player-image.c")
        worker = source("liboutput/stillimage.c")
        setup = source("setup-image.c")
        self.assertIn("cOsdProvider::NewOsd(0, 0)", control)
        self.assertIn("tArea area = {0, 0, width - 1, height - 1, 32}", control)
        self.assertIn("osd->CanHandleAreas(&area, 1)", control)
        self.assertIn("cImageControl::DrawPictureOsd", control)
        self.assertIn("m_pictureOsd->DrawImage", control)
        self.assertIn("TakeDirectPicture(native)", control)
        self.assertNotIn("cOsdProvider::NewOsd", player)
        self.assertIn("PublishDirectPicture(pShell.get())", player)
        self.assertIn("AV_PIX_FMT_BGRA", player)
        self.assertIn("if (player->DirectOutput())", worker)
        self.assertIn("m_nPictureOutput = 0", setup)
        self.assertIn('ParseInteger("PictureOutput"', setup)
        self.assertIn('SetupStore("PictureOutput"', setup)
        self.assertIn("return bQueueEmpty", player)

    def test_replay_control_opens_osd_after_vdr_attach(self):
        # VDR's cControl::Attach() attaches the player but never calls
        # cControl::Show(). An image launched from a SuiteOSD menu must open
        # its fullscreen OSD after that menu returns osEnd.
        control = source("control-image.c")
        header = source("control-image.h")
        self.assertIn("bool m_pictureOutputInitialized;", header)
        self.assertIn("m_pictureOutputInitialized(false)", control)
        self.assertIn("m_pictureOutputInitialized = true;", control)
        self.assertIn("SetNeedsFastResponse(true);", control)
        self.assertIn("SetNeedsFastResponse(false);", control)
        picture = control.split("void cImageControl::DrawPictureOsd(void)", 1)[1].split("void cImageControl::ShowOSD()", 1)[0]
        self.assertIn("SetNeedsFastResponse(false);", picture)

        self.assertIn(
            "if (!m_pictureOutputInitialized && player && player->IsAttached())",
            control,
        )
        process = control.split("eOSState cImageControl::ProcessKey(eKeys nKey)", 1)[1]
        self.assertLess(process.index("    Show();"), process.index("  SlideImage();"))
        self.assertIn("cControl::Launch(pControl)", control)
        self.assertNotIn("Show();", control.split("void cImageControl::SetSlideShow(cSlideShow * pNewSlideShow, bool autoplay)", 1)[1].split("cImageControl::cImageControl(", 1)[0])

    def test_back_stops_replay_even_during_decode(self):
        control = source("control-image.c")
        stop = control.split("eOSState cImageControl::ProcessKeyStopped()", 1)[1].split("void cImageControl::ProcessKeyBeginJump()", 1)[0]
        self.assertNotIn("IsConvertRunning()", stop)
        self.assertIn("return osEnd;", stop)
        destructor = control.split("cImageControl::~cImageControl()", 1)[1].split("void cImageControl::Show", 1)[0]
        self.assertLess(destructor.index("Stop();"), destructor.index("Hide();"))
        player = source("player-image.c").split("cImagePlayer::~cImagePlayer()", 1)[1].split("void cImagePlayer::Activate", 1)[0]
        self.assertLess(player.index("Detach();"), player.index("theSlideShow.Shutdown();"))

    def test_suiteosd_native_photo_services(self):
        bridge = source("image-next-service-v1.h")
        impl = source("image-next-service.c")
        plugin = source("image.c")
        player = source("control-image.c")
        for service in ("ImageNext-Browse-v1.0", "ImageNext-Thumbnail-v1.0",
                        "ImageNext-Play-v1.0"):
            self.assertIn(service, bridge)
        for action in ("BrowseSource(", "LoadThumbnail(", "StartPlayback("):
            self.assertIn(action, impl)
        self.assertIn("HandleImageNextSuiteService(Id, Data)", plugin)
        self.assertIn("WithinSource(", impl)
        self.assertIn("realpath(", impl)
        self.assertIn("IsFileWithinSource(src, picture->Name())", impl)
        self.assertIn("slideshow->Del(picture)", impl)
        self.assertIn('segment == ".."', impl)
        self.assertIn("ImageNextCachedThumbnail(", impl)
        self.assertIn("slideshow->Load(false)", impl)
        self.assertIn("bool cSlideShow::Load(bool recursive)", source("data-image.c"))
        self.assertIn("return Load(true);", source("data-image.c"))
        self.assertIn("bool Load(bool recursive);", source("data-image.h"))
        self.assertIn("0, recursive);", source("data-image.c"))
        self.assertIn("cImageControl::SetSlideShow(slideshow, request.slideshow)", impl)
        self.assertIn("SetSlideShow(cSlideShow * pNewSlideShow, bool autoplay)", player)
        self.assertIn("m_bSlideShowActiv = autoplay", player)

    def test_webp_is_admitted_by_existing_scan_and_native_services(self):
        service = source("image-next-service.c")
        predicate = service.split("bool IsPhoto(", 1)[1].split("bool BrowseSource(", 1)[0]
        self.assertIn('".webp"', predicate)
        self.assertIn("std::tolower", predicate)
        default = re.search(r'spec = "([^"]+)";', source("data.c")).group(1).split()
        self.assertIn("*.webp", default)
        self.assertIn("*.webp", source("debian/imagesources.conf"))
        self.assertIn("*.webp", source("examples/imagesources.conf"))
        self.assertIn("IsPhoto(relative)", service)
        self.assertEqual(service.count("!IsPhoto(request.path)"), 2)
        self.assertIn("m_DirItem.Source->Include()", source("data-image.c"))
        self.assertIn("avformat_open_input", source("player-image.c"))
        self.assertIn("avformat_open_input", source("menu-image.c"))

    def test_high_depth_geometry_retains_sample_width(self):
        player = source("player-image.c")
        self.assertIn("AV_PIX_FMT_RGB48LE", player)
        self.assertIn("rot_frame->format = workingFormat", player)
        self.assertIn("crop_w, crop_h, workingFormat", player)
        self.assertIn("crop_x * pixelBytes", player)
        self.assertIn("rgb_frame = frame;", player)
        self.assertIn("std::min(crop_x, rot_w - 1)", player)
        self.assertIn("rows != scaled_h", player)
        self.assertIn("channel < pixelBytes", player)
        self.assertIn("scaled_w, scaled_h, AV_PIX_FMT_RGB24", player)
        self.assertIn("heif_image_get_bits_per_pixel_range", source("heif-image.c"))

    def test_optional_native_hdr_uses_existing_owner_and_fallback(self):
        player = source("player-image.c")
        control = source("control-image.c")
        self.assertIn('cPluginManager::GetPlugin("vaapivideo")', player)
        self.assertIn('"VaapiVideo-Still-v1.0"', player)
        self.assertIn("ImageSetup.m_nPictureOutput != 0 || ImageSetup.m_bLiveAudio", player)
        self.assertIn("request.op = VaapiStillOp::Begin", player)
        self.assertIn("request.op = VaapiStillOp::Fallback", player)
        self.assertIn("request.op = VaapiStillOp::Release", player)
        self.assertIn("pShell->generation == m_pictureGeneration", player)
        self.assertIn("request->generation != m_pictureGeneration", player)
        self.assertIn("pShell->nativePresented = TryNativeStill", player)
        self.assertIn("!request->bClearBackground || request->szNumber", player)
        self.assertIn("m_pictureNative ? 0x00000000 : 0xFF000000", control)
        activate = player.split("void cImagePlayer::Activate(bool bOn)", 1)[1].split("bool cImagePlayer::NextImage", 1)[0]
        self.assertLess(activate.index("cStillImagePlayer::Activate(false)"), activate.index("ReleaseNativeStillLocked()"))
        self.assertNotIn("vaapivideo", source("Makefile"))

    def test_build_without_skindesigner_and_version(self):
        makefile = source("Makefile")
        self.assertIn("WITH_SKINDESIGNER ?= auto", makefile)
        self.assertIn("-DHAVE_SKINDESIGNER", makefile)
        self.assertIn("LIBSKINDESIGNERAPIVERSION", makefile)
        self.assertIn("$(DEPFILE): Makefile", makefile)
        version = source("VERSION").strip()
        self.assertRegex(version, r"^\d+\.\d+\.\d+(?:-(?:dev|rc\d+))?$")
        self.assertIn("VERSION := $(strip $(shell cat VERSION))", makefile)
        self.assertIn('IMAGE_PLUGIN_VERSION=\'"$(VERSION)"\'', makefile)
        self.assertIn("static const char *VERSION        = IMAGE_PLUGIN_VERSION;", source("image.c"))


if __name__ == "__main__":
    unittest.main()
