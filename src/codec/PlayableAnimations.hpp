#pragma once
#include "AnimationFallback.generated.hpp"
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace wotlkadapt {
// Native 8606 0x712720 stores animation ID (not sequence index) in the low
// word and reverse/freeze mode in the high word. Preserve its actual rules.
inline std::vector<std::uint32_t> BuildPlayableAnimations(std::span<const std::uint16_t> lookup,unsigned defaultId) {
    const auto present=[&](unsigned id){return id<lookup.size() && lookup[id]!=0xffff;};
    if(!present(defaultId) || lookup.size()>0xffff)throw std::runtime_error("No native default animation");
    std::vector<std::uint32_t> result;result.reserve(lookup.size());
    for(unsigned requested=0;requested<lookup.size();++requested) {
        auto id=requested;int direction=1,bias=0;
        std::array<bool,NativeAnimationFallbacks.size()> visited{};
        while(!present(id)) {
            if(id>=visited.size() || visited[id] || NativeAnimationFallbacks[id].target==id) {id=defaultId;direction=1;break;}
            visited[id]=true;const auto rule=NativeAnimationFallbacks[id];
            if(rule.flags&16){bias+=direction;direction=-direction;}
            if(rule.flags&32){bias+=direction;direction=0;}
            id=rule.target;
        }
        const auto mode=direction>0?0u:direction<0?1u:bias>0?3u:2u;
        result.push_back(id|(mode<<16));
    }
    return result;
}
}
