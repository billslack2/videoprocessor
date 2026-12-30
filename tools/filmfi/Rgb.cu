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
// Full-resolution samples from one shared flow estimate.
template<int N>
__device__ __forceinline__ void field(const float* fm,NetGeometry g,float x,float y,float (&r)[N]) {
    const float sx=float(g.width)/g.nw,sy=float(g.height)/g.nh;
    const float u=fminf(g.nw-1.f,fmaxf(0.f,(x+.5f)/sx-.5f));
    const float v=fminf(g.nh-1.f,fmaxf(0.f,(y+.5f)/sy-.5f));
    const int i=int(u),j=int(v),i1=min(i+1,g.nw-1),j1=min(j+1,g.nh-1);
    const float fx=u-i,fy=v-j;
    #pragma unroll
    for(int c=0;c<N;++c) {
        const float* p=fm+c*g.pw*g.ph;
        r[c]=(1-fy)*((1-fx)*p[j*g.pw+i]+fx*p[j*g.pw+i1])
                  +fy*((1-fx)*p[j1*g.pw+i]+fx*p[j1*g.pw+i1]);
    }
}

__device__ __forceinline__ float4 mixRgb(float4 p,float4 q,float w) {
    return make_float4(q.x+w*(p.x-q.x),q.y+w*(p.y-q.y),q.z+w*(p.z-q.z),1.f);
}
__device__ __forceinline__ float4 sampleFlow(cudaTextureObject_t a,cudaTextureObject_t b,
                                            NetGeometry g,const float* fm,float x,float y) {
    const float sx=float(g.width)/g.nw,sy=float(g.height)/g.nh;
    float r[5];field(fm,g,x,y,r);
    auto p=tex2D<float4>(a,x+.5f+r[0]*sx,y+.5f+r[1]*sy);
    auto q=tex2D<float4>(b,x+.5f+r[2]*sx,y+.5f+r[3]*sy);
    const float w=__saturatef(r[4]);
    return mixRgb(p,q,w);
}
__device__ __forceinline__ void storeRgb(cudaSurfaceObject_t out,int x,int y,float4 rgb) {
    auto pixel=make_ushort4(__half_as_ushort(__float2half(rgb.x)),
                            __half_as_ushort(__float2half(rgb.y)),
                            __half_as_ushort(__float2half(rgb.z)),0x3c00);
    surf2Dwrite(pixel,out,x*sizeof(pixel),y);
}
__global__ void warpRgb(cudaTextureObject_t a,cudaTextureObject_t b,cudaSurfaceObject_t out,
                        NetGeometry g,const float* fm) {
    int x=blockIdx.x*blockDim.x+threadIdx.x,y=blockIdx.y*blockDim.y+threadIdx.y;
    if(x>=g.width || y>=g.height)return;
    storeRgb(out,x,y,sampleFlow(a,b,g,fm,x,y));
}
// Symmetric 1:2:1 exposure. Use true FilmFI phases for
// the midpoint. At an anchor keep the real center and project its own
// pixels by the same fraction of the measured anchor displacement.
// No future source, previous composed frame or queue extension is needed.
__global__ void exposure(cudaTextureObject_t a,cudaTextureObject_t b,cudaSurfaceObject_t mid,
                        cudaSurfaceObject_t end,NetGeometry g,const float* early,const float* pair,
                        const float* late,const float* endpoint,float offset) {
    int x=blockIdx.x*blockDim.x+threadIdx.x,y=blockIdx.y*blockDim.y+threadIdx.y;
    if(x>=g.width || y>=g.height)return;
    const auto sides=mixRgb(sampleFlow(a,b,g,early,x,y),sampleFlow(a,b,g,late,x,y),.5f);
    storeRgb(mid,x,y,mixRgb(sampleFlow(a,b,g,pair,x,y),sides,.5f));
    float r[2];field(endpoint,g,x,y,r);
    const float dx=offset*r[0]*g.width/g.nw,dy=offset*r[1]*g.height/g.nh;
    const auto sideB=mixRgb(tex2D<float4>(b,x+.5f-dx,y+.5f-dy),tex2D<float4>(b,x+.5f+dx,y+.5f+dy),.5f);
    storeRgb(end,x,y,mixRgb(tex2D<float4>(b,x+.5f,y+.5f),sideB,.5f));
}
// A pair contributes to both adjacent real centers. Keep the reduction
// local so the renderer reads two FP16 surfaces even for five samples.
__global__ void nativeRgb(cudaTextureObject_t a,cudaTextureObject_t b,cudaSurfaceObject_t out,
        NetGeometry g,const float* first,const float* second,const float* use,const filmfi::CamState* camera,
        float sensitivity) {
    const int x=blockIdx.x*blockDim.x+threadIdx.x,y=blockIdx.y*blockDim.y+threadIdx.y;
    if(x>=g.width || y>=g.height)return;
    float4 color=sampleFlow(a,b,g,first,x,y);
    if(second)color=mixRgb(color,sampleFlow(a,b,g,second,x,y),.5f);
    float confidence=1.f;
    if(use) {
        confidence=0.f;
        if(camera->valid) {
            float w[1];field(use,g,x,y,w);
            const float vx=float(camera->coef[0])*g.width/g.nw;
            const float vy=float(camera->coef[6])*g.height/g.nh;
            // Fade up on camera motion, down where the scene does not
            // follow it. Screen edges have no reliable exterior samples.
            const float speed=__saturatef((sqrtf(vx*vx+vy*vy)*sensitivity-.5f)/3.f);
            const float edge=float(min(min(x,g.width-1-x),min(y,g.height-1-y)));
            confidence=__saturatef(w[0])*speed*__saturatef(edge/16.f);
        }
    }
    auto pixel=make_ushort4(__half_as_ushort(__float2half(color.x)),__half_as_ushort(__float2half(color.y)),
                            __half_as_ushort(__float2half(color.z)),__half_as_ushort(__float2half(confidence)));
    surf2Dwrite(pixel,out,x*sizeof(pixel),y);
}
__global__ void panRgb(cudaTextureObject_t a,cudaTextureObject_t b,cudaSurfaceObject_t mid,
                       cudaSurfaceObject_t end,NetGeometry g,const float* fm,const float* mask,
                       float2 center,float2 finish) {
    int x=blockIdx.x*blockDim.x+threadIdx.x,y=blockIdx.y*blockDim.y+threadIdx.y;
    if(x>=g.width || y>=g.height)return;
    // Restrict correction to the fitted background and fade at the border.
    float m[1]={};
    if(mask)field(mask,g,x,y,m);
    const float edge=float(min(min(x,g.width-1-x),min(y,g.height-1-y)));
    const float w=__saturatef(m[0])*__saturatef(edge/32.f);
    storeRgb(mid,x,y,sampleFlow(a,b,g,fm,x-w*center.x,y-w*center.y));
    storeRgb(end,x,y,tex2D<float4>(b,x+.5f-w*finish.x,y+.5f-w*finish.y));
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

void ExposeRgb(cudaTextureObject_t a,cudaTextureObject_t b,cudaSurfaceObject_t mid,cudaSurfaceObject_t end,
               NetGeometry g,const float* early,const float* pair,const float* late,const float* endpoint,float offset,cudaStream_t s) {
    exposure<<<dim3((g.width+15)/16,(g.height+15)/16),dim3(16,16),0,s>>>(a,b,mid,end,g,early,pair,late,endpoint,offset);
    FILMFI_CUDA(cudaGetLastError());
}
void PanRgb(cudaTextureObject_t a,cudaTextureObject_t b,cudaSurfaceObject_t mid,cudaSurfaceObject_t end,
            NetGeometry g,const float* pair,const float* mask,float2 center,float2 finish,cudaStream_t s) {
    panRgb<<<dim3((g.width+15)/16,(g.height+15)/16),dim3(16,16),0,s>>>(a,b,mid,end,g,pair,mask,center,finish);
    FILMFI_CUDA(cudaGetLastError());
}

void NativeRgb(cudaTextureObject_t a,cudaTextureObject_t b,cudaSurfaceObject_t out,
               filmfi::NetGeometry g,const float* first,const float* second,const float* use,
               const filmfi::CamState* camera,float sensitivity,cudaStream_t stream) {
    nativeRgb<<<dim3((g.width+15)/16,(g.height+15)/16),dim3(16,16),0,stream>>>(
        a,b,out,g,first,second,use,camera,sensitivity);
    FILMFI_CUDA(cudaGetLastError());
}
