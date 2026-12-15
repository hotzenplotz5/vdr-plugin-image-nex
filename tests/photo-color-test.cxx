// SPDX-License-Identifier: GPL-2.0-or-later
#include "photo-color.h"
extern "C" {
#include <libswscale/swscale.h>
}
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>
static void pixel(AVFrame *f,int x,int y,double r,double g,double b) {
    auto *p=f->data[0]+y*f->linesize[0]+6*x;
    double v[]={r,g,b};
    for(int k=0;k<3;++k){unsigned n=std::lround(v[k]*65535);p[2*k]=n&255;p[2*k+1]=n>>8;}
}
static double pq(double nits) {
    const double p=std::pow(nits/10000,2610.0/16384);
    return std::pow((3424.0/4096+2413.0/128*p)/(1+2392.0/128*p),2523.0/32);
}
int main() {
    AVFrame *f=av_frame_alloc(); assert(f);
    f->format=AV_PIX_FMT_RGB48LE; f->width=64; f->height=16;
    assert(av_frame_get_buffer(f,32)==0);
    assert(!PhotoSdrProfileFor(f).enabled);
    f->color_primaries=AVCOL_PRI_BT2020; f->color_trc=AVCOL_TRC_SMPTE2084;
    const double nits[]={0,25,100,203,400,1000,2000,4000};
    for(int y=0;y<16;++y)for(int x=0;x<64;++x)pixel(f,x,y,pq(nits[x/8]),pq(nits[x/8]),pq(nits[x/8]));
    const auto p=PhotoSdrProfileFor(f);assert(p.enabled&&p.peak>19&&p.peak<21);
    std::vector<uint8_t> rgb(200*16,77);
    assert(ScaleTaggedPhoto(p,AV_PIX_FMT_RGB48LE,f->data[0],f->linesize[0],64,16,rgb.data(),200,64,16,false,SWS_BICUBIC));
    int last=-1;
    for(int i=0;i<8;++i){int v=rgb[3*(8*i+4)];assert(v>last);assert(std::abs(v-rgb[3*(8*i+4)+1])<=1);last=v;}
    assert(rgb[0]==0&&last>=250&&rgb[3*28]<245&&rgb[199]==77);
    std::vector<uint8_t> bgra(32*8*4);
    assert(ScaleTaggedPhoto(p,AV_PIX_FMT_RGB48LE,f->data[0],f->linesize[0],64,16,bgra.data(),128,32,8,true,SWS_BILINEAR));
    for(int i=0;i<8;++i){int j=4*(i*4+2);assert(bgra[j+3]==255);assert(std::abs(int(bgra[j])-int(rgb[3*(i*8+4)]))<4);}
    // Crop uses the same full-image peak, avoiding exposure jumps on zoom.
    std::vector<uint8_t> crop(8*16*3);
    assert(ScaleTaggedPhoto(p,AV_PIX_FMT_RGB48LE,f->data[0]+24*6,f->linesize[0],8,16,crop.data(),24,8,16,false,SWS_BICUBIC));
    assert(std::abs(int(crop[12])-int(rgb[3*28]))<=1);
    f->color_trc=AVCOL_TRC_ARIB_STD_B67;
    for(int y=0;y<16;++y)for(int x=0;x<64;++x)pixel(f,x,y,x/63.0,x/63.0,x/63.0);
    auto h=PhotoSdrProfileFor(f);assert(h.enabled&&h.peak>4.8&&h.peak<5.0);
    assert(ScaleTaggedPhoto(h,AV_PIX_FMT_RGB48LE,f->data[0],f->linesize[0],64,16,rgb.data(),200,64,16,false,SWS_BICUBIC));
    assert(rgb[0]==0&&rgb[189]>=250&&rgb[96]>rgb[48]&&rgb[144]>rgb[96]);
    f->color_primaries=AVCOL_PRI_SMPTE432;f->color_trc=AVCOL_TRC_IEC61966_2_1;
    for(int y=0;y<16;++y)for(int x=0;x<64;++x)pixel(f,x,y,.5,.5,.5);
    auto g=PhotoSdrProfileFor(f);assert(g.enabled);
    assert(ScaleTaggedPhoto(g,AV_PIX_FMT_RGB48LE,f->data[0],f->linesize[0],64,16,rgb.data(),200,64,16,false,SWS_BICUBIC));
    assert(std::abs(int(rgb[0])-128)<=1&&std::abs(int(rgb[1])-128)<=1&&std::abs(int(rgb[2])-128)<=1);
    f->color_primaries=AVCOL_PRI_BT709;assert(!PhotoSdrProfileFor(f).enabled);
    av_frame_free(&f);
    std::puts("IMAGE_NEXT_TAGGED_SDR_PQ_HLG_GAMUT=PASS");
}
