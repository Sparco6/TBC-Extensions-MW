#pragma once
#include "WrathProfile.hpp"
#include <functional>
#include <string_view>
#include "ParticleMultiTexture.hpp"
#include "ParticleSoftDepth.hpp"
#include "NativeWorld/Particles.hpp"
#include "NativeWorld/Animation.hpp"
#include "NativeWorld/Materials.hpp"
namespace wotlkadapt {
using ReadAnimation = std::function<std::vector<std::uint8_t>(unsigned id, unsigned variation)>;
using BindParticle = std::function<unsigned(unsigned index, unsigned flags, unsigned packed,
    const std::array<float,3>& gravity,const std::array<float,3>& wind,float windTime)>;
using BindRibbonPriority = std::function<void(unsigned index, int priority, unsigned metadata)>;
struct AnimatedModelReport {
    std::uint32_t invalidEventMarkers = 0;
    std::uint32_t invalidEventGroups = 0;
    std::uint32_t unreachableGlobalKeys = 0;
    std::uint32_t stringTerminatorsAdded = 0;
    std::uint32_t invalidCameraGroups = 0;
    std::uint32_t duplicateKeys = 0;
    std::uint32_t invalidValueGroups = 0;
};
struct NativeItemGeometry {
    struct Profile {
        unsigned sourceProfile=0;
        // Logical native section/draw order -> original input SKIN row.
        std::vector<unsigned> sections,batches;
    };
    std::vector<Profile> profiles;
};
// Optional provenance is published only on successful encoding. The native
// encoder emits four hardware profiles, including any repeated final input.
std::vector<std::uint8_t> EncodeNativeItem(Bytes source, std::span<const Bytes> skins,
    const ReadAnimation& readAnimation, AnimatedModelReport* report,
    const world::BindWorldParticle& bindParticle, const BindRibbonPriority& bindRibbonPriority,
    Bytes itemCombiners = {},NativeItemGeometry* geometry = nullptr);
}
