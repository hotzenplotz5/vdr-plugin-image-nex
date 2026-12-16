// SPDX-License-Identifier: GPL-2.0-or-later
#include "photo-color.h"
extern "C" {
#include <libswscale/swscale.h>
}
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace {
constexpr double ReferenceWhite = 203.0;
struct Rgb { double r, g, b; };
double unit(double x) { return std::max(0.0, std::min(1.0, x)); }
bool hdr(AVColorTransferCharacteristic t) {
    return t == AVCOL_TRC_SMPTE2084 || t == AVCOL_TRC_ARIB_STD_B67;
}
double linear(double x, AVColorTransferCharacteristic t) {
    x = unit(x);
    if (t == AVCOL_TRC_SMPTE2084) {
        // ST 2084 EOTF, absolute luminance in cd/m2.
        constexpr double m1 = 2610.0/16384, m2 = 2523.0/32;
        constexpr double c1 = 3424.0/4096, c2 = 2413.0/128, c3 = 2392.0/128;
        const double p = std::pow(x, 1/m2);
        return (10000.0/ReferenceWhite) *
            std::pow(std::max(0.0,p-c1)/(c2-c3*p),1/m1);
    }
    if (t == AVCOL_TRC_ARIB_STD_B67) {
        // ARIB B67 inverse OETF. OOTF is applied to RGB together below.
        constexpr double a=.17883277, b=.28466892, c=.55991073;
        return x <= .5 ? x*x/3 : (std::exp((x-c)/a)+b)/12;
    }
    if (t == AVCOL_TRC_IEC61966_2_1)
        return x <= .04045 ? x/12.92 : std::pow((x+.055)/1.055,2.4);
    if (t == AVCOL_TRC_LINEAR) return x;
    // BT.709 / BT.2020 SDR OETF inverse.
    const double alpha = t == AVCOL_TRC_BT2020_12 ? 1.0993 : 1.099;
    const double beta = t == AVCOL_TRC_BT2020_12 ? .0181 : .018;
    return x < 4.5*beta ? x/4.5 : std::pow((x+alpha-1)/alpha,1/.45);
}
double luma(Rgb c) { return .2126*c.r+.7152*c.g+.0722*c.b; }
Rgb to709(Rgb v, AVColorPrimaries p) {
    // Linear-light D65 RGB primary conversion, independent of output plugin.
    if (p == AVCOL_PRI_BT2020)
        return {1.660491*v.r-.587641*v.g-.072850*v.b,
                -.124550*v.r+1.132900*v.g-.008349*v.b,
                -.018151*v.r-.100579*v.g+1.118730*v.b};
    if (p == AVCOL_PRI_SMPTE432)
        return {1.224940*v.r-.224940*v.g,
                -.042057*v.r+1.042057*v.g,
                -.019638*v.r-.078636*v.g+1.098274*v.b};
    return v;
}
double sourceLuma(Rgb v, AVColorPrimaries p) {
    if (p == AVCOL_PRI_BT2020) return .2627*v.r+.6780*v.g+.0593*v.b;
    if (p == AVCOL_PRI_SMPTE432) return .228975*v.r+.691739*v.g+.079287*v.b;
    return luma(v);
}
double shoulder(double y, double peak) {
    // Continuous, monotonic shoulder with unit slope at the knee.
    // 203 cd/m2 is reference white; do not lift dark photos to full white.
    if (peak <= 1 || y <= .5) return unit(y);
    const double a = .5*(peak-.5)/(peak-1);
    const double d = std::max(0.0,y-.5);
    return unit(.5+d/(1+d/a));
}
Rgb fitGamut(Rgb c, double y) {
    // Move out-of-gamut channels toward equal-luminance neutral instead
    // of independently clipping them, which changes hue and luminance.
    const double lo=std::min(c.r,std::min(c.g,c.b));
    const double hi=std::max(c.r,std::max(c.g,c.b));
    double s=1;
    if (lo<0) s=std::min(s,y/(y-lo));
    if (hi>1) s=std::min(s,(1-y)/(hi-y));
    return {y+s*(c.r-y),y+s*(c.g-y),y+s*(c.b-y)};
}
unsigned read16(const uint8_t *p) { return p[0] | (unsigned(p[1])<<8); }
int bytes(AVPixelFormat f) {
    return f==AV_PIX_FMT_RGB24 ? 3 : f==AV_PIX_FMT_RGB48LE ? 6 : 0;
}
bool packed(AVPixelFormat f,const uint8_t *p,int stride,int w,int h) {
    return bytes(f) && p && w>0 && h>0 && w<=16384 && h<=16384 &&
           stride>=w*bytes(f);
}
}
PhotoSdrProfile PhotoSdrProfileFor(const AVFrame *frame) {
    PhotoSdrProfile p;
    if (!frame) return p;
    p.primaries=frame->color_primaries;
    p.transfer=frame->color_trc;
    if (p.primaries!=AVCOL_PRI_BT709 && p.primaries!=AVCOL_PRI_BT2020 &&
        p.primaries!=AVCOL_PRI_SMPTE432) return p;
    if (!hdr(p.transfer) && p.transfer!=AVCOL_TRC_BT709 &&
        p.transfer!=AVCOL_TRC_BT2020_10 && p.transfer!=AVCOL_TRC_BT2020_12 &&
        p.transfer!=AVCOL_TRC_IEC61966_2_1 && p.transfer!=AVCOL_TRC_LINEAR) return p;
    const auto fmt=static_cast<AVPixelFormat>(frame->format);
    if (!packed(fmt,frame->data[0],frame->linesize[0],frame->width,frame->height)) return p;
    // Existing sRGB/BT.709 primaries + sRGB transfer need no conversion.
    if (p.primaries==AVCOL_PRI_BT709 && p.transfer==AVCOL_TRC_IEC61966_2_1) return p;
    p.enabled=true;
    if (!hdr(p.transfer)) return p;
    unsigned maximum=0;
    for (int y=0;y<frame->height;++y) {
        const uint8_t *row=frame->data[0]+size_t(y)*frame->linesize[0];
        for (int x=0;x<frame->width*3;++x)
            maximum=std::max(maximum,fmt==AV_PIX_FMT_RGB24 ? unsigned(row[x])*257 : read16(row+2*x));
    }
    p.peak=linear(maximum/65535.0,p.transfer);
    // HLG reference display assumption: 1000 nits, system gamma 1.2.
    if (p.transfer==AVCOL_TRC_ARIB_STD_B67)
        p.peak=1000.0/ReferenceWhite*std::pow(p.peak,1.2);
    p.peak=std::max(1.0,p.peak);
    return p;
}
bool ScaleTaggedPhoto(const PhotoSdrProfile &p,AVPixelFormat fmt,
                      const uint8_t *source,int stride,int w,int h,
                      uint8_t *destination,int dstStride,int ow,int oh,bool bgra,int flags) {
    const int outBytes=bgra?4:3;
    if (!p.enabled || !packed(fmt,source,stride,w,h) || !destination ||
        ow<=0 || oh<=0 || ow>8192 || oh>8192 || int64_t(ow)*oh>16777216 ||
        dstStride<ow*outBytes) return false;
    AVFrame *scaled=av_frame_alloc();
    if (!scaled) return false;
    scaled->format=AV_PIX_FMT_RGB48LE;
    scaled->width=ow; scaled->height=oh;
    if (av_frame_get_buffer(scaled,32)<0) { av_frame_free(&scaled); return false; }
    SwsContext *sws=sws_getContext(w,h,fmt,ow,oh,AV_PIX_FMT_RGB48LE,flags,nullptr,nullptr,nullptr);
    const uint8_t *src[4]={source,nullptr,nullptr,nullptr};
    const int strides[4]={stride,0,0,0};
    const int rows=sws?sws_scale(sws,src,strides,0,h,scaled->data,scaled->linesize):0;
    sws_freeContext(sws);
    if (rows!=oh) { av_frame_free(&scaled); return false; }
    // Only the target-size packed intermediate, never a full-size float image.
    // LUTs avoid evaluating transfer powers for every individual component.
    std::vector<double> eotf(65536);
    std::vector<uint8_t> oetf(65536);
    for (unsigned i=0;i<65536;++i) {
        const double x=i/65535.0;
        eotf[i]=linear(x,p.transfer);
        const double v=x<=.0031308?12.92*x:1.055*std::pow(x,1/2.4)-.055;
        oetf[i]=static_cast<uint8_t>(std::lround(255*unit(v)));
    }
    const auto encode=[&](double v){return oetf[static_cast<unsigned>(std::lround(65535*unit(v)))];};
    for (int y=0;y<oh;++y) {
        const uint8_t *in=scaled->data[0]+size_t(y)*scaled->linesize[0];
        uint8_t *out=destination+size_t(y)*dstStride;
        for (int x=0;x<ow;++x,in+=6,out+=outBytes) {
            Rgb c{eotf[read16(in)],eotf[read16(in+2)],eotf[read16(in+4)]};
            if (p.transfer==AVCOL_TRC_ARIB_STD_B67) {
                const double gain=1000.0/ReferenceWhite*std::pow(std::max(0.0,sourceLuma(c,p.primaries)),.2);
                c={c.r*gain,c.g*gain,c.b*gain};
            }
            c=to709(c,p.primaries);
            const double luminance=std::max(0.0,luma(c));
            const double mapped=hdr(p.transfer)?shoulder(luminance,p.peak):unit(luminance);
            const double gain=luminance>0?mapped/luminance:0;
            c=fitGamut({c.r*gain,c.g*gain,c.b*gain},mapped);
            out[bgra?2:0]=encode(c.r); out[1]=encode(c.g); out[bgra?0:2]=encode(c.b);
            if (bgra) out[3]=255;
        }
    }
    av_frame_free(&scaled);
    return true;
}
