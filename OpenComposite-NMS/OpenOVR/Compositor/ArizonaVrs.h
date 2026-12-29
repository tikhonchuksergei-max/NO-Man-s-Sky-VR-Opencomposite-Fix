#pragma once
#include <d3d11.h>
#include <nvapi.h>
#include <wrl/client.h>
#include "../NmsGaze.h"
#include <vector>
#include <cstring>

namespace ArizonaVrs {
using Microsoft::WRL::ComPtr;
// Measure only the interval from the OpenXR frame callback to first eye submission.
// Read query results on later frames; never wait for the GPU.
struct FrameTimer {
    ComPtr<ID3D11Query> clockQuery,first,last;
    bool recording=false,waiting=false;
    int phase=0;
    ULONGLONG next=0;
    void init(ID3D11Device* device) {
        D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
        HRESULT hr=device->CreateQuery(&d,clockQuery.GetAddressOf());
        d.Query=D3D11_QUERY_TIMESTAMP;
        if (SUCCEEDED(hr)) hr=device->CreateQuery(&d,first.GetAddressOf());
        if (SUCCEEDED(hr)) hr=device->CreateQuery(&d,last.GetAddressOf());
        if (FAILED(hr)) {
            clockQuery.Reset();
            OOVR_LOGF("[AS1HD GPU] timestamp setup failed %08x",unsigned(hr));
        }
    }
    void stop(ID3D11DeviceContext* ctx) {
        if (!recording) return;
        ctx->End(last.Get());
        ctx->End(clockQuery.Get());
        recording=false; waiting=true;
    }
    void tick(ID3D11DeviceContext* ctx,ULONGLONG now,int current) {
        if (!clockQuery || recording) return;
        if (waiting) {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
            UINT64 a=0,b=0;
            const UINT flags=D3D11_ASYNC_GETDATA_DONOTFLUSH;
            HRESULT hr=ctx->GetData(clockQuery.Get(),&d,sizeof(d),flags);
            if (hr==S_OK) hr=ctx->GetData(first.Get(),&a,sizeof(a),flags);
            if (hr==S_OK) hr=ctx->GetData(last.Get(),&b,sizeof(b),flags);
            if (hr==S_FALSE) return;
            waiting=false;
            if (FAILED(hr)) {
                clockQuery.Reset();
                OOVR_LOGF("[AS1HD GPU] timestamp read failed %08x",unsigned(hr));
                return;
            }
            if (!d.Disjoint && d.Frequency && b>a)
                OOVR_LOGF("[AS1HD GPU] phase=%d interval_ms=%.4f",phase,1000.0*double(b-a)/double(d.Frequency));
        }
        if (current<0 || now<next) return;
        phase=current; next=now+200;
        ctx->Begin(clockQuery.Get());
        ctx->End(first.Get());
        recording=true;
    }
};
struct State {
    FrameTimer timer;
    std::mutex mutex;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> map;
    ComPtr<ID3D11NvShadingRateResourceView> view;
    UINT width=0,height=0,cols=0,rows=0;
    ComPtr<ID3D11Query> stats;
    bool measuring=false,pending=false;
    int sampled=0;
    ULONGLONG start=0,nextSample=0;
    ULONGLONG nextTrace=0;
    struct Hold {
        ULONGLONG until=0, since=0;
        int side=0;
        bool armed=false;
        NmsGaze::Sample captured{};
        bool update(ULONGLONG now,bool valid,const NmsGaze::Sample& gaze) {
            if (now<until) return true;
            if (until) { until=0; captured={}; }
            if (!valid || !(gaze.ray.z < -0.001f)) { side=0; return false; }
            const float tx=gaze.ray.x/-gaze.ray.z;
            if (std::abs(tx)<0.14f) armed=true;
            const int direction=tx>0.30f ? 1 : tx< -0.30f ? -1 : 0;
            if (!armed || !direction) { side=0; return false; }
            for (const auto& c:gaze.center) {
                if (!(std::abs(c[0])<=1 && std::abs(c[1])<=1)) { side=0; return false; }
            }
            if (side!=direction) { side=direction; since=now; return false; }
            if (now-since<350) return false;
            captured=gaze;
            until=now+5000;
            armed=false; side=0;
            return true;
        }
    } hold;
    DWORD thread=0;
    bool bound=false, failed=false, initialized=false;
    int mode=-1, last=-1;
    std::vector<unsigned char> data;
};
inline State state;

inline void off(State& s) {
    s.timer.stop(s.ctx.Get());
    if (s.measuring) {
        s.ctx->End(s.stats.Get());
        s.measuring=false;
        s.pending=true;
    }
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
    s.timer=FrameTimer{}; s.stats.Reset(); s.pending=false; s.start=0; s.hold={};
    s.view.Reset(); s.map.Reset(); s.ctx.Reset();
    s.failed=false; s.width=0; s.last=-1;
}
inline void observe(ID3D11Device* dev, ID3D11DeviceContext* ctx, const D3D11_TEXTURE2D_DESC& tex) {
    auto& s=state;
    std::lock_guard<std::mutex> lock(s.mutex);
    s.mode=NmsGaze::mode();
    OOVR_LOG_ONCEF("[AS1HD Test 17] VRS mode=%d (0 off, 1 fixed, 2 gaze, 3 AB, 4 sweep, 5 hold, 6 fixed/gaze, 7 vertical AB, 8 dual/reference, 9 small-target AB, 10 protected GPU AB)",s.mode);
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
    s.timer=FrameTimer{}; s.stats.Reset(); s.pending=false; s.start=0; s.hold={}; s.nextSample=0;
    if (s.mode==10) s.timer.init(dev);
    if (s.mode==3) {
        D3D11_QUERY_DESC q{D3D11_QUERY_PIPELINE_STATISTICS,0};
        if (FAILED(dev->CreateQuery(&q,s.stats.GetAddressOf())))
            OOVR_LOG("[AS1HD AB] counters unavailable");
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
// Mode 3 only. Keep one query in flight. Never stall or flush to obtain results.
inline void sample(State& s,int phase) {
    if (!s.stats) return;
    const auto now=GetTickCount64();
    if (s.pending) {
        D3D11_QUERY_DATA_PIPELINE_STATISTICS stats{};
        HRESULT hr=s.ctx->GetData(s.stats.Get(),&stats,sizeof(stats),D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (hr==S_FALSE) return;
        s.pending=false;
        if (FAILED(hr)) { s.stats.Reset(); OOVR_LOG("[AS1HD AB] query failed"); return; }
        OOVR_LOGF("[AS1HD AB] phase=%d PS=%llu primitives=%llu",s.sampled,
            static_cast<unsigned long long>(stats.PSInvocations),static_cast<unsigned long long>(stats.IAPrimitives));
    }
    if (now>=s.nextSample) {
        s.sampled=phase; s.nextSample=now+500;
        s.ctx->Begin(s.stats.Get());
        s.measuring=true;
    }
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
    const bool valid=(s.mode==2 || s.mode==4 || s.mode==5 || s.mode==6 || s.mode==7 || s.mode==8 || s.mode==9 || s.mode==10) && NmsGaze::read(gaze) && gaze.stereo;
    const auto now=GetTickCount64();
    if (!s.start) s.start=now;
    // Keep radius, rate and gaze validity requirements identical across both phases.
    const bool compare=s.mode==6;
    const bool fixedPhase=compare && ((now-s.start)/4000)%2==0;
    const bool live=valid && (s.mode==2 || s.mode==7 || s.mode==8 || s.mode==9 || s.mode==10 || (compare && !fixedPhase));
    // Compare two render-target coordinate conventions without changing XR poses.
    static const bool dualSetting=NmsGaze::setting(L"DualY",0)==1;
    static const bool flipSetting=NmsGaze::setting(L"FlipY",0)==1;
    const bool flipY=s.mode==7 ? ((now-s.start)%10000>=3000) : (s.mode==2 && flipSetting && !dualSetting);
    const bool held=s.mode==5 && s.hold.update(now,valid,gaze);
    const auto& selected=held ? s.hold.captured : gaze;
    // A full-quality reference followed by simultaneous +Y and -Y protection.
    const bool dualPhase=s.mode==8 && ((now-s.start)%10000)>=3000;
    // Protect the full footprint of a half-width, half-height viewport at (0,0).
    // This is a screen-region experiment: full-size passes also see the extra 1x1 tiles.
    static const bool protectSetting=NmsGaze::setting(L"ProtectSmall",0)==1;
    const auto phaseMs=(now-s.start)%10000;
    const bool protect=((s.mode==9 || s.mode==10) && phaseMs>=3000) || (s.mode==2 && protectSetting);
    const int active=s.mode==10 ? (valid && protect ? 10 : 0) : s.mode==9 ? (valid ? (protect ? 9 : 8) : 0) : s.mode==8 ? (valid && dualPhase ? 8 : 0) : compare ? (!valid ? 0 : fixedPhase ? 1 : 2) : held ? 5 : s.mode==4 ? 4 : s.mode==3 ? (((now-s.start)/6000)%2 ? 3 : 0) : live ? 2 : (s.mode==1 ? 1 : 0);
    if (active!=s.last) {
        OOVR_LOGF("[AS1HD VRS] active mode=%d",active);
        s.last=active;
    }
    // Omit invalid gaze, transitions and any out-of-bounds sample from timing.
    bool benchmark=s.mode==10 && valid && phaseMs>=300 && (phaseMs<3000 || phaseMs>=3300);
    if (benchmark) {
        for (const auto& center:gaze.center)
            if (!(std::abs(center[0])<=1 && std::abs(center[1])<=1)) benchmark=false;
    }
    if (s.mode==10) s.timer.tick(s.ctx.Get(),now,benchmark ? active : -1);
    if (!active) {
        if (s.mode==3) sample(s,0);
        return;
    }
    static const int requested=NmsGaze::setting(L"RadiusPercent",25);
    static const int percent=requested>=5 && requested<=45 ? requested : 25;
    static const bool coarse=NmsGaze::setting(L"OuterRate",2)==4;
    static const bool trace=NmsGaze::setting(L"TraceCenter",0)==1;
    const bool dual=active==10 || active==9 || active==8 || (s.mode==2 && dualSetting);
    const float radius=active==3 ? 0.2f : percent*0.02f;
    const bool four=active==3 || coarse;
    // Independent control: known optical-axis offsets while observing real gaze separately.
    const unsigned step=unsigned(((now-s.start)/4000)%5);
    const bool record=trace && (compare || live || held || active==4) && now>=s.nextTrace;
    unsigned tiles[2][2]{};
    if (record) s.nextTrace=now+250;
    for (unsigned e=0;e<2;++e) {
        auto f=eyes[e].fov;
        float l=std::tan(f.angleLeft),r=std::tan(f.angleRight);
        float u=std::tan(f.angleUp),d=std::tan(f.angleDown);
        if (!(l<0 && r>0 && u>0 && d<0)) return;
        float cx= (live || held) ? selected.center[e][0] : -(r+l)/(r-l);
        float cy= (live || held) ? selected.center[e][1] : -(u+d)/(u-d);
        if (live && flipY) cy=-cy;
        if (active==4) {
            // Same tangent-space direction in both eyes, even with asymmetric FOV.
            const float tx=step==1 ? -0.55f : step==2 ? 0.55f : 0.f;
            const float ty=step==3 ? 0.45f : step==4 ? -0.45f : 0.f;
            cx=(2*tx-r-l)/(r-l);
            cy=(2*ty-u-d)/(u-d);
        }
        if (!(std::abs(cx)<=1 && std::abs(cy)<=1)) return;
        if (record) {
            tiles[e][0]=static_cast<unsigned>((cx+1.f)*(s.width-1)/32.f);
            tiles[e][1]=static_cast<unsigned>((1.f-cy)*(s.height-1)/32.f);
        }
        unsigned char* pixels=s.data.data()+e*s.cols*s.rows;
        for (UINT y=0;y<s.rows;++y) {
            const float row=1.f-(32.f*y+16.f)/s.height;
            const float dy=dual ? std::abs(row)-std::abs(cy) : row-cy;
            for (UINT x=0;x<s.cols;++x) {
                float dx=(32.f*x+16.f)/s.width-1.f-cx;
                pixels[y*s.cols+x]=(dx*dx+dy*dy>radius*radius) ? 1 : 0;
            }
        }
        if (protect) {
            const UINT halfCols=(s.width+31u)/32u;
            const UINT halfRows=(s.height+31u)/32u;
            for (UINT y=0;y<halfRows;++y)
                std::memset(pixels+y*s.cols,0,halfCols);
        }
        s.ctx->UpdateSubresource(s.map.Get(),e,nullptr,pixels,s.cols,0);
    }
    NV_D3D11_VIEWPORT_SHADING_RATE_DESC vp{};
    vp.enableVariablePixelShadingRate=true;
    for (auto& rate:vp.shadingRateTable) rate=NV_PIXEL_X1_PER_RASTER_PIXEL;
    vp.shadingRateTable[1]=four ? NV_PIXEL_X1_PER_4X4_RASTER_PIXELS : NV_PIXEL_X1_PER_2X2_RASTER_PIXELS;
    NV_D3D11_VIEWPORTS_SHADING_RATE_DESC desc{};
    desc.version=NV_D3D11_VIEWPORTS_SHADING_RATE_DESC_VER;
    desc.numViewports=1; desc.pViewports=&vp;
    auto status=NvAPI_D3D11_RSSetShadingRateResourceView(s.ctx.Get(),s.view.Get());
    if (status==NVAPI_OK) {
        s.bound=true;
        status=NvAPI_D3D11_RSSetViewportsPixelShadingRates(s.ctx.Get(),&desc);
    }
    if (status!=NVAPI_OK) {
        off(s); s.timer.waiting=false; s.failed=true;
        OOVR_LOGF("[AS1HD VRS] binding failed %d",int(status));
    } else {
        OOVR_LOG_ONCE("[AS1HD VRS] frame binding OK");
        if (record) {
            if (s.mode==9)
                OOVR_LOGF("[AS1HD small] protect=%d phaseMs=%u",int(protect),unsigned((now-s.start)%10000));
            if (dual) {
                OOVR_LOGF("[AS1HD dual] rows L=%u/%u R=%u/%u",tiles[0][1],
                    unsigned((1.f+gaze.center[0][1])*(s.height-1)/32.f),tiles[1][1],
                    unsigned((1.f+gaze.center[1][1])*(s.height-1)/32.f));
            }
            if (s.mode==7 || s.mode==2) {
                OOVR_LOGF("[AS1HD vertical] flipY=%d phaseMs=%u projectedY=%.3f/%.3f",
                    int(flipY),unsigned((now-s.start)%10000),gaze.center[0][1],gaze.center[1][1]);
            }
            if (compare) {
                int rate[2]={-1,-1};
                for (unsigned e=0;e<2;++e) {
                    const float gx=gaze.center[e][0],gy=gaze.center[e][1];
                    if (!(std::abs(gx)<=1 && std::abs(gy)<=1)) continue;
                    const UINT x=static_cast<UINT>((gx+1.f)*(s.width-1)/32.f);
                    const UINT y=static_cast<UINT>((1.f-gy)*(s.height-1)/32.f);
                    rate[e]=s.data[(e*s.rows+y)*s.cols+x] ? (four ? 4 : 2) : 1;
                }
                OOVR_LOGF("[AS1HD compare] phase=%s mapRateAtGaze=%d/%d",live?"gaze":"fixed",rate[0],rate[1]);
            }
            const auto head=NmsGaze::rotation(eyes[0].pose.orientation)*glm::vec3(0,0,-1);
            const auto ray=valid ? gaze.ray : glm::vec3(0);
            OOVR_LOGF("[AS1HD trace] step=%d head=%.3f,%.3f,%.3f valid=%d gaze=%.3f,%.3f,%.3f",
                active==4 ? int(step) : -1,head.x,head.y,head.z,int(valid),ray.x,ray.y,ray.z);
            unsigned changed[2]{};
            for (unsigned e=0;e<2;++e) {
                const auto* p=s.data.data()+e*s.cols*s.rows;
                for (unsigned j=0;j<s.cols*s.rows;++j)
                    if (!p[j]) ++changed[e];
            }
            OOVR_LOGF("[AS1HD center] tiles L=%u,%u R=%u,%u full=%u/%u radius=%d rate=%d",
                tiles[0][0],tiles[0][1],tiles[1][0],tiles[1][1],changed[0],changed[1],percent,four?4:2);
        }
        if (active==3) sample(s,3);
    }
}
}
