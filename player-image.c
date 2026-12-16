/*
 * Image plugin to VDR (C++)
 *
 * (C) 2004-2011 Andreas Brachold    <vdr07 at deltab.de>
 * based on (C) 2003 Kai Tobias Burwieck <kai-at-burwieck.net>
 *
 * This code is distributed under the terms and conditions of the
 * GNU GENERAL PUBLIC LICENSE. See the file COPYING for details.
 *
 */

#include <ctype.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <unistd.h>
#include <signal.h>
#include <wait.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}

#include "player-image.h"
#include "heif-image.h"
#include "photo-color.h"
#include "vaapi-still-service-v1.h"
#include "control-image.h"
#include "setup-image.h"
#include "data-image.h"
#include "image.h"
#include "list.h"
#include <vdr/i18n.h>
#include <vdr/device.h>
#include <vdr/osd.h>
#include <vdr/plugin.h>
#include <cmath>
#include <cstring>
#include <algorithm>

#include "libimage/xpm.h"

namespace {
// Optional same-process service. No link dependency on vaapivideo.
bool CallNativeStill(VaapiStillRequest_v1_0 &request)
{
  cPlugin *plugin = cPluginManager::GetPlugin("vaapivideo");
  return plugin && plugin->Service("VaapiVideo-Still-v1.0", &request) && request.accepted;
}
}

//----------cImagePlayer-------------




cImagePlayer::cImagePlayer(cSlideShow *pCurSlideShow)
: cStillImagePlayer(
 ((ImageSetup.m_bLiveAudio != 0)?pmAudioVideo:pmVideoOnly)
,((ImageSetup.m_bUseDeviceStillPicture != 0)?true:false)
)
, m_bConvertRunning(false)
, m_szError(NULL)
, m_nSourceWidth(0)
, m_nSourceHeight(0)
, m_directOutput(false)
, m_directWidth(0)
, m_directHeight(0)
{
  theSlideShow.Assign(pCurSlideShow);
}

bool cImagePlayer::GetIndex(int &nCurrent, int &nTotal, bool /*bSnapToIFrame*/)
{
  // Notify other status-plugins with one picture as one second
  nCurrent = theSlideShow.ImageCurrent(); 
  // Notify other status-plugins count of picture as totalcount of seconds
  nTotal = theSlideShow.ImageTotal();

  return true;
}

cImagePlayer::~cImagePlayer()
{
  // Detach stops the worker via Activate(false) while the derived
  // player, queue and slideshow are still alive.
  Detach();
  theSlideShow.Shutdown();
}


void cImagePlayer::Activate(bool bOn)
{
  if(bOn) {
    if(theSlideShow.GetImage())
    {
      cStillImagePlayer::Activate(bOn);
    }
  }
  else {
    cStillImagePlayer::Activate(false);
    cMutexLock lock(&m_Mutex);
    ReleaseNativeStillLocked();
  }
}


bool cImagePlayer::NextImage(int nOffset)
{
  return theSlideShow.NextImage(nOffset);
}



bool cImagePlayer::PrevImage(int nOffset)
{
  return theSlideShow.PrevImage(nOffset);
}


bool cImagePlayer::GotoImage(unsigned int nNewPictureIndex)
{
  return theSlideShow.GotoImage(nNewPictureIndex);
}


bool cImagePlayer::Convert(const char *szChange)
{
  cImageData* pImage = theSlideShow.GetImage();
  if(pImage)
  {
    std::unique_ptr<cDecodeRequest> pCmd(new cDecodeRequest);
    pCmd->bClearBackground = true;
    pCmd->nOffLeft = 0; // OSD offset will be handled in DecodeNative
    pCmd->nOffTop = 0;  // OSD offset will be handled in DecodeNative
    pCmd->nTargetWidth = UseWidth();
    pCmd->nTargetHeight = UseHeight();
    pCmd->nZoomFactor = 0; // No zoom
    pCmd->nCropX = 0;      // No crop
    pCmd->nCropY = 0;      // No crop
    
    int rot = 0;
#ifdef HAVE_LIBEXIF
    rot = pImage->DefaultRotate();
#endif
    if (szChange) {
        if (strcmp(szChange, "right") == 0) rot += 90;
        else if (strcmp(szChange, "rotated") == 0) rot += 180;
        else if (strcmp(szChange, "left") == 0) rot += 270;
    }
    pCmd->nRotationAngle = rot % 360;
#ifdef HAVE_LIBEXIF
    pCmd->nMirror = pImage->DefaultMirror();
#endif
  
    pCmd->szSource = strdup(pImage->Name());
  
    Exec(std::move(pCmd));
    return true;
  }
  return false;
}



