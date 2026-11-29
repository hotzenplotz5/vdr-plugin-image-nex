/*
 * Image plugin to VDR (C++)
 *
 * (C) 2004-2017 Andreas Brachold    <vdr07 at deltab.de>
 *  Created: Thu Aug  5 2004
 *
 * This code is distributed under the terms and conditions of the
 * GNU GENERAL PUBLIC LICENSE. See the file COPYING for details.
 *
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#ifdef HAVE_SWSCALER
extern "C" {
#include <libswscale/swscale.h>
}
#else
#include "libavcodec/imgconvert.h">
#endif
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(51,63,100)
extern "C" {
#include <libavutil/imgutils.h>
}
#endif

#include "encode.h"
#include <vdr/device.h>
#include <vdr/tools.h>

AVCodec *cEncode::m_pavCodec = NULL;

/*******************************************************************************

*/
cEncode::cEncode(unsigned int nNumberOfFramesToEncode)
: m_pImageFilled(NULL)
, m_pImageYUV(NULL)
, m_nNumberOfFramesToEncode(nNumberOfFramesToEncode)
, m_pMPEG(NULL)
, m_pImageRGB(NULL)
{
#if VDRVERSNUM < 20301
    m_bUsePAL = (cDevice::PrimaryDevice()->GetVideoSystem() == vsPAL);
    m_nWidth  = 720;
    m_nHeight = m_bUsePAL ? 576 : 480;
#else
    double aspect = 0;

    cDevice::PrimaryDevice()->GetOsdSize((int&)m_nWidth, (int&)m_nHeight, (double&)aspect);
    if (!m_nWidth || !m_nHeight)
    {
        m_nWidth = 720;
        m_nHeight = 576;
    }
    //fix for small screens
    if (m_nWidth > 720 && m_nWidth < 1920)
    {
        m_nWidth = 1920;
        m_nHeight = 1080;
    }

#endif
//    esyslog("imageplugin: width %d height %d\n",m_nWidth, m_nHeight);
    m_pFrameSizes = new unsigned int[m_nNumberOfFramesToEncode];
    memset (m_pFrameSizes, 0, sizeof(*m_pFrameSizes) * m_nNumberOfFramesToEncode);
    // Just a wild guess: 3 x output image size should be enough for the MPEG
    m_nMaxMPEGSize = m_nWidth * m_nHeight * 3; 

    AllocateBuffers();
}

bool cEncode::Register()
{
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(58,10,100)
    av_register_all();
    avcodec_register_all();
#endif
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(59,0,100)
    m_pavCodec = avcodec_find_encoder(AV_CODEC_ID_MPEG2VIDEO);
#else
    m_pavCodec = (AVCodec*) avcodec_find_encoder(AV_CODEC_ID_MPEG2VIDEO);
#endif
    if (!m_pavCodec) {
        esyslog("imageplugin: Failed to find CODEC_ID_MPEG2VIDEO.\n");
	      return false;
    }
    return true;
}

void cEncode::UnRegister()
{
}

void cEncode::ClearRGBMem()
{
    if(m_pImageRGB)
        memset(m_pImageRGB, 0, m_nWidth * m_nHeight * 3 );
}

/*******************************************************************************

*/
cEncode::~cEncode(void)
{
    ReleaseBuffers();
    if(m_pFrameSizes) {
      delete[] m_pFrameSizes;
      m_pFrameSizes = NULL;
    }
}

