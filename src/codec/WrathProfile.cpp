#include "WrathProfile.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace wotlkadapt {
namespace {
constexpr std::size_t ModelHeader = 0x130;
constexpr std::size_t SkinHeader = 48;
constexpr std::size_t ExtendedSkinHeader = 56;
constexpr std::size_t MaximumAssetBytes = 16 * 1024 * 1024;

std::uint32_t Read(Bytes bytes, std::size_t offset, std::size_t width)
{
    if (offset > bytes.size() || width > bytes.size() - offset)
        throw std::runtime_error("Truncated asset field");
    std::uint32_t result = 0;
    for (std::size_t i = 0; i < width; ++i)
        result |= std::uint32_t(bytes[offset + i]) << (8 * i);
    return result;
}

Table TableAt(Bytes bytes, std::size_t position, std::size_t width, std::size_t header)
{
    const auto count = Read(bytes, position, 4);
    const auto offset = Read(bytes, position + 4, 4);
    if (!count)
        return {{}, 0};
    if (offset < header || offset > bytes.size() || count > (bytes.size() - offset) / width)
        throw std::runtime_error("Asset table outside the input buffer");
    return {bytes.subspan(offset, std::size_t(count) * width), count};
}

void Put32(std::vector<std::uint8_t>& b, std::size_t pos, std::uint32_t value)
{
    for (std::size_t i = 0; i < 4; ++i)
        b[pos + i] = static_cast<std::uint8_t>(value >> (8 * i));
}

void AppendTable(std::vector<std::uint8_t>& out, std::size_t field, const Table& table)
{
    const auto offset = (out.size() + 3) & ~std::size_t(3);
    if (offset > MaximumAssetBytes || table.bytes.size() > MaximumAssetBytes - offset)
        throw std::runtime_error("Draw profile exceeds the asset size limit");
    Put32(out, field, table.count);
    Put32(out, field + 4, table.count ? static_cast<std::uint32_t>(offset) : 0);
    if (!table.count)
        return;
    out.resize(offset);
    out.insert(out.end(), table.bytes.begin(), table.bytes.end());
}
}

Model ReadModel(Bytes bytes)
{
    return ReadModel(bytes, MaximumAssetBytes);
}

Model ReadModel(Bytes bytes, std::size_t maximumBytes)
{
    if (maximumBytes > 128 * 1024 * 1024 || bytes.size() < ModelHeader || bytes.size() > maximumBytes ||
        Read(bytes, 0, 4) != 0x3032444d || Read(bytes, 4, 4) != 264)
        throw std::runtime_error("Expected a bounded MD20 version 264 model");
    const auto flags = Read(bytes, 0x10, 4);
    const auto profiles = Read(bytes, 0x44, 4);
    if (profiles == 0 || profiles > 4)
        throw std::runtime_error("Unsupported skin profile count");
    const auto header = ModelHeader + ((flags & 0x8) ? 8 : 0);
    if (bytes.size() < header)
        throw std::runtime_error("Truncated extended model header");
    return {
        TableAt(bytes, 0x3c, 48, header), TableAt(bytes, 0x50, 16, header),
        TableAt(bytes, 0x70, 4, header), TableAt(bytes, 0x80, 2, header),
        flags, profiles
    };
}

static Profile ReadProfileImpl(Bytes bytes, const Model& model, bool allowParticleOnly)
{
    if (bytes.size() < SkinHeader || bytes.size() > MaximumAssetBytes ||
        Read(bytes, 0, 4) != 0x4e494b53)
        throw std::runtime_error("Expected a bounded SKIN file");
    Profile result{
        TableAt(bytes, 4, 2, SkinHeader), TableAt(bytes, 12, 2, SkinHeader),
        TableAt(bytes, 20, 4, SkinHeader), TableAt(bytes, 28, 48, SkinHeader),
        TableAt(bytes, 36, 24, SkinHeader), {}, Read(bytes, 44, 4)
    };
    const bool particleOnly = allowParticleOnly && !model.vertices.count &&
        !result.vertices.count && !result.sections.count && !result.batches.count &&
        !result.triangles.count && !result.boneIndices.count;
    if ((!particleOnly && (!result.vertices.count || !result.sections.count || !result.batches.count)) ||
        result.triangles.count % 3 != 0 ||
        result.boneIndices.count != result.vertices.count)
        throw std::runtime_error("Inconsistent SKIN draw tables");
    const std::array tables{
        result.vertices, result.triangles, result.boneIndices, result.sections, result.batches
    };
    auto first = bytes.size();
    for (const auto& table : tables) {
        if (table.count)
            first = std::min(first, static_cast<std::size_t>(table.bytes.data() - bytes.data()));
    }
    if (first >= ExtendedSkinHeader && Read(bytes, SkinHeader, 4))
        result.shadowBatches = TableAt(bytes, SkinHeader, 12, ExtendedSkinHeader);
    for (std::size_t i = 0; i < result.vertices.count; ++i) {
        if (Read(result.vertices.bytes, i * 2, 2) >= model.vertices.count)
            throw std::runtime_error("SKIN references an absent M2 vertex");
    }
    for (std::size_t i = 0; i < result.triangles.count; ++i) {
        if (Read(result.triangles.bytes, i * 2, 2) >= result.vertices.count)
            throw std::runtime_error("SKIN references an absent local vertex");
    }
    for (std::size_t i = 0; i < result.batches.count; ++i) {
        const auto batch = result.batches.bytes.subspan(i * 24, 24);
        if (Read(batch, 4, 2) >= result.sections.count ||
            Read(batch, 10, 2) >= model.materials.count)
            throw std::runtime_error("SKIN references an absent section or M2 material");
    }
    return result;
}

Profile ReadProfile(Bytes bytes, const Model& model) { return ReadProfileImpl(bytes, model, false); }
Profile ReadWorldProfile(Bytes bytes, const Model& model) { return ReadProfileImpl(bytes, model, true); }

std::vector<std::uint8_t> WriteDrawProfile(const Profile& profile)
{
    std::vector<std::uint8_t> out(SkinHeader);
    Put32(out, 0, 0x4e494b53);
    Put32(out, 44, profile.boneLimit);
    AppendTable(out, 4, profile.vertices);
    AppendTable(out, 12, profile.triangles);
    AppendTable(out, 20, profile.boneIndices);
    AppendTable(out, 28, profile.sections);
    AppendTable(out, 36, profile.batches);
    return out;
}
}