bool cImagePlayer::ConvertJump(int nOffset)
{
  unsigned int w,h;
  const unsigned int MAX_BILDER = 9;
  // Moderne C++11 Initialisierung (verhindert Speicherfehler)
  cImageData* pImage[MAX_BILDER] = { nullptr };
  int nBilder = theSlideShow.GetJumpNames(nOffset,pImage,MAX_BILDER);
  if(nBilder > 0 
    && pImage[0]) {
      
    unsigned int nMatrix = (nBilder < 5) ? 2 : 3;
  
    for (h = 0; h < nMatrix; ++h) {
        for (w = 0; w < nMatrix && pImage[(h*nMatrix)+w]; ++w) 
        {
          std::unique_ptr<cDecodeRequest> pCmd(new cDecodeRequest);
        
          pCmd->bClearBackground = (w == 0 && h == 0);  
          pCmd->nTargetWidth = UseWidth() / nMatrix;
          pCmd->nTargetHeight = UseHeight() / nMatrix;
          pCmd->nOffLeft = (pCmd->nTargetWidth * w); // Border wird in DecodeNative addiert
          pCmd->nOffTop =  (pCmd->nTargetHeight * h); // Border wird in DecodeNative addiert
        
          pCmd->szSource = strdup(pImage[(h*nMatrix)+w]->Name());
#ifdef HAVE_LIBEXIF
          pCmd->nRotationAngle = pImage[(h*nMatrix)+w]->DefaultRotate();
          pCmd->nMirror = pImage[(h*nMatrix)+w]->DefaultMirror();
#endif
          pCmd->szNumber = '0'+((h*nMatrix)+w)+1;
  
          Exec(std::move(pCmd));
        }
    }
    return true;
  }
  return false;
}


bool cImagePlayer::ConvertZoom(const char *szChange, int nZoomFaktor,
			       int nLeftPos, int nTopPos)
{
  cImageData* pImage = theSlideShow.GetImage();
  if(pImage)
  {
    std::unique_ptr<cDecodeRequest> pCmd(new cDecodeRequest);
    pCmd->bClearBackground = true;
    pCmd->nOffLeft = 0; // OSD offset will be handled in DecodeNative
    pCmd->nOffTop = 0;  // OSD offset will be handled in DecodeNative
    pCmd->nTargetWidth = UseWidth();
    pCmd->nTargetHeight = UseHeight();
    pCmd->nZoomFactor = nZoomFaktor;
    pCmd->nCropX = nLeftPos; // These are pixel offsets in the *zoomed* image
    pCmd->nCropY = nTopPos; // These are pixel offsets in the *zoomed* image

    int rot = 0;
#ifdef HAVE_LIBEXIF
    rot = pImage->DefaultRotate();
#endif
    if (szChange) {
        if (strcmp(szChange, "right") == 0) rot += 90;
        else if (strcmp(szChange, "rotated") == 0) rot += 180;
        else if (strcmp(szChange, "left") == 0) rot += 270;
    }
    pCmd->nRotationAngle = rot % 360;
#ifdef HAVE_LIBEXIF
    pCmd->nMirror = pImage->DefaultMirror();
#endif
  
    pCmd->szSource = strdup(pImage->Name());
  
    Exec(std::move(pCmd));
    return true;
  }
  return false;
}