/*******************************************************************************

*/
bool cEncode::Encode()
{
    if(!m_pavCodec)
      return false;

    bool bSuccess = false;

    AVCodecContext  *pAVCC = NULL;
    AVFrame         *pAVF = NULL;

    pAVCC = avcodec_alloc_context3(m_pavCodec);
    if (! pAVCC) 
    {
        esyslog("imageplugin: Failed to alloc memory for AVCodecContext.\n");
    }
    else
    {
        pAVF = av_frame_alloc();
        if (! pAVF)
        {
            esyslog("imageplugin: Failed to alloc memory for AVFrame.\n");
        }
        else
        {
            SetupEncodingParameters(pAVCC);
            if (avcodec_open2(pAVCC, m_pavCodec, NULL) < 0)
            {
                esyslog("imageplugin: Couldn't open Codec.\n");
            }
            else
            {
                if (ConvertImageToFrame(pAVF))
                {
                    bSuccess = EncodeFrames(pAVCC, pAVF); 
                }
#if LIBAVUTIL_VERSION_INT < AV_VERSION_INT(55,63,100)
                avcodec_close(pAVCC);
#endif
            }
            av_free(pAVF);
        }
#if LIBAVUTIL_VERSION_INT < AV_VERSION_INT(55,63,100)
        av_free(pAVCC);
#else
        avcodec_free_context(&pAVCC);
#endif
    }
    return bSuccess;
}

void cEncode::SetupEncodingParameters(AVCodecContext *context)
{
    context->bit_rate=1000000; //1000kbit
    context->width  = m_nWidth;
    context->height = m_nHeight;

#if LIBAVCODEC_BUILD >= 4754
        context->time_base=(AVRational){1, (int)GetFrameRate()};
#else
        context->frame_rate=GetFrameRate();
        context->frame_rate_base=1;
#endif
    //IPB //1 => Encode only I-Frames, bigger 
    context->gop_size=m_nNumberOfFramesToEncode-1;
    if(context->gop_size <= 1) {
      context->gop_size = 1;
    }
    context->max_b_frames=1;
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(56,56,100)
    context->flags |= CODEC_FLAG_QSCALE;
#else
    context->flags |= AV_CODEC_FLAG_QSCALE;
#endif
    context->pix_fmt = AV_PIX_FMT_YUV420P;
}

bool cEncode::ConvertImageToFrame(AVFrame *frame)
{
    if(!m_pImageYUV || !m_pImageFilled || !m_pImageRGB || !m_pMPEG) 
    {
        esyslog("imageplugin: Failed to convert MPEG sequence, insufficient memory.\n");
        return false;
    }

    int nSize = m_nWidth*m_nHeight;

    frame->data[0]=m_pImageYUV;
    frame->data[1]=m_pImageYUV+nSize;
    frame->data[2]=m_pImageYUV+nSize+nSize/4;
    frame->linesize[0]= m_nWidth;
    frame->linesize[1]=frame->linesize[2]=m_nWidth/2;
    frame->quality = 1;

    // Convert RGB to YUV 
#if LIBAVUTIL_VERSION_INT < AV_VERSION_INT(51,63,100)
    if(!avpicture_fill((AVPicture*)m_pImageFilled, 
                                    m_pImageRGB, 
                                    AV_PIX_FMT_RGB24, m_nWidth, m_nHeight))
#else
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(57,5,0)
    if(av_image_fill_arrays(((AVPicture*)m_pImageFilled)->data,
                         ((AVPicture*)m_pImageFilled)->linesize,
                         m_pImageRGB,
                         AV_PIX_FMT_RGB24, m_nWidth, m_nHeight, 1) < 0)
#else
    if(av_image_fill_arrays(((AVFrame*)m_pImageFilled)->data,
                         ((AVFrame*)m_pImageFilled)->linesize,
                         m_pImageRGB,
                         AV_PIX_FMT_RGB24, m_nWidth, m_nHeight, 1) < 0)
#endif
#endif
    {
        esyslog("imageplugin: failed avpicture_fill\n");
        return false;
    }
    else
    {
        int result;
#ifndef HAVE_SWSCALER
        result=img_convert((AVPicture*)frame->data, AV_PIX_FMT_YUV420P,
                       (AVPicture*)m_pImageFilled, AV_PIX_FMT_RGB24,
                       m_nWidth, m_nHeight);
#else
        ((AVFrame*)m_pImageFilled)->width = m_nWidth;
        ((AVFrame*)m_pImageFilled)->height = m_nHeight;
        ((AVFrame*)m_pImageFilled)->quality = 1;

        SwsContext* convert_ctx = sws_getContext(m_nWidth, m_nHeight, 
                        AV_PIX_FMT_RGB24, m_nWidth, m_nHeight,
                        AV_PIX_FMT_YUV420P,
#if LIBSWSCALE_VERSION_INT >= AV_VERSION_INT(6,5,0)
                        SWS_FULL_CHR_H_INT | SWS_ACCURATE_RND |
#endif
                        SWS_BICUBIC, NULL, NULL, NULL);

	    if(!convert_ctx) {
            esyslog("imageplugin: failed to initialize swscaler context\n");
            return false;
    	}
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(57,5,0)
	    result=sws_scale(convert_ctx, ((AVPicture*)m_pImageFilled)->data, 
                                      ((AVPicture*)m_pImageFilled)->linesize, 
                         0, m_nHeight, frame->data, frame->linesize);
#else
	    result=sws_scale(convert_ctx, ((AVFrame*)m_pImageFilled)->data, 
                                      ((AVFrame*)m_pImageFilled)->linesize, 
                         0, m_nHeight, frame->data, frame->linesize);
#endif
	    sws_freeContext(convert_ctx);
#endif
        if(result < 0)
        {
            esyslog("imageplugin: failed convert RGB to YUV: %X\n", result);
            return false;
        }
    }
#ifdef TESTCODE
  //example for play "mplayer -demuxer rawvideo -rawvideo w=1920:h=1080:format=iyuv conv.iyuv -loop 0"
  if(frame->data && frame->linesize)
  {
    FILE * inf=fopen("/tmp/fill.rgb", "w");
    FILE * outf=fopen("/tmp/conv.iyuv", "w");

    if(inf) {
      fwrite(((AVFrame*)m_pImageFilled)->data[0], 1, nSize*3 , inf);
      fclose(inf);
    }

    if(outf) {
      fwrite(frame->data[0], 1, nSize+nSize/2 , outf);
      fclose(outf);
    }
  }
#endif
    return true;
}

