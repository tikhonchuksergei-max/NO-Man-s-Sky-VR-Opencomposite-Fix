#pragma once
#include <d3d11.h>
#include <nvapi.h>
#include <wrl/client.h>
#include "../NmsGaze.h"
#include <vector>

namespace ArizonaVrs {
using Microsoft::WRL::ComPtr;
struct State {
    std::mutex mutex;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> map;
    ComPtr<ID3D11NvShadingRateResourceView> view;
    UINT width=0,height=0,cols=0,rows=0;
    DWORD thread=0;
    bool bound=false, failed=false, initialized=false;
    int mode=-1, last=-1;
    std::vector<unsigned char> data;
};
inline State state;

inline void off(State& s) {
    if (!s.bound) return;
    NV_D3D11_VIEWPORTS_SHADING_RATE_DESC desc{};
    desc.version=NV_D3D11_VIEWPORTS_SHADING_RATE_DESC_VER;
    auto a=NvAPI_D3D11_RSSetViewportsPixelShadingRates(s.ctx.Get(),&desc);
    auto b=NvAPI_D3D11_RSSetShadingRateResourceView(s.ctx.Get(),nullptr);
    s.bound=false;
    if (a!=NVAPI_OK || b!=NVAPI_OK) {
        s.failed=true;
        OOVR_LOGF("[AS1HD VRS] disable error %d/%d",int(a),int(b));
    }
}
inline void end() {
    auto& s=state;
    std::lock_guard<std::mutex> lock(s.mutex);
    off(s);
}
inline void reset() {
    auto& s=state;
    std::lock_guard<std::mutex> lock(s.mutex);
    off(s);
    s.view.Reset(); s.map.Reset(); s.ctx.Reset();
    s.failed=false; s.width=0; s.last=-1;
}
inline void observe(ID3D11Device* dev, ID3D11DeviceContext* ctx, const D3D11_TEXTURE2D_DESC& tex) {
    auto& s=state;
    std::lock_guard<std::mutex> lock(s.mutex);
    s.mode=NmsGaze::mode();
    OOVR_LOG_ONCEF("[AS1HD Test 08] VRS mode=%d (0 off, 1 fixed, 2 gaze)",s.mode);
    if (!s.mode || s.failed || tex.ArraySize!=2 || tex.Width<512 || tex.Height<512) return;
    if (s.ctx.Get()==ctx && s.width==tex.Width && s.height==tex.Height) return;
    s.failed=true;
    if (!s.initialized) {
        auto status=NvAPI_Initialize();
        if (status!=NVAPI_OK) { OOVR_LOGF("[AS1HD VRS] NVAPI init %d",int(status)); return; }
        s.initialized=true;
    }
    NV_D3D1x_GRAPHICS_CAPS caps{};
    auto result=NvAPI_D3D1x_GetGraphicsCapabilities(dev,NV_D3D1x_GRAPHICS_CAPS_VER,&caps);
    if (result!=NVAPI_OK || !caps.bVariablePixelRateShadingSupported) {
        OOVR_LOGF("[AS1HD VRS] unsupported or caps error %d",int(result)); return;
    }
    s.thread=GetCurrentThreadId();
    s.ctx=ctx; s.width=tex.Width; s.height=tex.Height;
    s.cols=(s.width+15)/16; s.rows=(s.height+15)/16;
    s.data.resize(2*s.cols*s.rows);
    D3D11_TEXTURE2D_DESC d{};
    d.Width=s.cols; d.Height=s.rows; d.MipLevels=1; d.ArraySize=2;
    d.Format=DXGI_FORMAT_R8_UINT; d.SampleDesc.Count=1;
    d.Usage=D3D11_USAGE_DEFAULT; d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    s.view.Reset(); s.map.Reset();
    HRESULT hr=dev->CreateTexture2D(&d,nullptr,s.map.GetAddressOf());
    if (FAILED(hr)) { OOVR_LOGF("[AS1HD VRS] map failed %08x",unsigned(hr)); return; }
    NV_D3D11_SHADING_RATE_RESOURCE_VIEW_DESC v{};
    v.version=NV_D3D11_SHADING_RATE_RESOURCE_VIEW_DESC_VER;
    v.Format=d.Format; v.ViewDimension=NV_SRRV_DIMENSION_TEXTURE2DARRAY;
    v.Texture2DArray.ArraySize=2;
    result=NvAPI_D3D11_CreateShadingRateResourceView(dev,s.map.Get(),&v,s.view.GetAddressOf());
    if (result!=NVAPI_OK) { OOVR_LOGF("[AS1HD VRS] view failed %d",int(result)); return; }
    s.failed=false;
    OOVR_LOGF("[AS1HD VRS] stereo map ready %ux%u",s.cols,s.rows);
}
inline void begin(const XrView* eyes) {
    auto& s=state;
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.view || s.failed) return;
    if (GetCurrentThreadId()!=s.thread) {
        OOVR_LOG_ONCE("[AS1HD VRS] frame and submit threads differ; skipping VRS");
        return;
    }
    off(s);
    if (s.failed) return;
    NmsGaze::Sample gaze;
    const bool live=s.mode==2 && NmsGaze::read(gaze) && gaze.stereo;
    const int active=live ? 2 : (s.mode==1 ? 1 : 0);
    if (active!=s.last) {
        OOVR_LOGF("[AS1HD VRS] active mode=%d",active);
        s.last=active;
    }
    if (!active) return;
    for (unsigned e=0;e<2;++e) {
        auto f=eyes[e].fov;
        float l=std::tan(f.angleLeft),r=std::tan(f.angleRight);
        float u=std::tan(f.angleUp),d=std::tan(f.angleDown);
        if (!(l<0 && r>0 && u>0 && d<0)) return;
        float cx=live ? gaze.center[e][0] : -(r+l)/(r-l);
        float cy=live ? gaze.center[e][1] : -(u+d)/(u-d);
        if (!(std::abs(cx)<=1 && std::abs(cy)<=1)) return;
        unsigned char* pixels=s.data.data()+e*s.cols*s.rows;
        for (UINT y=0;y<s.rows;++y) {
            float dy=1.f-(32.f*y+16.f)/s.height-cy;
            for (UINT x=0;x<s.cols;++x) {
                float dx=(32.f*x+16.f)/s.width-1.f-cx;
                pixels[y*s.cols+x]=(dx*dx+dy*dy>0.25f) ? 1 : 0;
            }
        }
        s.ctx->UpdateSubresource(s.map.Get(),e,nullptr,pixels,s.cols,0);
    }
    NV_D3D11_VIEWPORT_SHADING_RATE_DESC vp{};
    vp.enableVariablePixelShadingRate=true;
    for (auto& rate:vp.shadingRateTable) rate=NV_PIXEL_X1_PER_RASTER_PIXEL;
    vp.shadingRateTable[1]=NV_PIXEL_X1_PER_2X2_RASTER_PIXELS;
    NV_D3D11_VIEWPORTS_SHADING_RATE_DESC desc{};
    desc.version=NV_D3D11_VIEWPORTS_SHADING_RATE_DESC_VER;
    desc.numViewports=1; desc.pViewports=&vp;
    auto status=NvAPI_D3D11_RSSetShadingRateResourceView(s.ctx.Get(),s.view.Get());
    if (status==NVAPI_OK) {
        s.bound=true;
        status=NvAPI_D3D11_RSSetViewportsPixelShadingRates(s.ctx.Get(),&desc);
    }
    if (status!=NVAPI_OK) {
        off(s); s.failed=true;
        OOVR_LOGF("[AS1HD VRS] binding failed %d",int(status));
    } else { OOVR_LOG_ONCE("[AS1HD VRS] frame binding OK"); }
}
}
