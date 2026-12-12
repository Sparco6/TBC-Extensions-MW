#pragma once

#include <cstdint>
#include <cstddef>
#include <span>
#include <vector>

namespace wotlkadapt {
using Bytes = std::span<const std::uint8_t>;

struct Table {
    Bytes bytes;
    std::uint32_t count;
};

struct Model {
    Table vertices;
    Table textures;
    Table materials;
    Table textureLookup;
    std::uint32_t flags;
    std::uint32_t profiles;
};

struct Profile {
    Table vertices;
    Table triangles;
    Table boneIndices;
    Table sections;
    Table batches;
    Table shadowBatches;
    std::uint32_t boneLimit;
};

// Views borrow the caller's buffers. Parsing throws on invalid or unsupported input.
Model ReadModel(Bytes bytes);
Model ReadModel(Bytes bytes, std::size_t maximumBytes);
Profile ReadProfile(Bytes bytes, const Model& model);
Profile ReadWorldProfile(Bytes bytes, const Model& model);

// Serialize the five draw tables to a flat Wrath profile. The caller can
// inspect shadowBatches separately before deciding how to render shadows.
std::vector<std::uint8_t> WriteDrawProfile(const Profile& profile);
}