bool cImagePlayer::DecodeNative(cDecodeRequest* pShell)
{
    if(!pShell || pShell->bClearBackground)
      m_StillImage.ClearRGBMem();

    if (!pShell || !pShell->szSource) return false;

    if (pShell->nTargetWidth == 0) pShell->nTargetWidth = 1;
    if (pShell->nTargetHeight == 0) pShell->nTargetHeight = 1;

    AVFormatContext *fmt_ctx = nullptr;
    AVCodecContext *codec_ctx = nullptr;
    AVFrame *frame = nullptr;
    bool decoded = false;
    if (IsHeifImage(pShell->szSource)) {
        frame = DecodeHeifImage(pShell->szSource);
        if (!frame) return false;
        decoded = true;
    } else {
        if (avformat_open_input(&fmt_ctx, pShell->szSource, nullptr, nullptr) < 0) return false;
        if (avformat_find_stream_info(fmt_ctx, nullptr) < 0) { avformat_close_input(&fmt_ctx); return false; }

        int video_stream_idx = -1;
        for (unsigned int i = 0; i < fmt_ctx->nb_streams; i++) {
            if (fmt_ctx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                video_stream_idx = i;
                break;
            }
        }
        if (video_stream_idx == -1) { avformat_close_input(&fmt_ctx); return false; }

        AVCodecParameters *codecpar = fmt_ctx->streams[video_stream_idx]->codecpar;
        const AVCodec *codec = avcodec_find_decoder(codecpar->codec_id);
        if (!codec) {
            avformat_close_input(&fmt_ctx);
            return false;
        }
        codec_ctx = avcodec_alloc_context3(codec);
        if (!codec_ctx) {
            avformat_close_input(&fmt_ctx);
            return false;
        }
        if (avcodec_parameters_to_context(codec_ctx, codecpar) < 0 ||
            avcodec_open2(codec_ctx, codec, nullptr) < 0) {
            avcodec_free_context(&codec_ctx);
            avformat_close_input(&fmt_ctx);
            return false;
        }

        frame = av_frame_alloc();
        AVPacket *pkt = av_packet_alloc();
        if (!frame || !pkt) {
            if(frame) av_frame_free(&frame);
            if(pkt) av_packet_free(&pkt);
            avcodec_free_context(&codec_ctx);
            avformat_close_input(&fmt_ctx);
            return false;
        }

        // Decode fully native from source into AVFrame
        while (av_read_frame(fmt_ctx, pkt) >= 0) {
            if (pkt->stream_index == video_stream_idx) {
                avcodec_send_packet(codec_ctx, pkt);
                // The official FFmpeg standard requires an unconditional inner loop here
                while (true) {
                    int recv_ret = avcodec_receive_frame(codec_ctx, frame);
                    if (recv_ret == 0) {
                        decoded = true;
                        break;
                    }
                    if (recv_ret == AVERROR(EAGAIN) || recv_ret == AVERROR_EOF || recv_ret < 0)
                        break;
                }
            }
            av_packet_unref(pkt);
            if (decoded) break;
        }
        if (!decoded) {
            avcodec_send_packet(codec_ctx, nullptr);
            if (avcodec_receive_frame(codec_ctx, frame) == 0) {
                decoded = true;
            }
        }
        av_packet_free(&pkt);
    }

    if (decoded) {
        const auto colorProfile = IsHeifImage(pShell->szSource)
            ? PhotoSdrProfileFor(frame) : PhotoSdrProfile{};
        // Image Scale and Aspect Ratio logic
        int src_w = frame->width;
        int src_h = frame->height;
        if (src_w <= 0 || src_h <= 0) {
            esyslog("imageplugin: decoded frame has invalid dimensions (%dx%d)", src_w, src_h);
            av_frame_free(&frame);
            avcodec_free_context(&codec_ctx);
            avformat_close_input(&fmt_ctx);
            return false;
        }
        
        int rot_w = src_w;
        int rot_h = src_h;
        if (pShell->nRotationAngle == 90 || pShell->nRotationAngle == 270) {
            rot_w = src_h;
            rot_h = src_w;
        }

        int crop_x = 0;
        int crop_y = 0;
        int crop_w = rot_w;
        int crop_h = rot_h;

        if (pShell->nZoomFactor > 0) {
            // Store original dimensions for zoom calculations in control
            m_nSourceWidth = rot_w;
            m_nSourceHeight = rot_h;
            // Calculate the crop window in the *original* image dimensions
            // pShell->nCropX and pShell->nCropY are offsets in the *zoomed* image.
            // We need to convert these to offsets in the *original* image for sws_scale.
            crop_x = pShell->nCropX / pShell->nZoomFactor;
            crop_y = pShell->nCropY / pShell->nZoomFactor;

            // The width and height of the crop window in the original image
            // This is the portion of the original image that, when zoomed, fills the target area.
            crop_w = pShell->nTargetWidth / pShell->nZoomFactor;
            crop_h = pShell->nTargetHeight / pShell->nZoomFactor;

            // Ensure crop dimensions don't exceed original image dimensions
            crop_x = std::max(0, std::min(crop_x, rot_w - 1));
            crop_y = std::max(0, std::min(crop_y, rot_h - 1));
            crop_w = std::min(crop_w, rot_w - crop_x);
            crop_h = std::min(crop_h, rot_h - crop_y);
            if (crop_w <= 0) crop_w = 1; // Avoid zero dimension
            if (crop_h <= 0) crop_h = 1; // Avoid zero dimension
        }
        // If nZoomFactor is 0, crop_x, crop_y, crop_w, crop_h remain initialized to full image dimensions.
        else {
            m_nSourceWidth = rot_w;
            m_nSourceHeight = rot_h;
            if (crop_w <= 0) crop_w = 1;
            if (crop_h <= 0) crop_h = 1;
        }

        // VDR Output Aspect Ratio Correction (Fixes distorted/stretched images)
        double pixelAspect = 1.0;
        int dummyW, dummyH;
        if (cDevice::PrimaryDevice())
            cDevice::PrimaryDevice()->GetOsdSize(dummyW, dummyH, pixelAspect);
        if (pixelAspect <= 0.0) pixelAspect = 1.0;

        // Calculate Pixel Aspect Ratio (Non-square pixels on TVs, e.g. 720x576 to 16:9)
        double aspect_src_cropped = (double)crop_w / crop_h;
        double adjusted_src_aspect = aspect_src_cropped / pixelAspect;

        double aspect_dst = (double)pShell->nTargetWidth / pShell->nTargetHeight;
        int scaled_w = pShell->nTargetWidth;
        int scaled_h = pShell->nTargetHeight;
        
        // Calculate letterboxing or pillarboxing using the adjusted physical aspect
        if (adjusted_src_aspect > aspect_dst) {
            scaled_h = pShell->nTargetWidth / adjusted_src_aspect;
        } else {
            scaled_w = pShell->nTargetHeight * adjusted_src_aspect;
        }
        if (scaled_w <= 0) scaled_w = 1;
        if (scaled_h <= 0) scaled_h = 1;

        // Calculate final OSD offsets, including borders and centering
        int osd_offset_x = pShell->nOffLeft + m_StillImage.GetBorderWidth() + (pShell->nTargetWidth - scaled_w) / 2;
        int osd_offset_y = pShell->nOffTop + m_StillImage.GetBorderHeight() + (pShell->nTargetHeight - scaled_h) / 2;

        // Strict boundary checks to prevent any potential buffer overflow
        if (osd_offset_x < 0) osd_offset_x = 0;
        if (osd_offset_y < 0) osd_offset_y = 0;
        if (osd_offset_x + scaled_w > (int)m_StillImage.GetWidth()) scaled_w = m_StillImage.GetWidth() - osd_offset_x;
        if (osd_offset_y + scaled_h > (int)m_StillImage.GetHeight()) scaled_h = m_StillImage.GetHeight() - osd_offset_y;
        if (scaled_w <= 0 || scaled_h <= 0) {
            av_frame_free(&frame);
            avcodec_free_context(&codec_ctx);
            avformat_close_input(&fmt_ctx);
            return false;
        }

        // Preserve the HEIF/AVIF high-depth RGB frame through orientation,
        // crop and scaling. Other existing source paths retain RGB24.
        const AVPixelFormat workingFormat = frame->format == AV_PIX_FMT_RGB48LE
            ? AV_PIX_FMT_RGB48LE : AV_PIX_FMT_RGB24;
        const int pixelBytes = workingFormat == AV_PIX_FMT_RGB48LE ? 6 : 3;
        AVFrame *rgb_frame = nullptr;
        if (IsHeifImage(pShell->szSource) && frame->format == workingFormat &&
            frame->linesize[0] >= src_w * pixelBytes && av_frame_is_writable(frame)) {
            // The HEIF adapter already owns correctly packed full-range RGB.
            // Transfer its reference instead of allocating another full image.
            rgb_frame = frame;
            frame = nullptr;
        } else {
            rgb_frame = av_frame_alloc();
            if (rgb_frame) {
                rgb_frame->format = workingFormat;
                rgb_frame->width = src_w;
                rgb_frame->height = src_h;
            }
            if (!rgb_frame || av_frame_get_buffer(rgb_frame, 0) < 0) {
                av_frame_free(&rgb_frame);
                av_frame_free(&frame);
                avcodec_free_context(&codec_ctx);
                avformat_close_input(&fmt_ctx);
                return false;
            }
            SwsContext *sws_ctx_rgb = sws_getContext(
                src_w, src_h, (AVPixelFormat)frame->format,
                src_w, src_h, workingFormat,
                SWS_BILINEAR, nullptr, nullptr, nullptr
            );
            const int rows = sws_ctx_rgb ?
                sws_scale(sws_ctx_rgb, frame->data, frame->linesize, 0, src_h,
                          rgb_frame->data, rgb_frame->linesize) : 0;
            sws_freeContext(sws_ctx_rgb);
            av_frame_free(&frame);
            if (rows != src_h) {
                esyslog("imageplugin: RGB conversion failed");
                av_frame_free(&rgb_frame);
                avcodec_free_context(&codec_ctx);
                avformat_close_input(&fmt_ctx);
                return false;
            }
        }

        AVFrame *rot_frame = rgb_frame;
        if (pShell->nRotationAngle > 0) {
            rot_frame = av_frame_alloc();
            if (!rot_frame) {
                av_frame_free(&rgb_frame);
                av_frame_free(&frame);
                avcodec_free_context(&codec_ctx);
                avformat_close_input(&fmt_ctx);
                return false;
            }
            rot_frame->format = workingFormat;
            rot_frame->width = rot_w;
            rot_frame->height = rot_h;
            if (av_frame_get_buffer(rot_frame, 0) == 0) {
                int src_linesize = rgb_frame->linesize[0];
                int dst_linesize = rot_frame->linesize[0];
                uint8_t *src_data = rgb_frame->data[0];
                uint8_t *dst_data = rot_frame->data[0];

                if (pShell->nRotationAngle == 90) {
                    for (int y = 0; y < src_h; y++) {
                        uint8_t *src_row = src_data + y * src_linesize;
                        int dst_x = src_h - 1 - y;
                        for (int x = 0; x < src_w; x++) {
                            memcpy(dst_data + x * dst_linesize + dst_x * pixelBytes, src_row + x * pixelBytes, pixelBytes);
                        }
                    }
                } else if (pShell->nRotationAngle == 180) {
                    for (int y = 0; y < src_h; y++) {
                        uint8_t *src_row = src_data + y * src_linesize;
                        int dst_y = src_h - 1 - y;
                        uint8_t *dst_row = dst_data + dst_y * dst_linesize;
                        for (int x = 0; x < src_w; x++) {
                            int dst_x = src_w - 1 - x;
                            memcpy(dst_row + dst_x * pixelBytes, src_row + x * pixelBytes, pixelBytes);
                        }
                    }
                } else if (pShell->nRotationAngle == 270) {
                    for (int y = 0; y < src_h; y++) {
                        uint8_t *src_row = src_data + y * src_linesize;
                        int dst_x = y;
                        for (int x = 0; x < src_w; x++) {
                            int dst_y = src_w - 1 - x;
                            memcpy(dst_data + dst_y * dst_linesize + dst_x * pixelBytes, src_row + x * pixelBytes, pixelBytes);
                        }
                    }
                }
                av_frame_free(&rgb_frame);
            } else {
                av_frame_free(&rot_frame);
                av_frame_free(&rgb_frame);
                av_frame_free(&frame);
                avcodec_free_context(&codec_ctx);
                avformat_close_input(&fmt_ctx);
                return false;
            }
        }

        // EXIF orientations 2/4/5/7 require a mirror in addition to rotation.
        // Apply the mirror to the *rotated* RGB frame before scaling/cropping.
        if (pShell->nMirror == 1) {
            for (int y = 0; y < rot_frame->height; ++y) {
                uint8_t *row = rot_frame->data[0] + y * rot_frame->linesize[0];
                for (int x = 0; x < rot_frame->width / 2; ++x) {
                    uint8_t *a = row + x * pixelBytes;
                    uint8_t *b = row + (rot_frame->width - 1 - x) * pixelBytes;
                    for (int channel = 0; channel < pixelBytes; ++channel)
                        std::swap(a[channel], b[channel]);
                }
            }
        } else if (pShell->nMirror == 2) {
            for (int y = 0; y < rot_frame->height / 2; ++y) {
                uint8_t *a = rot_frame->data[0] + y * rot_frame->linesize[0];
                uint8_t *b = rot_frame->data[0] + (rot_frame->height - 1 - y) * rot_frame->linesize[0];
                for (int x = 0; x < rot_frame->width * pixelBytes; ++x)
                    std::swap(a[x], b[x]);
            }
        }

        int linesize[4] = { (int)m_StillImage.GetWidth() * 3, 0, 0, 0 };
        uint8_t *dest[4] = { m_StillImage.GetRGBMem() + (osd_offset_y * m_StillImage.GetWidth() + osd_offset_x) * 3, nullptr, nullptr, nullptr };
        uint8_t *src_slice_ptr[AV_NUM_DATA_POINTERS] = {0};
        src_slice_ptr[0] = rot_frame->data[0] + crop_y * rot_frame->linesize[0] + crop_x * pixelBytes;
        int rows = 0;
        if (colorProfile.enabled) {
            if (ScaleTaggedPhoto(colorProfile, workingFormat, src_slice_ptr[0],
                                 rot_frame->linesize[0], crop_w, crop_h,
                                 dest[0], linesize[0], scaled_w, scaled_h, false, SWS_BICUBIC))
                rows = scaled_h;
        } else {
            SwsContext *sws_ctx = sws_getContext(
                crop_w, crop_h, workingFormat,
                scaled_w, scaled_h, AV_PIX_FMT_RGB24,
                SWS_BICUBIC, nullptr, nullptr, nullptr);
            if (sws_ctx)
                rows = sws_scale(sws_ctx, src_slice_ptr, rot_frame->linesize,
                                 0, crop_h, dest, linesize);
            sws_freeContext(sws_ctx);
        }
        if (rows == scaled_h && workingFormat == AV_PIX_FMT_RGB48LE &&
            std::abs(pixelAspect - 1.0) < .001) {
            pShell->nativePresented = TryNativeStill(pShell, src_slice_ptr[0],
                rot_frame->linesize[0], crop_w, crop_h, osd_offset_x, osd_offset_y,
                scaled_w, scaled_h, static_cast<int>(colorProfile.primaries),
                static_cast<int>(colorProfile.transfer));
        }
        av_frame_free(&rot_frame);
        if (rows != scaled_h) {
            esyslog("imageplugin: still image color/scale conversion failed");
            av_frame_free(&frame);
            avcodec_free_context(&codec_ctx);
            avformat_close_input(&fmt_ctx);
            return false;
        }

        if(pShell->szNumber && ImageSetup.m_bShowNumbers) {
            cXPM::Overlay(pShell->szNumber, m_StillImage.GetRGBMem(),
              m_StillImage.GetWidth(), m_StillImage.GetHeight(),
              cXPM::TopRight, osd_offset_x, osd_offset_y, scaled_w, scaled_h);
        }
    }

    av_frame_free(&frame);
    avcodec_free_context(&codec_ctx);
    avformat_close_input(&fmt_ctx);

    return decoded;
}

