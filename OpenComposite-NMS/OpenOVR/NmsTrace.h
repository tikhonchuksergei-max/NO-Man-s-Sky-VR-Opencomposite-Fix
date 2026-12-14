#pragma once
#include "logging.h"
#include <string>
#include <unordered_set>

// Keep per-thread caches to avoid locking the render loop. Never log pose values.
inline void NmsTrace(const char* kind, const char* name)
{
    thread_local std::unordered_set<std::string> seen;
    if (seen.size() >= 1024)
        return;
    std::string key = std::string(kind) + " " + (name ? name : "<null>");
    if (seen.insert(key).second)
        OOVR_LOGF("[NMS-DFR] %s", key.c_str());
}