bool cEncode::EncodeFrames(AVCodecContext *context, AVFrame *frame)
{

    if(!m_pFrameSizes)
    { 
        esyslog("imageplugin: Failed to add MPEG sequence, insufficient memory.\n");
        return false;
    }

    m_nMPEGSize = 0;
    memset(m_pFrameSizes, 0, sizeof(*m_pFrameSizes) * m_nNumberOfFramesToEncode);
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(58,33,100)
    AVPacket packet;
    av_init_packet(&packet);
    packet.data = NULL;
    packet.size = 0;
    AVPacket *outpkt = &packet;
#else
    AVPacket *outpkt = av_packet_alloc();
    if (!outpkt)
        return false;
#endif

    frame->format = context->pix_fmt;
    frame->width = context->width;
    frame->height = context->height;

    unsigned int framesSent = 0;
    unsigned int packetsReceived = 0;
    bool flushed = false;
    bool failed = false;

    while (packetsReceived < m_nNumberOfFramesToEncode) {
        int sent = 0;
        if (framesSent < m_nNumberOfFramesToEncode) {
            frame->pts = framesSent;
            sent = avcodec_send_frame(context, frame);
            if (sent == 0)
                ++framesSent;
            else if (sent != AVERROR(EAGAIN)) {
                esyslog("imageplugin: failed to send encoding frame: %d", sent);
                failed = true;
                break;
            }
        } else if (!flushed) {
            sent = avcodec_send_frame(context, NULL);
            if (sent == 0 || sent == AVERROR_EOF)
                flushed = true;
            else if (sent != AVERROR(EAGAIN)) {
                esyslog("imageplugin: failed to flush encoder: %d", sent);
                failed = true;
                break;
            }
        }

        int err = avcodec_receive_packet(context, outpkt);
        if (err == AVERROR(EAGAIN)) {
            if (sent == AVERROR(EAGAIN) || flushed) {
                esyslog("imageplugin: encoder made no progress");
                failed = true;
                break;
            }
            continue;
        }
        if (err == AVERROR_EOF)
            break;
        if (err < 0) {
            esyslog("imageplugin: failed to receive encoded frame: %d", err);
            failed = true;
            break;
        }

        if (outpkt->size <= 0 || !outpkt->data ||
            (unsigned int)outpkt->size > m_nMaxMPEGSize - m_nMPEGSize) {
            esyslog("imageplugin: invalid or oversized MPEG packet");
            failed = true;
            break;
        }

        memcpy(m_pMPEG + m_nMPEGSize, outpkt->data, outpkt->size);
        m_nMPEGSize += outpkt->size;
        m_pFrameSizes[packetsReceived++] = outpkt->size;
        av_packet_unref(outpkt);
    }

    av_packet_unref(outpkt);
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(58,33,100)
    av_packet_free(&outpkt);
#endif

    if (failed || !packetsReceived || packetsReceived != m_nNumberOfFramesToEncode)
        return false;

    // Append the MPEG sequence end code to the last actual packet.
    if (m_nMaxMPEGSize - m_nMPEGSize < 4) {
        esyslog("imageplugin: failed to add MPEG end sequence, insufficient memory.");
        return false;
    }
    memcpy(m_pMPEG + m_nMPEGSize, "\x00\x00\x01\xb7", 4);
    m_nMPEGSize += 4;
    m_pFrameSizes[packetsReceived - 1] += 4;

#ifdef TESTCODE
    // Dump generate date to file
    Save("/tmp/imagetest.mpg");
#endif

    return true;
}