////////////////////////////////////////////////////////////////////////////////
/** void cImagePlayer::ExecFailed()
Show a precompiled Image if Exec can't find a converted Image
@param  - char* szErr
@return - nothing */
void cImagePlayer::ExecFailed(cDecodeRequest* pShell,const char* szErr)
{
    if(!pShell || pShell->bClearBackground)
      m_StillImage.ClearRGBMem();
    
    // Merge Errorimage with Encoder-Memory
    if(pShell && pShell->szNumber)
      cXPM::Overlay('s',m_StillImage.GetRGBMem(),
          m_StillImage.GetWidth(),m_StillImage.GetHeight(),
          cXPM::Center,pShell->nOffLeft,pShell->nOffTop,pShell->nTargetWidth,pShell->nTargetHeight);
    else
      cXPM::Error(m_StillImage.GetRGBMem(),
        m_StillImage.GetWidth(),m_StillImage.GetHeight());


  // Store Message for OSD-Thread
  {
    cMutexLock lock(&m_MutexErr);
      if(m_szError)
        free(m_szError);
      m_szError = strdup(szErr);
  }
}

////////////////////////////////////////////////////////////////////////////////
/** void cImagePlayer::ErrorMsg()
ThreadSafe Method to show messages from Worker thread,
this functions is called only from cImageControl::ProcessKey(kNone)
@return - nothing */
void cImagePlayer::ErrorMsg()
{
  char* szErr = nullptr;
  {
    cMutexLock lock(&m_MutexErr);
    szErr = m_szError;
    m_szError = nullptr;
  }
  if(szErr)
  {  
    OSD_ErrorMsg(szErr);
    free(szErr);
  }
}

