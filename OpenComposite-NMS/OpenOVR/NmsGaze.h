#pragma once
#include "logging.h"
#include <openxr/openxr.h>
#include <glm/gtc/quaternion.hpp>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>

namespace NmsGaze {
#ifdef _WIN32
inline int setting(const wchar_t* key,int fallback) {
        wchar_t path[MAX_PATH];
        DWORD n=GetModuleFileNameW(nullptr,path,MAX_PATH);
        if (!n || n>=MAX_PATH) return fallback;
        std::wstring file(path,n);
        file.resize(file.find_last_of(L"\\/")+1);
        file+=L"AS1HD-VRS.ini";
        return GetPrivateProfileIntW(L"VRS",key,fallback,file.c_str());
}
inline int mode() {
    static const int selected=[] {
        int value=setting(L"Mode",0);
        return value>=1 && value<=10 ? value : 0;
    }();
    return selected;
}
#else
inline int mode(){return 0;}
#endif
inline bool enabled = false;
inline std::atomic<bool> supported{false};
// Owned by the legacy input set and the current session, respectively.
inline XrAction action = XR_NULL_HANDLE;
inline XrSpace space = XR_NULL_HANDLE;
using Clock = std::chrono::steady_clock;
struct Sample {
    glm::vec3 ray{0,0,-1};
    float center[2][2]{};
    bool stereo = false;
    Clock::time_point timestamp{};
};
inline Sample latest;
inline std::mutex guard;

inline void publish(const Sample& value)
{
    std::lock_guard<std::mutex> lock(guard);
    latest = value;
}

inline bool read(Sample& value)
{
    std::lock_guard<std::mutex> lock(guard);
    value = latest;
    return value.timestamp != Clock::time_point{} &&
        Clock::now() - value.timestamp < std::chrono::milliseconds(100);
}

inline void probe(XrInstance instance, XrSystemId system)
{
    XrSystemEyeGazeInteractionPropertiesEXT gaze{XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT};
    XrSystemProperties props{XR_TYPE_SYSTEM_PROPERTIES};
    props.next=&gaze;
    supported=(mode()==2 || mode()==4 || mode()==5 || mode()==6 || mode()==7 || mode()==8 || mode()==9 || mode()==10) && enabled && xrGetSystemProperties(instance,system,&props)==XR_SUCCESS && gaze.supportsEyeGazeInteraction;
    OOVR_LOGF("[AS1HD Test 17] VRS mode=%d gaze enabled=%d",mode(),int(supported.load()));
}

inline bool ok(XrResult result, const char* step)
{
    if (result == XR_SUCCESS)
        return true;
    OOVR_LOGF("[AS1HD gaze] %s failed (%d)", step, int(result));
    return false;
}

inline void bind(XrInstance instance, XrActionSet set)
{
    action = XR_NULL_HANDLE;
    if (!supported.load()) return;
    XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
    info.actionType = XR_ACTION_TYPE_POSE_INPUT;
    std::strcpy(info.actionName, "nms_gaze");
    std::strcpy(info.localizedActionName, "AS1HD eye gaze");
    XrAction candidate = XR_NULL_HANDLE;
    XrActionSuggestedBinding binding{};
    XrInteractionProfileSuggestedBinding profile{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    profile.suggestedBindings = &binding;
    profile.countSuggestedBindings = 1;
    if (!ok(xrStringToPath(instance, "/interaction_profiles/ext/eye_gaze_interaction", &profile.interactionProfile), "profile") ||
        !ok(xrStringToPath(instance, "/user/eyes_ext/input/gaze_ext/pose", &binding.binding), "path") ||
        !ok(xrCreateAction(set, &info, &candidate), "action")) return;
    binding.action = candidate;
    if (!ok(xrSuggestInteractionProfileBindings(instance, &profile), "binding")) return;
    action = candidate;
}

inline void attach(XrSession session)
{
    publish({});
    space = XR_NULL_HANDLE;
    if (!action) return;
    XrActionSpaceCreateInfo info{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    info.action = action;
    info.poseInActionSpace.orientation.w = 1;
    XrSpace candidate = XR_NULL_HANDLE;
    if (ok(xrCreateActionSpace(session, &info, &candidate), "space")) {
        space = candidate;
        OOVR_LOG("[AS1HD gaze] gaze space ready");
    }
}

inline glm::quat rotation(XrQuaternionf q) { return {q.w,q.x,q.y,q.z}; }

inline bool ready()
{
    return space && action;
}

inline void update(XrSession session, XrSpace view, XrTime time)
{
    XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
    info.action = action;
    XrActionStatePose state{XR_TYPE_ACTION_STATE_POSE};
    if (xrGetActionStatePose(session, &info, &state) != XR_SUCCESS || !state.isActive) {
        publish({});
        return;
    }
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    if (xrLocateSpace(space, view, time, &loc) != XR_SUCCESS ||
        !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
        publish({});
        return;
    }
    Sample s;
    s.ray = rotation(loc.pose.orientation) * glm::vec3(0,0,-1);
    if (!(s.ray.z < -0.001f)) { publish({}); return; }
    s.timestamp = Clock::now();
    XrViewLocateInfo vi{XR_TYPE_VIEW_LOCATE_INFO};
    vi.space = view;
    vi.displayTime = time;
    vi.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    XrView views[2] = {{XR_TYPE_VIEW},{XR_TYPE_VIEW}};
    XrViewState vs{XR_TYPE_VIEW_STATE};
    uint32_t count = 0;
    if (xrLocateViews(session, &vi, &vs, 2, &count, views) == XR_SUCCESS && count == 2 &&
        (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
        // A combined gaze ray has no fixation depth. Project a direction at infinity.
        s.stereo = true;
        for (int i = 0; i < 2; ++i) {
            auto v = glm::conjugate(rotation(views[i].pose.orientation)) * s.ray;
            auto f = views[i].fov;
            float l = std::tan(f.angleLeft), r = std::tan(f.angleRight);
            float d = std::tan(f.angleDown), u = std::tan(f.angleUp);
            if (!(v.z < -0.001f && r > l && u > d)) { s.stereo = false; break; }
            s.center[i][0] = (2*v.x/(-v.z)-r-l)/(r-l);
            s.center[i][1] = (2*v.y/(-v.z)-u-d)/(u-d);
            if (!std::isfinite(s.center[i][0]) || !std::isfinite(s.center[i][1])) s.stereo = false;
        }
    }
    publish(s);
}
}
