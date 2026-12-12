#pragma once
#include <cstdint>
#include <span>
namespace wotlkadapt::particle {
constexpr float MultiTextureMarker=-8388607.f; // Reserved marker; modern data is rejected.
inline unsigned Fingerprint(std::span<const std::uint8_t> b){unsigned hash=2166136261u;for(auto v:b)hash=(hash^v)*16777619u;return hash;}
}