const char* cImagePlayer::FileName(void) const
{ 
  cImageData* pImage = theSlideShow.GetImage();
  return pImage?pImage->Name():nullptr;
}

void cImagePlayer::Exec(std::unique_ptr<cDecodeRequest> pCmd)
{
  if (!pCmd)
    return;
  cMutexLock lock(&m_Mutex);
  if (m_queue.size() >= m_queue.max_size())
    return;
  if (pCmd->szSource) {
    m_bConvertRunning = true;
    if (pCmd->bClearBackground) {
      ++m_pictureGeneration;
      {
        cMutexLock pictureLock(&m_pictureMutex);
        m_pendingPicture.reset();
        m_pendingNativeStill = false;
      }
      if (m_nativeStillToken) {
        VaapiStillRequest_v1_0 request;
        request.op = VaapiStillOp::Begin;
        request.token = m_nativeStillToken;
        request.sequence = ++m_nativeStillSequence;
        if (!CallNativeStill(request))
          ReleaseNativeStillLocked();
      }
    }
    pCmd->generation = m_pictureGeneration;
    pCmd->nativeToken = m_nativeStillToken;
    pCmd->nativeSequence = m_nativeStillSequence;
  }
  m_queue.add(std::move(pCmd));
}

void cImagePlayer::EnableNativeStill(const cControl *control)
{
  // Explicit OSD/MPEG-2 choices and the existing Live Audio mode are unchanged.
  if (!control || !IsAttached() || !m_directOutput.load() ||
      ImageSetup.m_nPictureOutput != 0 || ImageSetup.m_bLiveAudio)
    return;
  cMutexLock lock(&m_Mutex);
  if (m_nativeStillToken)
    return;
  VaapiStillRequest_v1_0 request;
  request.control = control;
  if (CallNativeStill(request)) {
    m_nativeStillToken = request.token;
    isyslog("imageplugin: optional native HDR still output available");
  }
}

