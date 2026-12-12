#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace NativeBGRACompatibility {

constexpr unsigned kMaxMips = 16;
constexpr uint32_t kMaxDimension = 1024; // Conservative research-build limit, not a format limit.
constexpr size_t kBLP2HeaderBytes = 148;

enum class Reject : unsigned {
    None,
    HeaderUnavailable,
    MagicOrVersionMismatch,
    AlphaContractMismatch,
    DimensionInvalid,
    MipPairInvalid,
    MipAfterTerminator,
    MipCountInvalid,
    ArithmeticOverflow,
    MipSizeMismatch,
    MipRangeInvalid,
    MipOverlap,
    MipFlagMismatch
};

struct Mip {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t offset = 0;
    uint32_t declaredBytes = 0;
    uint32_t expectedBytes = 0;
};

struct Result {
    bool candidate = false;
    Reject reject = Reject::HeaderUnavailable;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t expectedPitch = 0;
    unsigned mipCount = 0;
    Mip mips[kMaxMips]{};
};

inline uint32_t U32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

inline bool IsPowerOfTwo(uint32_t value) {
    return value && !(value & (value - 1));
}

inline const char* RejectName(Reject reject) {
    switch (reject) {
    case Reject::None: return "NONE";
    case Reject::HeaderUnavailable: return "HEADER_UNAVAILABLE";
    case Reject::MagicOrVersionMismatch: return "MAGIC_OR_VERSION_MISMATCH";
    case Reject::AlphaContractMismatch: return "ALPHA_CONTRACT_MISMATCH";
    case Reject::DimensionInvalid: return "DIMENSION_INVALID";
    case Reject::MipPairInvalid: return "MIP_PAIR_INVALID";
    case Reject::MipAfterTerminator: return "MIP_AFTER_TERMINATOR";
    case Reject::MipCountInvalid: return "MIP_COUNT_INVALID";
    case Reject::ArithmeticOverflow: return "ARITHMETIC_OVERFLOW";
    case Reject::MipSizeMismatch: return "MIP_SIZE_MISMATCH";
    case Reject::MipRangeInvalid: return "MIP_RANGE_INVALID";
    case Reject::MipOverlap: return "MIP_OVERLAP";
    case Reject::MipFlagMismatch: return "MIP_FLAG_MISMATCH";
    default: return "UNKNOWN";
    }
}

// rangeAvailable must prove that [offset, offset + bytes) belongs to the same source.
// Offline callers use file bounds; the runtime caller uses guarded readable-memory ranges
// plus an exact path/metadata allowlist. This function contains the shared format contract.
template <typename RangeAvailable>
Result ValidateRawEncoding3(const uint8_t* header, size_t headerBytes, uint8_t expectedAlphaEncoding,
    RangeAvailable rangeAvailable, uint32_t maxDimension = kMaxDimension) {
    Result result;
    if (!header || headerBytes < kBLP2HeaderBytes) return result;
    if (std::memcmp(header, "BLP2", 4) != 0 || U32(header + 4) != 1) {
        result.reject = Reject::MagicOrVersionMismatch;
        return result;
    }
    if (header[8] != 3 || header[9] != 8 || header[10] != expectedAlphaEncoding) {
        result.reject = Reject::AlphaContractMismatch;
        return result;
    }
    if (header[11] > 1) { result.reject = Reject::MipFlagMismatch; return result; }
    result.width = U32(header + 12);
    result.height = U32(header + 16);
    if (!IsPowerOfTwo(result.width) || !IsPowerOfTwo(result.height) ||
        result.width > maxDimension || result.height > maxDimension) {
        result.reject = Reject::DimensionInvalid;
        return result;
    }
    const uint64_t pitch = uint64_t(result.width) * 4;
    if (pitch > UINT32_MAX) {
        result.reject = Reject::ArithmeticOverflow;
        return result;
    }
    result.expectedPitch = uint32_t(pitch);

    unsigned maxMips = 1;
    for (uint32_t n = (std::max)(result.width, result.height); n > 1; n >>= 1) ++maxMips;
    bool terminated = false;
    uint32_t mipWidth = result.width, mipHeight = result.height;
    uint64_t previousEnd = kBLP2HeaderBytes;
    for (unsigned i = 0; i < kMaxMips; ++i) {
        const uint32_t offset = U32(header + 20 + i * 4);
        const uint32_t declared = U32(header + 84 + i * 4);
        if (!offset || !declared) {
            if (offset != declared) {
                result.reject = Reject::MipPairInvalid;
                return result;
            }
            terminated = true;
            continue;
        }
        if (terminated) {
            result.reject = Reject::MipAfterTerminator;
            return result;
        }
        const uint64_t expected64 = uint64_t(mipWidth) * mipHeight * 4;
        const uint64_t end64 = uint64_t(offset) + declared;
        if (expected64 > UINT32_MAX || end64 > UINT32_MAX) {
            result.reject = Reject::ArithmeticOverflow;
            return result;
        }
        if (declared != expected64) {
            result.reject = Reject::MipSizeMismatch;
            return result;
        }
        if (offset < kBLP2HeaderBytes || !rangeAvailable(offset, declared)) {
            result.reject = Reject::MipRangeInvalid;
            return result;
        }
        if (uint64_t(offset) < previousEnd) {
            result.reject = Reject::MipOverlap;
            return result;
        }
        if (result.mipCount >= maxMips) { result.reject = Reject::MipCountInvalid; return result; }
        result.mips[result.mipCount++] = {mipWidth, mipHeight, offset, declared, uint32_t(expected64)};
        previousEnd = end64;
        mipWidth = (std::max)(1u, mipWidth / 2);
        mipHeight = (std::max)(1u, mipHeight / 2);
    }
    if (!result.mipCount) {
        result.reject = Reject::MipCountInvalid;
        return result;
    }
    if (result.mipCount > 1 && header[11] == 0) {
        result.reject = Reject::MipFlagMismatch;
        return result;
    }
    result.candidate = true;
    result.reject = Reject::None;
    return result;
}

template <typename RangeAvailable>
Result Validate(const uint8_t* header, size_t headerBytes, RangeAvailable rangeAvailable) {
    return ValidateRawEncoding3(header, headerBytes, 0, rangeAvailable);
}

} // namespace NativeBGRACompatibility
