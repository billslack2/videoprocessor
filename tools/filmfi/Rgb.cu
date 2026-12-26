// FilmFI's network and flow stay in RGB. Operate on VP's already processed
// FP16 display-referred images, with no chroma subsampling or CPU transfers.
#include <cuda_runtime.h>
#include <cuda_fp16.h>
#include "kernels.h"
#include "cuda_util.h"

namespace {
using filmfi::NetGeometry;
__global__ void inputRgb(cudaTextureObject_t image, NetGeometry g, float* rgb) {
    int x=blockIdx.x*blockDim.x+threadIdx.x,y=blockIdx.y*blockDim.y+threadIdx.y;
    if(x>=g.pw || y>=g.ph)return;
    const int p=g.pw*g.ph,i=y*g.pw+x;
    float4 c={};
    if(x<g.nw && y<g.nh) {
        const float sx=float(g.width)/g.nw,sy=float(g.height)/g.nh;
        // Four bilinear taps yield a box average at 4:1.
        for(int j=0;j<2;++j)for(int k=0;k<2;++k) {
            auto v=tex2D<float4>(image,(x+.25f+.5f*k)*sx,(y+.25f+.5f*j)*sy);
            c.x+=v.x;c.y+=v.y;c.z+=v.z;
        }
    }
    rgb[i]=__saturatef(c.x*.25f);
    rgb[i+p]=__saturatef(c.y*.25f);
    rgb[i+2*p]=__saturatef(c.z*.25f);
}
__global__ void warpRgb(cudaTextureObject_t a,cudaTextureObject_t b,cudaSurfaceObject_t out,
                        NetGeometry g,const float* fm) {
    int x=blockIdx.x*blockDim.x+threadIdx.x,y=blockIdx.y*blockDim.y+threadIdx.y;
    if(x>=g.width || y>=g.height)return;
    const float sx=float(g.width)/g.nw,sy=float(g.height)/g.nh;
    const float u=fminf(g.nw-1.f,fmaxf(0.f,(x+.5f)/sx-.5f));
    const float v=fminf(g.nh-1.f,fmaxf(0.f,(y+.5f)/sy-.5f));
    const int i=int(u),j=int(v),i1=min(i+1,g.nw-1),j1=min(j+1,g.nh-1);
    const float fx=u-i,fy=v-j;
    float r[5];
    #pragma unroll
    for(int c=0;c<5;++c) {
        const float* p=fm+c*g.pw*g.ph;
        r[c]=(1-fy)*((1-fx)*p[j*g.pw+i]+fx*p[j*g.pw+i1])
                  +fy*((1-fx)*p[j1*g.pw+i]+fx*p[j1*g.pw+i1]);
    }
    auto p=tex2D<float4>(a,x+.5f+r[0]*sx,y+.5f+r[1]*sy);
    auto q=tex2D<float4>(b,x+.5f+r[2]*sx,y+.5f+r[3]*sy);
    const float w=__saturatef(r[4]);
    auto pixel=make_ushort4(__half_as_ushort(__float2half(q.x+w*(p.x-q.x))),
                            __half_as_ushort(__float2half(q.y+w*(p.y-q.y))),
                            __half_as_ushort(__float2half(q.z+w*(p.z-q.z))),0x3c00);
    surf2Dwrite(pixel,out,x*sizeof(pixel),y);
}
}
void PrepareRgb(cudaTextureObject_t image,filmfi::NetGeometry g,float* rgb,cudaStream_t stream) {
    inputRgb<<<dim3((g.pw+15)/16,(g.ph+15)/16),dim3(16,16),0,stream>>>(image,g,rgb);
    FILMFI_CUDA(cudaGetLastError());
}
void WarpRgb(cudaTextureObject_t a,cudaTextureObject_t b,cudaSurfaceObject_t out,
             filmfi::NetGeometry g,const float* fm,cudaStream_t stream) {
    warpRgb<<<dim3((g.width+15)/16,(g.height+15)/16),dim3(16,16),0,stream>>>(a,b,out,g,fm);
    FILMFI_CUDA(cudaGetLastError());
}