void cImagePlayer::ReleaseNativeStillLocked()
{
  if (!m_nativeStillToken)
    return;
  VaapiStillRequest_v1_0 request;
  request.op = VaapiStillOp::Release;
  request.token = m_nativeStillToken;
  m_nativeStillToken = 0;
  if (!CallNativeStill(request))
    dsyslog("imageplugin: native still release unavailable or already retired");
}

bool cImagePlayer::TryNativeStill(cDecodeRequest *request, const uint8_t *source,
                                 int stride, int cropW, int cropH, int x, int y,
                                 int width, int height, int primaries, int transfer)
{
  if (!request->nativeToken || !request->nativeSequence ||
      !m_directOutput.load() || !request->bClearBackground || request->szNumber ||
      (primaries != 9 && primaries != 12) || (transfer != 16 && transfer != 18))
    return false;
  {
    cMutexLock lock(&m_Mutex);
    if (request->nativeToken != m_nativeStillToken ||
        request->generation != m_pictureGeneration)
      return false;
  }
  // Preserve the established crop/rotation and border/letterbox geometry,
  // but scale directly from the high-depth source rather than the SDR canvas.
  const int canvasW = static_cast<int>(m_StillImage.GetWidth());
  const int canvasH = static_cast<int>(m_StillImage.GetHeight());
  if (!source || canvasW <= 0 || canvasH <= 0 || width <= 0 || height <= 0 ||
      cropW <= 0 || cropH <= 0 || x < 0 || y < 0 ||
      x + width > canvasW || y + height > canvasH || stride < cropW * 6)
    return false;
  const double scale = std::min({3840.0/canvasW, 2160.0/canvasH,
      std::max(1.0, std::min(static_cast<double>(cropW)/width,
                            static_cast<double>(cropH)/height))});
  const int outW = std::max(1, static_cast<int>(std::lround(canvasW*scale)));
  const int outH = std::max(1, static_cast<int>(std::lround(canvasH*scale)));
  const int left = std::min(outW-1, static_cast<int>(std::lround(x*scale)));
  const int top = std::min(outH-1, static_cast<int>(std::lround(y*scale)));
  const int fitW = std::max(1, std::min(outW-left,
      static_cast<int>(std::lround(width*scale))));
  const int fitH = std::max(1, std::min(outH-top,
      static_cast<int>(std::lround(height*scale))));
  AVFrame *canvas = av_frame_alloc();
  if (!canvas) return false;
  canvas->format = AV_PIX_FMT_RGB48LE;
  canvas->width = outW;
  canvas->height = outH;
  if (av_frame_get_buffer(canvas, 32) < 0) {
    av_frame_free(&canvas);
    return false;
  }
  for (int row = 0; row < outH; ++row)
    std::memset(canvas->data[0] + size_t(row)*canvas->linesize[0], 0,
                size_t(outW)*6);
  SwsContext *sws = sws_getContext(cropW, cropH, AV_PIX_FMT_RGB48LE,
                                  fitW, fitH, AV_PIX_FMT_RGB48LE,
                                  SWS_BICUBIC, nullptr, nullptr, nullptr);
  const uint8_t *src[4] = {source, nullptr, nullptr, nullptr};
  const int srcStride[4] = {stride, 0, 0, 0};
  uint8_t *dst[4] = {canvas->data[0] + size_t(top)*canvas->linesize[0]+left*6,
                     nullptr, nullptr, nullptr};
  const int dstStride[4] = {canvas->linesize[0], 0, 0, 0};
  const int rows = sws ? sws_scale(sws, src, srcStride, 0, cropH, dst, dstStride) : 0;
  sws_freeContext(sws);
  bool presented = false;
  if (rows == fitH) {
    VaapiStillRequest_v1_0 frame;
    frame.op = VaapiStillOp::Present;
    frame.token = request->nativeToken;
    frame.sequence = request->nativeSequence;
    frame.rgb = canvas->data[0];
    frame.bytes = size_t(outH-1)*canvas->linesize[0]+size_t(outW)*6;
    frame.width = outW;
    frame.height = outH;
    frame.stride = canvas->linesize[0];
    frame.primaries = primaries;
    frame.transfer = transfer;
    presented = CallNativeStill(frame);
  }
  av_frame_free(&canvas);
  return presented;
}

