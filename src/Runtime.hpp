#pragma once
#include <Windows.h>
#include <MinHook.h>
#include <d3d9.h>
#include <intrin.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include "codec/NativeStatic.hpp"
#include "codec/ParticleGravity.hpp"
#include "codec/ParticleSoftDepth.hpp"
#include "codec/RibbonPriority.hpp"
#include "BLPFormats.hpp"
namespace Renderer {
bool Initialize() noexcept;
void Log(const char* phase,const char* detail) noexcept;
bool IsExpected8606Image() noexcept;
}
namespace NativeLuaTools {
inline bool Match(uintptr_t at,const char* expected,size_t n) {
    MEMORY_BASIC_INFORMATION memory{};
    if(!VirtualQuery(reinterpret_cast<void*>(at),&memory,sizeof(memory)) || memory.State!=MEM_COMMIT ||
       (memory.Protect&(PAGE_NOACCESS|PAGE_GUARD)) || at<reinterpret_cast<uintptr_t>(memory.BaseAddress) ||
       n>memory.RegionSize-(at-reinterpret_cast<uintptr_t>(memory.BaseAddress)))return false;
    return std::memcmp(reinterpret_cast<void*>(at),expected,n)==0;
}
}
