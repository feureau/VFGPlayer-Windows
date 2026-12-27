#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dxgiformat.h>
#include <cuda.h>
#include <cuda_runtime.h>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <memory>
#include "vfg.h"

// NV12 and P010 store one Cb/Cr pair for each block of four pixels.
__device__ int read_code(const uint8_t *row, int x, bool ten) {
    return ten ? ((const uint16_t *)row)[x] >> 6 : row[x];
}
__device__ void write_code(uint8_t *row, int x, float value, bool ten) {
    int n = __float2int_rn(fminf(ten ? 1023.f : 255.f, fmaxf(0.f, value)));
    if (ten) ((uint16_t *)row)[x] = n << 6;
    else row[x] = n;
}
__device__ float sample(const uint8_t *p, int pitch, int w, int h, float x, float y,
                        int stride, int channel, bool ten) {
    x = fminf(w-1.f, fmaxf(0.f,x));
    y = fminf(h-1.f, fmaxf(0.f,y));
    int ix = int(x), iy = int(y);
    int a = ix*stride + channel, b = min(ix+1,w-1)*stride + channel;
    const uint8_t *top = p + iy*pitch, *bottom = p + min(iy+1,h-1)*pitch;
    float u = x-ix, v = y-iy;
    return (1-v)*((1-u)*read_code(top,a,ten)+u*read_code(top,b,ten))
             + v*((1-u)*read_code(bottom,a,ten)+u*read_code(bottom,b,ten));
}

__global__ void to_rgb(vfg_surface src, unsigned *dst, vfg_config c) {
    int x = blockIdx.x*blockDim.x+threadIdx.x, y = blockIdx.y*blockDim.y+threadIdx.y;
    if (x >= c.out_width || y >= c.out_height) return;
    float sx = (x+.5f)*c.width/c.out_width-.5f, sy = (y+.5f)*c.height/c.out_height-.5f;
    float k = c.ten_bit ? 4.f : 1.f, peak = c.ten_bit ? 1023.f : 255.f;
    float luma = sample(src.y,src.y_pitch,c.width,c.height,sx,sy,1,0,c.ten_bit);
    float u = sample(src.uv,src.uv_pitch,c.width/2,c.height/2,sx*.5f,(sy-.5f)*.5f,2,0,c.ten_bit);
    float v = sample(src.uv,src.uv_pitch,c.width/2,c.height/2,sx*.5f,(sy-.5f)*.5f,2,1,c.ten_bit);
    float Y = c.full_range ? luma/peak : (luma-16*k)/(219*k);
    u = (u-128*k)/(c.full_range ? peak : 224*k);
    v = (v-128*k)/(c.full_range ? peak : 224*k);
    float r = Y+2*(1-c.kr)*v, b = Y+2*(1-c.kb)*u;
    float g = (Y-c.kr*r-c.kb*b)/(1-c.kr-c.kb);
    int bits = c.ten_bit ? 10 : 8;
    dst[y*c.out_width+x] = __float2uint_rn(__saturatef(r)*peak)
        | (__float2uint_rn(__saturatef(g)*peak)<<bits)
        | (__float2uint_rn(__saturatef(b)*peak)<<(bits*2)) | (~0u<<(bits*3));
}

__global__ void to_yuv(const unsigned *src, vfg_surface dst, vfg_config c) {
    int x = 2*(blockIdx.x*blockDim.x+threadIdx.x), y = 2*(blockIdx.y*blockDim.y+threadIdx.y);
    if (x >= c.out_width || y >= c.out_height) return;
    int bits = c.ten_bit ? 10 : 8, mask = (1<<bits)-1;
    float k = c.ten_bit ? 4.f : 1.f;
    float u=0, v=0;
    #pragma unroll
    for (int i=0;i<4;++i) {
        int px=x+(i&1), py=y+(i>>1);
        unsigned p=src[py*c.out_width+px];
        float r=float(p&mask)/mask, g=float((p>>bits)&mask)/mask, b=float((p>>(2*bits))&mask)/mask;
        float Y=c.kr*r+(1-c.kr-c.kb)*g+c.kb*b;
        write_code(dst.y+py*dst.y_pitch,px,c.full_range ? Y*mask : (16+219*Y)*k,c.ten_bit);
        u+=(b-Y)/(2*(1-c.kb));
        v+=(r-Y)/(2*(1-c.kr));
    }
    auto uv=dst.uv+(y/2)*dst.uv_pitch;
    float scale=(c.full_range ? mask : 224*k)*.25f;
    write_code(uv,x,128*k+u*scale,c.ten_bit);
    write_code(uv,x+1,128*k+v*scale,c.ten_bit);
}

static void check(int status, const char *name) {
    if (status) throw std::runtime_error(std::string(name)+" status "+std::to_string(status));
}
#define OK(call) check((call), #call)
struct Current {
    explicit Current(void *ctx) { OK(cuCtxPushCurrent((CUcontext)ctx)); }
    ~Current() { CUcontext old; cuCtxPopCurrent(&old); }
};
template<class T> T symbol(HMODULE m,const char *name) {
    auto ptr=GetProcAddress(m,name);
    if (!ptr) throw std::runtime_error(std::string("Missing Maxine function ")+name);
    return reinterpret_cast<T>(ptr);
}