void cImagePlayer::SetDirectOutput(bool enabled, int width, int height)
{
  // Only called by the foreground cControl when an OSD is opened/closed.
  cMutexLock lock(&m_Mutex);
  m_directOutput.store(false);
  ++m_pictureGeneration;
  ReleaseNativeStillLocked();
  {
    cMutexLock pictureLock(&m_pictureMutex);
    m_pendingPicture.reset();
    m_pendingNativeStill = false;
  }
  m_directWidth.store(width);
  m_directHeight.store(height);
  if (enabled) {
    m_StillImage.EncodeRequired(false);
    m_directOutput.store(true);
  }
}

std::shared_ptr<cImage> cImagePlayer::TakeDirectPicture(bool &native)
{
  cMutexLock lock(&m_pictureMutex);
  native = m_pendingNativeStill;
  m_pendingNativeStill = false;
  std::shared_ptr<cImage> frame;
  frame.swap(m_pendingPicture);
  return frame;
}

bool cImagePlayer::PublishDirectPicture(const cDecodeRequest *request)
{
  {
    cMutexLock lock(&m_Mutex);
    if (request->generation != m_pictureGeneration || !m_directOutput.load())
      return true;
  }
  const int width = m_directWidth.load();
  const int height = m_directHeight.load();
  const int sourceWidth = static_cast<int>(m_StillImage.GetWidth());
  const int sourceHeight = static_cast<int>(m_StillImage.GetHeight());
  uint8_t *rgb = m_StillImage.GetRGBMem();
  if (width <= 0 || height <= 0 || sourceWidth <= 0 || sourceHeight <= 0 || !rgb)
    return false;

  std::shared_ptr<cImage> image = std::make_shared<cImage>(cSize(width, height));
  if (!image || !image->Data())
    return false;

  // VDR's cImage uses ARGB tColor; BGRA is the corresponding FFmpeg
  // byte layout on little-endian VDR platforms. Unlike MPEG-2, this
  // transfer keeps the decoded image in a lossless 32-bit OSD bitmap.
  SwsContext *scaler = sws_getContext(
      sourceWidth, sourceHeight, AV_PIX_FMT_RGB24,
      width, height, AV_PIX_FMT_BGRA,
      SWS_BICUBIC, nullptr, nullptr, nullptr);
  if (!scaler)
    return false;

  const uint8_t *source[4] = {rgb, nullptr, nullptr, nullptr};
  int sourceStride[4] = {sourceWidth * 3, 0, 0, 0};
  uint8_t *destination[4] = {
      reinterpret_cast<uint8_t*>(const_cast<tColor*>(image->Data())),
      nullptr, nullptr, nullptr
  };
  int destinationStride[4] = {width * static_cast<int>(sizeof(tColor)), 0, 0, 0};
  const int rows = sws_scale(scaler, source, sourceStride, 0, sourceHeight,
                             destination, destinationStride);
  sws_freeContext(scaler);
  if (rows != height)
    return false;

  // Output state may have changed while the background conversion ran.
  if (!m_directOutput.load() || width != m_directWidth.load() ||
      height != m_directHeight.load())
    return true;
  {
    cMutexLock lock(&m_Mutex);
    if (request->generation != m_pictureGeneration)
      return true;
    cMutexLock pictureLock(&m_pictureMutex);
    if (m_directOutput.load()) {
      m_pendingNativeStill = false;
      m_pendingPicture = image;
    }
  }
  return true;
}

