#pragma once
#include "Graphics/Textures/NativeBGRACompatibility.hpp"
namespace RebornBLP {
// Original 8606 mapping at 0x454820: alphaEncoding=8 / alphaDepth=8
// already selects raw 1/2. Encoding=0 uses 5/0 and needs the established remap.
// Both store identical BGRA bytes; no source buffer or archive is rewritten.
inline bool RawFlags(uint32_t flags) {
    auto const mode=flags&0x00ffffffu;
    return (flags>>24)<=1 && (mode==0x00000803u || mode==0x00080803u);
}
template<typename Range>
NativeBGRACompatibility::Result ValidateRaw(const uint8_t* header,size_t bytes,Range available) {
    if(!header || bytes<NativeBGRACompatibility::kBLP2HeaderBytes ||
        !RawFlags(NativeBGRACompatibility::U32(header+8)))return {};
    return NativeBGRACompatibility::ValidateRawEncoding3(header,bytes,header[10],available,2048);
}
inline bool RawSelectors(uint32_t format,uint32_t raw) {
    return (format==5 && raw==0)||(format==1 && raw==2);
}
} // namespace RebornBLP