void cEncode::AllocateBuffers()
{
    if(NULL == (m_pMPEG=(uint8_t *)malloc(m_nMaxMPEGSize*3)) //~1200kb
      || NULL == (m_pImageRGB=(uint8_t *)malloc(m_nWidth*m_nHeight*3))  //~1200kb
      || NULL == (m_pImageFilled=(uint8_t *)malloc(m_nWidth*m_nHeight*3)) //~1200kb
      || NULL == (m_pImageYUV=(uint8_t *)malloc(m_nWidth*m_nHeight*3/2))) //~600kb
    {
        esyslog("imageplugin: Failed to alloc memory for bitmaps.\n");
        return;
    }
}

void cEncode::ReleaseBuffers()
{
    if(m_pImageYUV) 
    {
        free(m_pImageYUV);
        m_pImageYUV = NULL;
    }
  
    if(m_pImageFilled) 
    {
        free(m_pImageFilled);
        m_pImageFilled = NULL;  
    } 
    if(m_pImageRGB)
    {
        free(m_pImageRGB);
        m_pImageRGB = NULL;
    }
    if(m_pMPEG)
    {
        free(m_pMPEG);
        m_pMPEG = NULL;
    }
}


#ifdef TESTCODE
/*******************************************************************************
 Load a PNM Bitmap with 24bit 720x576 direct into encoder memory
*/
bool cEncode::Load(const char* szFileName)
{
  int nSize = m_nWidth*m_nHeight;
  FILE *inf=fopen(szFileName, "r");
  if(inf)
  {
    fseek(inf, 15, SEEK_SET);
    fread(m_pImageRGB, 1, nSize*3, inf);
    fclose(inf);
    return true;
  }
  return false;
}

/*******************************************************************************
 Save encoder memory as file for diagnostics
*/
bool cEncode::Save(const char* szFileName) const
{
  if(Data() && Size())
  {  
	  FILE * outf=fopen(szFileName, "w");
    if(outf) {
      fwrite(Data(), 1, Size(), outf);
      fclose(outf);
      return true;
    }
  }
  return false;
}

/*
// Standalone test of encoder
  int main(){
  cEncode e;
  e.Load("test.pnm");
  e.Encode();
  e.Save("test.mpg");
  return 0;
}
*/
#endif