bool cImagePlayer::Worker(bool bDoIt)
{
  bool bQueueEmpty;
  std::unique_ptr<cDecodeRequest> pShell;
  
  { // Protect the queue ++
    cMutexLock lock(&m_Mutex);
    if(bDoIt && !m_queue.empty()) {
      pShell = std::move(m_queue.front());
      m_queue.erase(m_queue.begin());
    }
    bQueueEmpty = m_queue.empty();
  } // ++

  if(!pShell) 
  {
    m_bConvertRunning = m_StillImage.EncodeRequired();
    return bQueueEmpty;
  }  

  if(pShell->szSource) {
    const bool decoded = DecodeNative(pShell.get());
    if (!decoded) {
      esyslog("imageplugin: native decoding failed for '%s'", pShell->szSource);
      ExecFailed(pShell.get(), tr("Image couldn't load"));
    }

    if (pShell->nativeToken && !pShell->nativePresented) {
      VaapiStillRequest_v1_0 request;
      request.op = VaapiStillOp::Fallback;
      request.token = pShell->nativeToken;
      request.sequence = pShell->nativeSequence;
      // Stale sequence fallback is intentionally rejected by the provider.
      if (!CallNativeStill(request))
        dsyslog("imageplugin: native still fallback not queued (stale or unavailable)");
    }
    if (m_directOutput.load()) {
      if (pShell->nativePresented) {
        cMutexLock lock(&m_Mutex);
        if (m_directOutput.load() && pShell->generation == m_pictureGeneration &&
            pShell->nativeToken == m_nativeStillToken) {
          cMutexLock pictureLock(&m_pictureMutex);
          m_pendingPicture.reset();
          m_pendingNativeStill = true;
          return bQueueEmpty;
        }
      }
      if (!PublishDirectPicture(pShell.get())) {
        // If the direct transfer cannot be created, resume the existing
        // MPEG-2 renderer rather than leaving a black screen.
        esyslog("imageplugin: direct OSD transfer failed; resuming MPEG-2 output");
        {
          cMutexLock lock(&m_Mutex);
          // A newer foreground request/mode may have superseded the failed
          // conversion. Do not disable its output or release its HDR lease.
          if (pShell->generation != m_pictureGeneration)
            return bQueueEmpty;
          m_directOutput.store(false);
          ReleaseNativeStillLocked();
        }
        m_StillImage.EncodeRequired(true);
      } else if (!m_directOutput.load()) {
        // The foreground OSD may have been closed while we were decoding.
        // Keep a valid legacy picture behind the newly opened menu.
        m_StillImage.EncodeRequired(true);
      }
    } else {
      m_StillImage.EncodeRequired(true);
    }
  } 
  return bQueueEmpty;
}
