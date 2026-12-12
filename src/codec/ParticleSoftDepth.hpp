#pragma once
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <span>
namespace wotlkadapt::particle {
// TBC's captured view-space basis is in world yards. Apply its physical scale
// before the authored0.01..2.5-yard clamp, not after it. Size is sampled from
// the same lifetime/seed as the actual quad, before head-orientation stretch.
inline float SoftParticleScale(float x,float y,float nativeScale){
    if(!std::isfinite(nativeScale)||nativeScale<0)throw std::runtime_error("Invalid soft particle native basis");
    const auto length=std::sqrt(std::abs(x*y))*nativeScale;
    // The pinned modern host chooses the floor for NaN, including zero*inf.
    return 1.f/std::min(length>.01f?length:.01f,2.5f);
}
inline float SoftParticleViewWeight(std::span<const float,16> view){
    for(float v:view)if(!std::isfinite(v))throw std::runtime_error("Nonfinite soft particle camera");
    const auto length=std::hypot(view[2],view[6],view[10]);
    if(length<.0001f || std::abs(view[15]-1.f)>.0001f)
        throw std::runtime_error("Invalid soft particle view axis");
    return std::clamp((-view[10]/length-.70710677f)*3.8637033f,0.f,1.f);
}
}