// C entry points supplied by the installed Maxine runtime. Image descriptors
// are initialized by NVCVImage itself and never dereferenced by the filter.
struct Engine {
    vfg_config cfg;
    cudaStream_t stream=nullptr;
    unsigned *rgb[3]={};
    alignas(64) unsigned char descriptor[3][512]={};
    int64_t keys[2]={-1,-1};
    void *effect=nullptr;
    HMODULE cv=nullptr, fx=nullptr;
    int (*set_u)(void*,const char*,unsigned)=nullptr;
    int (*set_f)(void*,const char*,float)=nullptr;
    int (*image)(void*,const char*,void*)=nullptr;
    int (*run)(void*,int)=nullptr;
    void (*destroy)(void*)=nullptr;

    void init(vfg_config c) {
        cfg=c;
        cv=LoadLibraryW(L"NVCVImage.dll");
        fx=LoadLibraryW(L"NVVideoEffects.dll");
        if (!cv || !fx) throw std::runtime_error("Missing Maxine DLLs or dependencies");
        auto format=symbol<int(*)(int,int*,int*,unsigned char*)>(cv,"NvCVImage_FromD3DFormat");
        auto init_image=symbol<int(*)(void*,unsigned,unsigned,int,void*,int,int,unsigned,unsigned)>(cv,"NvCVImage_Init");
        auto create=symbol<int(*)(const char*,void**)>(fx,"NvVFX_CreateEffect");
        auto set_stream=symbol<int(*)(void*,const char*,cudaStream_t)>(fx,"NvVFX_SetCudaStream");
        auto load=symbol<int(*)(void*)>(fx,"NvVFX_Load");
        destroy=symbol<decltype(destroy)>(fx,"NvVFX_DestroyEffect");
        set_u=symbol<decltype(set_u)>(fx,"NvVFX_SetU32");
        set_f=symbol<decltype(set_f)>(fx,"NvVFX_SetF32");
        image=symbol<decltype(image)>(fx,"NvVFX_SetImage");
        run=symbol<decltype(run)>(fx,"NvVFX_Run");
        OK(cudaStreamCreateWithFlags(&stream,cudaStreamNonBlocking));
        int fmt=0,type=0; unsigned char layout=0;
        OK(format(c.ten_bit ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM,&fmt,&type,&layout));
        for (int i=0;i<3;i++) {
            OK(cudaMalloc(&rgb[i],size_t(c.out_width)*c.out_height*4));
            OK(init_image(descriptor[i],c.out_width,c.out_height,c.out_width*4,rgb[i],fmt,type,layout,1));
        }
        OK(create("VideoFrameGeneration",&effect));
        OK(set_stream(effect,"CudaStream",stream));
        OK(set_u(effect,"InputWidth",c.out_width));
        OK(set_u(effect,"InputHeight",c.out_height));
        OK(set_u(effect,"Mode",c.quality));
        OK(set_u(effect,"AutomaticShotChangeDetectionEnabled",1));
        OK(load(effect));
        OK(image(effect,"DstImage0",descriptor[2]));
        OK(set_u(effect,"FrameMultiplier",0));
    }
    ~Engine() {
        if (stream) cudaStreamSynchronize(stream);
        if (effect) destroy(effect);
        for (auto p:rgb) if (p) cudaFree(p);
        if (stream) cudaStreamDestroy(stream);
        if (fx) FreeLibrary(fx);
        if (cv) FreeLibrary(cv);
    }
    int convert(vfg_surface frame,int64_t key) {
        int slot=key&1;
        if (keys[slot]!=key) {
            dim3 block(32,8), grid((cfg.out_width+31)/32,(cfg.out_height+7)/8);
            to_rgb<<<grid,block,0,stream>>>(frame,rgb[slot],cfg);
            OK(cudaGetLastError());
            keys[slot]=key;
        }
        return slot;
    }
    void render(vfg_surface a,vfg_surface b,vfg_surface out,int64_t key,float phase) {
        int left=convert(a,key), result=left;
        if (phase>0) {
            int right=convert(b,key+1);
            OK(image(effect,"SrcImage0",descriptor[left]));
            OK(image(effect,"SrcImage1",descriptor[right]));
            OK(set_u(effect,"ShotChange",0));
            OK(set_f(effect,"Timestep",phase));
            OK(run(effect,0));
            result=2;
        }
        dim3 block(32,8), grid((cfg.out_width+63)/64,(cfg.out_height+15)/16);
        to_yuv<<<grid,block,0,stream>>>(rgb[result],out,cfg);
        OK(cudaGetLastError());
        OK(cudaStreamSynchronize(stream)); // mpv consumes the result on another stream
    }
};

#define EXPORT extern "C" __declspec(dllexport)
EXPORT void *vfg_init(const vfg_config *cfg,char *err,int size) {
    try {
        Current guard(cfg->context);
        auto e=std::make_unique<Engine>();
        e->init(*cfg);
        return e.release();
    } catch (const std::exception &ex) { snprintf(err,size,"%s",ex.what()); return nullptr; }
}
EXPORT int vfg_run(void *handle,const vfg_surface *a,const vfg_surface *b,
                   const vfg_surface *out,int64_t key,float phase,char *err,int size) {
    auto e=static_cast<Engine*>(handle);
    try {
        Current guard(e->cfg.context);
        e->render(*a,*b,*out,key,phase);
        return 0;
    } catch (const std::exception &ex) { snprintf(err,size,"%s",ex.what()); return -1; }
}
EXPORT void vfg_close(void *handle) {
    auto e=static_cast<Engine*>(handle);
    if (e) {
        try { Current guard(e->cfg.context); delete e; }
        catch (const std::exception &ex) { fprintf(stderr,"VFG teardown: %s\n",ex.what()); }
    }
}
