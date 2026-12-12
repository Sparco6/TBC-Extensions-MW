#include "NativeStatic.hpp"
#include "NativeSkinPalette.hpp"
#include "NativeWorld/PrimaryWeight.hpp"
#include "PlayableAnimations.hpp"
#include "ParticleGravity.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace wotlkadapt {
namespace {
constexpr std::size_t Limit = 16 * 1024 * 1024;

Bytes Part(Bytes in, std::size_t off, std::size_t len)
{
    if (off > in.size() || len > in.size() - off)
        throw std::runtime_error("Wrath field out of bounds");
    return in.subspan(off, len);
}

std::uint32_t Get(Bytes in, std::size_t off, std::size_t width = 4)
{
    auto b = Part(in, off, width);
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < width; ++i)
        v |= std::uint32_t(b[i]) << (8 * i);
    return v;
}

Table Array(Bytes in, std::size_t off, std::size_t stride)
{
    const auto count = Get(in, off);
    const auto pos = Get(in, off + 4);
    if (!count)
        return {{}, 0};
    if (pos < 0x130 || pos > in.size() || count > (in.size() - pos) / stride)
        throw std::runtime_error("Wrath array out of bounds");
    return {Part(in, pos, count * stride), count};
}

void Require(bool condition, const char* reason)
{
    if (!condition)
        throw std::runtime_error(reason);
}

struct Writer {
    std::vector<std::uint8_t> data = std::vector<std::uint8_t>(0x144);
    std::size_t limit = Limit;
    AnimatedModelReport* report = nullptr;

    void Put(std::size_t pos, std::uint32_t value, std::size_t width = 4)
    {
        for (std::size_t i = 0; i < width; ++i)
            data.at(pos + i) = static_cast<std::uint8_t>(value >> (8 * i));
    }

    std::size_t Add(std::size_t field, std::uint32_t count, Bytes bytes)
    {
        if (!count)
            return 0;
        const auto start = (data.size() + 15) & ~std::size_t(15);
        Require(start <= limit && bytes.size() <= limit - start, "Native model exceeds size limit");
        data.resize(start);
        data.insert(data.end(), bytes.begin(), bytes.end());
        Put(field, count);
        Put(field + 4, static_cast<std::uint32_t>(start));
        return start;
    }

    std::size_t Add(std::size_t field, Table table) { return Add(field, table.count, table.bytes); }

    void Copy(std::size_t dst, Bytes source)
    {
        std::ranges::copy(source, data.begin() + dst);
    }

    void EmptyTrack(std::size_t pos) { Put(pos + 2, 0xffff, 2); }
};

void String(Writer& w, std::size_t field, Table name)
{
    if (name.count && name.bytes.back()!=0) {
        Require(w.report && name.count<4096 && std::ranges::all_of(name.bytes,[](auto c) {
            return c>=32 && c<127;
        }),"Unterminated asset string");
        std::vector<std::uint8_t> terminated(name.bytes.begin(),name.bytes.end());
        terminated.push_back(0);
        w.Add(field,name.count+1,terminated);
        ++w.report->stringTerminatorsAdded;
        return;
    }
    w.Add(field, name);
}

void CheckLookup(Table table, std::uint32_t bound, bool sentinel)
{
    for (std::size_t i = 0; i < table.count; ++i) {
        const auto word = Get(table.bytes, i * 2, 2);
        if(!(word < bound || (sentinel && word == 0xffff)))
            throw std::runtime_error("Unsupported static lookup value: value="+std::to_string(word)+" bound="+std::to_string(bound)+" index="+std::to_string(i));
    }
}

// Recipes present in the original 8606 item assets. The native resolver
// silently substitutes Mod for unknown recipes, so check the environment
// mask as well as the modes before publishing a batch.
bool HasNativeCombiner(unsigned count, unsigned first, unsigned second, unsigned environment)
{
    if (count == 1)
        return (first == 0 && environment == 0) ||
            ((first == 1 || first == 4) && environment <= 1);
    if (environment == 0)
        return (first == 1 && (second == 0 || second == 1 || second == 3 || second == 4)) ||
            (first == 4 && second == 1);
    return environment == 2 && first == 1 && second <= 4;
}

struct DrawTables {
    std::vector<std::uint8_t> recipes;
    std::map<std::array<unsigned,3>,unsigned> worldRecipes;
    unsigned AddWorldRecipe(unsigned count,unsigned first,unsigned second) {
        const std::array<unsigned,3> key{count,first,second};
        if(auto at=worldRecipes.find(key);at!=worldRecipes.end())return at->second;
        const unsigned index=static_cast<unsigned>(recipes.size()/2);
        Require(index+3<=0xffff,"Native world material table exceeds batch index");
        const auto mapped=(second==6 || second==8)?4u:(second==7 || second==9 || second==10)?3u:second;
        const unsigned words[]={first,mapped,second>=6?world::MaterialMarker:0u,second};
        for(unsigned word:words){recipes.push_back(static_cast<std::uint8_t>(word));recipes.push_back(static_cast<std::uint8_t>(word>>8));}
        worldRecipes.emplace(key,index);return index;
    }

    unsigned AddRecipe(unsigned count, unsigned first, unsigned second)
    {
        for (std::size_t i = 0; i + 1 < recipes.size(); i += 4)
            if (recipes[i] == first && (count == 1 ||
                (i + 3 < recipes.size() && recipes[i + 2] == second)))
                return static_cast<unsigned>(i / 2);
        const auto index = static_cast<unsigned>(recipes.size() / 2);
        Require(index <= 0xffff, "Native combiner table exceeds batch index");
        recipes.insert(recipes.end(), {static_cast<std::uint8_t>(first), 0,
            static_cast<std::uint8_t>(second), 0});
        return index;
    }
};

struct SequenceSpan {
    unsigned start;
    unsigned end;
    unsigned source;
};
struct Timeline {
    std::vector<SequenceSpan> entries;
    Table sequences;
    const ReadAnimation& readAnimation;
    mutable std::map<unsigned, std::vector<std::uint8_t>> companions;
    mutable std::size_t companionBytes = 0;
    std::size_t limit = Limit;
    bool animated = false;
    bool world = false;
    AnimatedModelReport* report = nullptr;
    std::vector<std::pair<unsigned, unsigned>> embeddedHeaderRanges;

    std::size_t size() const { return entries.size(); }
    const SequenceSpan& operator[](std::size_t at) const { return entries[at]; }

    Bytes Keys(Bytes model, unsigned root, bool global) const
    {
        const auto row = sequences.bytes.subspan(root * 64, 64);
        if (global || (Get(row, 12) & 0x130))
            return model;
        const auto found = companions.find(root);
        if (found != companions.end())
            return found->second;
        Require(static_cast<bool>(readAnimation), "External animation reader unavailable");
        auto bytes = readAnimation(Get(row, 0, 2), Get(row, 2, 2));
        Require(!bytes.empty() && bytes.size() <= limit - companionBytes,
            "Missing or oversized external animation");
        if (bytes.size() >= 4) {
            const auto magic = Get(bytes, 0);
            Require(magic != 0x324d4641 && magic != 0x41534641 && magic != 0x42534641 &&
                magic != 0x41464d32 && magic != 0x41465341 && magic != 0x41465342,
                "Chunked external animation requires normalization");
        }
        companionBytes += bytes.size();
        return companions.emplace(root, std::move(bytes)).first->second;
    }
};

Table AnimationArray(Bytes model, Bytes headers, unsigned group, std::size_t stride, Bytes payload)
{
    if (group >= headers.size() / 8)
        return {};
    const auto count = Get(headers, group * 8);
    const auto offset = Get(headers, group * 8 + 4);
    if (!count)
        return {};
    Require((model.data() != payload.data() || offset >= 0x130) &&
        offset <= payload.size() && count <= (payload.size() - offset) / stride,
        "External or inline animation span is invalid");
    return {payload.subspan(offset, count * stride), count};
}

unsigned ResolveInlineSequence(Table sequences, unsigned index, bool animated = false)
{
    for (unsigned remaining = sequences.count; remaining; --remaining) {
        Require(index < sequences.count, "Invalid animation alias");
        const auto row = sequences.bytes.subspan(index * 64, 64);
        const auto flags = Get(row, 12);
        if (!(flags & 0x40))
            return index;
        const auto alias = Get(row, 62, 2);
        // DataNew exports retain an alias bit on self-contained sequences.
        // Only a self reference with resident data may terminate here; all
        // track spans are subsequently checked against that sequence.
        if (animated && alias == index && (flags & 0x130)) return index;
        index = alias;
    }
    throw std::runtime_error("Cyclic animation alias");
}

void AppendWord(std::vector<std::uint8_t>& out, unsigned value)
{
    for (unsigned i = 0; i != 4; ++i)
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

void WriteTrack(Writer& w, std::size_t dst, Bytes src, std::size_t field,
    Bytes neutral, const Timeline& timeline, Table globals, bool event = false,
    bool promoteByte = false, bool particlePreview = false, bool camera = false,
    bool sharedParticleConstant = false)
{
    const auto mode = Get(src, field, 2);
    const auto global = Get(src, field + 2, 2);
    // Cameras store spline triples in both 264 and 8606. Their Hermite and
    // Bezier modes are native (SampleM2SplineVector/FloatTrack), not ordinary
    // bone scalar/quaternion keys. Preserve their tangents and mode verbatim.
    Require(mode <= (camera ? 3u : 1u) && (global == 0xffff || global < globals.count),
        "Unsupported inline animation track");
    Require(!event || !timeline.animated || global == 0xffff,
        "Native animated event requires per-sequence ranges");
    const auto times = Array(src, field + 4, 8);
    const auto keys = event ? Table{} : Array(src, field + 12, 8);
    Require(event || keys.count == times.count, "Animation group count mismatch");
    Require((timeline.animated && global == 0xffff && times.count <= 4096) ||
        times.count <= (global == 0xffff ? timeline.size() : 1u),
        "Unsupported inline animation group count");
    w.Put(dst, mode, 2);
    w.Put(dst + 2, global, 2);
    std::vector<std::uint8_t> ranges, stamps, values;
    const auto slots = global == 0xffff ? timeline.size() : 1u;
    const auto wireStride = promoteByte ? 1u : neutral.size();
    for (std::size_t i = 0; i < slots; ++i) {
        const auto start = global == 0xffff ? timeline[i].start : 0u;
        auto end = global == 0xffff ? timeline[i].end : Get(globals.bytes, global * 4);
        // Modern particle tracks with one group/one key are static properties,
        // initialized once by the source client, not values unique to sequence0.
        // Keep explicit multi-group visibility/rate gates animation-dependent.
        const bool constant = sharedParticleConstant && !event && times.count==1 && keys.count==1 &&
            Get(times.bytes,0)==1 && Get(keys.bytes,0)==1;
        const auto group = global == 0xffff && !constant ? timeline[i].source : 0u;
        const auto first = static_cast<unsigned>(stamps.size() / 4);
        const bool populated = (group < times.count && Get(times.bytes, group * 8)) ||
            (group < keys.count && Get(keys.bytes, group * 8));
        const auto payload = populated ? timeline.Keys(src, group, global != 0xffff) : src;
        const auto ts = AnimationArray(src, times.bytes, group, 4, payload);
        const auto vs = event ? Table{} : AnimationArray(src, keys.bytes, group, wireStride, payload);
        Require(event || ts.count == vs.count, "Animation key count mismatch");
        if (global != 0xffff && !end && ts.count && (!event || !timeline.animated)) {
            // Some backports omit the global period but retain timestamped
            // tracks. The longest track determines the shared native period.
            end = Get(ts.bytes, (ts.count - 1) * 4);
            Require(end <= 0x7fffffffu, "Invalid inferred global animation duration");
            const auto nativePeriod = Get(w.data, 0x18) + global * 4;
            w.Put(nativePeriod, std::max(end, Get(w.data, nativePeriod)));
        }
        Require((static_cast<std::size_t>(ts.count) + 2) * std::max(4u, static_cast<unsigned>(neutral.size())) <=
            w.limit - std::max(stamps.size(), values.size()), "Inline animation exceeds native buffer limit");
        bool corruptEventGroup = false;
        bool corruptValueGroup = false;
        if (timeline.animated && !event && !promoteByte && neutral.size()!=8 && neutral.size()%4==0) {
            for (std::size_t offset=0;offset<vs.bytes.size();offset+=4) {
                const float value=std::bit_cast<float>(Get(vs.bytes,offset));
                corruptValueGroup |= !std::isfinite(value) || (!timeline.world && std::abs(value)>1.e12f);
            }
        }
        if ((event || camera) && timeline.animated) {
            unsigned previous=0;
            for (unsigned key=0;key<ts.count;++key) {
                const auto stamp=Get(ts.bytes,key*4);
                corruptEventGroup |= stamp<previous || stamp>end-start;
                previous=stamp;
            }
            if (ts.count && payload.data() == src.data()) {
                const auto offset=static_cast<std::size_t>(ts.bytes.data()-src.data());
                const auto endOffset=offset+ts.bytes.size();
                for (const auto& [begin,endHeader]:timeline.embeddedHeaderRanges)
                    corruptEventGroup |= offset<endHeader && endOffset>begin;
            }
            for (unsigned key = 0; key < ts.count; ++key) {
                if (Get(ts.bytes, key * 4) == 0x3032444du) {
                    corruptEventGroup = true;
                    if (timeline.report) ++timeline.report->invalidEventMarkers;
                }
            }
        }
        if (corruptEventGroup || corruptValueGroup) {
            // A marker means this span addresses exporter/header bytes, not
            // an event time array. Do not reinterpret the remaining header
            // DWORDs (version, lengths, etc.) as legitimate event timestamps.
            if (camera || corruptValueGroup) {
                // Preserve explicit base positions/projections and substitute
                // the typed neutral only for a corrupt camera/value group.
                // Report this source repair rather than claiming fidelity.
                if (timeline.report) {
                    if (corruptValueGroup) ++timeline.report->invalidValueGroups;
                    else ++timeline.report->invalidCameraGroups;
                }
                AppendWord(stamps,start); values.insert(values.end(),neutral.begin(),neutral.end());
                if (end>start) { AppendWord(stamps,start+1); values.insert(values.end(),neutral.begin(),neutral.end()); }
                if (global==0xffff) { AppendWord(ranges,first); AppendWord(ranges,static_cast<unsigned>(stamps.size()/4)-1); }
            } else {
                if (timeline.report) ++timeline.report->invalidEventGroups;
                if (global == 0xffff) { AppendWord(ranges, first); AppendWord(ranges, first); }
            }
            continue;
        }
        unsigned last = 0;
        bool globalUpperKeyRetained = false;
        for (unsigned key = 0; key < ts.count; ++key) {
            if (globalUpperKeyRetained) {
                if (timeline.report) ++timeline.report->unreachableGlobalKeys;
                continue;
            }
            // A noninterpolated single value is constant over the entire
            // sequence, even when the exporter wrote a bogus timestamp.
            const auto t = particlePreview && !mode && !event && ts.count == 1
                ? 0u : Get(ts.bytes, key * 4);
            if (!event && timeline.animated && global!=0xffff && t>end-start) {
                // The first upper neighbor can still affect interpolation
                // within the loop. Preserve it verbatim; only subsequent
                // tail keys are unreachable by the modulo-period clock.
                if (mode && !globalUpperKeyRetained && last<end-start && stamps.size()/4>first)
                    globalUpperKeyRetained=true;
                else {
                    if (timeline.report) ++timeline.report->unreachableGlobalKeys;
                    continue;
                }
            }
            if ((t < last && !(timeline.world && !event)) || (t > end - start && !(timeline.world && !event && global==0xffff) &&
                !(timeline.animated && global!=0xffff && globalUpperKeyRetained)))
                throw std::runtime_error(std::string("Invalid inline animation timestamp: field=") + std::to_string(field) +
                    " key=" + std::to_string(t) + " previous=" + std::to_string(last) +
                    " duration=" + std::to_string(end - start) + " global=" + std::to_string(global));
            if (mode && !event && key && t == last) {
                const auto value = vs.bytes.subspan(key * wireStride, wireStride);
                if (std::ranges::equal(vs.bytes.subspan((key - 1) * wireStride, wireStride), value))
                    continue;
                if (timeline.animated) {
                    // Equal-time source keys select the last value. Collapse
                    // the zero-width interval before native interpolation.
                    std::ranges::copy(value,values.end()-neutral.size());
                    if (timeline.report) ++timeline.report->duplicateKeys;
                    continue;
                }
                Require(particlePreview, "Discontinuous interpolated animation key");
                const auto stampCount = stamps.size() / 4;
                if (t && (stampCount == first + 1 || Get(stamps, stamps.size() - 8) < start + t - 1)) {
                    stamps.resize(stamps.size() - 4);
                    AppendWord(stamps, start + t - 1);
                } else {
                    std::ranges::copy(value, values.end() - neutral.size());
                    continue;
                }
            }
            last = t;
            AppendWord(stamps, start + t);
            if (!event) {
                const auto value = vs.bytes.subspan(key * wireStride, wireStride);
                if (promoteByte)
                    AppendWord(values, value[0]);
                else
                    values.insert(values.end(), value.begin(), value.end());
            }
        }
        // Empty value tracks and single-key tracks both need a sampleable
        // constant in native cached pose. Keep event ranges half-open.
        Require(event || !ts.count || stamps.size()/4>first,"Global animation has no reachable key");
        if (!event && ts.count <= 1) {
            if (!ts.count) {
                AppendWord(stamps, start);
                values.insert(values.end(), neutral.begin(), neutral.end());
            }
            if (last < end - start) {
                AppendWord(stamps, start + last + 1);
                const std::vector<std::uint8_t> tail(values.end() - neutral.size(), values.end());
                values.insert(values.end(), tail.begin(), tail.end());
            }
        }
        if (global == 0xffff) {
            AppendWord(ranges, first);
            AppendWord(ranges, static_cast<unsigned>(stamps.size() / 4) - (event ? 0u : 1u));
        }
    }
    if(timeline.world && !event && global!=0xffff) {
        AppendWord(ranges,0);AppendWord(ranges,static_cast<unsigned>(stamps.size()/4)-1);
    }
    if (!ranges.empty()) {
        AppendWord(ranges, timeline.world && !event ? world::TrackGuardFirst : 0);
        AppendWord(ranges, timeline.world && !event ? world::TrackGuardLast : 0);
    }
    // 8606's event walker (0x71A98F) indexes this table by the current
    // sequence without checking timestamp count first. Even an entirely
    // empty/rejected event needs its zero-width half-open ranges. Omitting
    // them leaves a null pointer, causing the observed 0x71A995 read fault.
    if (mode && !event) {
        std::vector<unsigned> sequenceBoundaries;
        if(timeline.world && global==0xffff)
            for(unsigned range=0;range+1<ranges.size()/8;++range)sequenceBoundaries.push_back(Get(ranges,range*8));
        for (std::size_t i = 4; i < stamps.size(); i += 4) {
            if(std::binary_search(sequenceBoundaries.begin(),sequenceBoundaries.end(),static_cast<unsigned>(i/4)))continue;
            if (Get(stamps, i) == Get(stamps, i - 4)) {
                // The only duplicate we synthesize is a duration-zero
                // sequence. Native interpolation must not divide by zero.
                throw std::runtime_error("Duplicate interpolated animation timestamp");
            }
        }
    }
    w.Add(dst + 4, static_cast<unsigned>(ranges.size() / 8), ranges);
    w.Add(dst + 12, static_cast<unsigned>(stamps.size() / 4), stamps);
    if (!event)
        w.Add(dst + 20, static_cast<unsigned>(values.size() / neutral.size()), values);
}

template<class T>
Bytes Key(const T& value)
{
    return {reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)};
}

float ParticleFloat(Bytes source, std::size_t at)
{
    const auto value = std::bit_cast<float>(Get(source, at));
    Require(std::isfinite(value), "Nonfinite particle value");
    return value;
}

struct LifetimeCurve {
    Table times;
    Table keys;
    unsigned stride;
    bool integer;
    float neutral;

    float Value(unsigned row, unsigned component) const
    {
        const auto at = row * stride + component * (integer ? 2 : 4);
        return integer ? static_cast<float>(Get(keys.bytes, at, 2)) : ParticleFloat(keys.bytes, at);
    }

    float Sample(unsigned time, unsigned component = 0) const
    {
        if (!times.count)
            return neutral;
        for (unsigned i = 0; i < times.count; ++i) {
            const auto next = Get(times.bytes, i * 2, 2);
            if (time > next)
                continue;
            if (time == next) {
                while (i + 1 < times.count && Get(times.bytes, (i + 1) * 2, 2) == next)
                    ++i;
                return Value(i, component);
            }
            if (!i)
                return Value(i, component);
            const auto prev = Get(times.bytes, (i - 1) * 2, 2);
            const auto blend = static_cast<float>(time - prev) / static_cast<float>(next - prev);
            return std::lerp(Value(i - 1, component), Value(i, component), blend);
        }
        return Value(times.count - 1, component);
    }
};

LifetimeCurve ReadLifetime(Bytes source, std::size_t at, unsigned stride, bool integer,
    float neutral, unsigned& midpoint, bool approximate = false)
{
    const LifetimeCurve curve{Array(source, at, 2), Array(source, at + 8, stride), stride, integer, neutral};
    Require(curve.times.count == curve.keys.count, "Invalid particle lifetime key count");
    unsigned previous = 0;
    for (unsigned i = 0; i < curve.times.count; ++i) {
        const auto time = Get(curve.times.bytes, i * 2, 2);
        Require((i == 0 || previous <= time) && time <= 32767, "Invalid particle lifetime timestamps");
        if (i && previous == time)
            Require(approximate || std::ranges::equal(curve.keys.bytes.subspan((i - 1) * stride, stride),
                curve.keys.bytes.subspan(i * stride, stride)), "Discontinuous particle lifetime key");
        if (time != 0 && time != 32767) {
            Require(approximate || midpoint == 0 || midpoint == time,
                "Particle lifetime requires more native breakpoints");
            if (!midpoint)
                midpoint = time;
        }
        previous = time;
    }
    return curve;
}

void WriteParticles(Writer& w, Bytes source, Table particles, unsigned bones, unsigned textures,
    const Timeline& timeline, Table globals, bool particlePreview, bool extendedParticles,const BindParticle& bindParticle,
    const world::BindWorldParticle& bindWorldParticle)
{
    const std::vector<std::uint8_t> rows(particles.count * 504);
    const auto dest = w.Add(0x13c, particles.count, rows);
    const auto first = particles.count ? static_cast<std::size_t>(particles.bytes.data() - source.data()) : 0;
    constexpr std::array<unsigned, 10> tracks{52, 72, 92, 112, 132, 152, 176, 200, 220, 240};
    constexpr float zero = 0;
    constexpr std::uint8_t enabled = 1;
    for (unsigned i = 0; i < particles.count; ++i) {
        const auto src = first + i * 476;
        const auto at = dest + i * 504;
        const auto flags = Get(source, src + 4);
        const bool worldBound=static_cast<bool>(bindWorldParticle);
        auto worldDescriptor=worldBound?world::ReadParticle(source,src):world::Particle{};

        const bool multi=(flags&0x10000000u)!=0;
        const unsigned packed=Get(source,src+22,2),primary=multi?(packed&31):packed;
        Require(Get(source, src + 20, 2) < bones && primary < textures,
            "Invalid particle bone or texture");
        const bool drawHead = (flags & 0x20000u) != 0;
        const bool drawTail = (flags & 0x40000u) != 0;
        Require(Get(source, src + 40, 1) <= (false?7u:6u) && Get(source, src + 41, 1) >= 1 &&
            Get(source, src + 41, 1) <= 3 && (drawHead || drawTail),
            "Unsupported Wrath particle layout or geometry");
        Require(!multi,"Modern multi-texture particle data is excluded");
        for (const unsigned field : {172u, 196u, 308u, 312u, 376u, 380u, 388u})
            Require(ParticleFloat(source, src + field) == 0 || particlePreview || worldBound,
                "Unrepresentable particle variance");
        w.Copy(at, Part(source, src, 24));
        if(multi){w.Put(at+22,primary,2);w.Put(at+4,flags&~0x70000000u);}
        std::vector<std::uint8_t> gravityStorage;
        particle::Vector directional{};
        bool customGravity=false;
        if ((!worldBound || false) && (flags & 0x800000u)) {
            gravityStorage.assign(source.begin(),source.end());
            const auto groups = Array(source, src + 132 + 12, 8);
            bool firstGravity=true,constant=true,vertical=true;
            particle::Vector firstVector{};
            for (unsigned group = 0; group < groups.count; ++group) {
                const auto field = static_cast<std::size_t>(groups.bytes.data() - source.data()) + group * 8;
                const auto values = Array(source, field, 4);
                if(!values.count)continue;
                const auto offset=static_cast<std::size_t>(values.bytes.data()-source.data());
                for(unsigned key=0;key<values.count;++key){
                    particle::Vector value{};
                    Require(particle::Decode(Get(values.bytes,key*4),value),"Invalid compressed particle gravity direction");
                    if(firstGravity){firstVector=value;firstGravity=false;}
                    else constant=constant && firstVector==value;
                    vertical=vertical && value[0]==0 && value[1]==0;
                    std::memcpy(gravityStorage.data()+offset+key*4,&value[2],4);
                }
            }
            if(!vertical){
                Require((extendedParticles || false) && constant,"Animated directional particle gravity requires vector-track support");
                customGravity=true;
                for(unsigned k=0;k<3;++k)directional[k]=-firstVector[k];
                // Native scalar gravity is zero; the extension integrates all
                // three components before native damping, using the same dt.
                for(unsigned group=0;group<groups.count;++group){
                    const auto field=static_cast<std::size_t>(groups.bytes.data()-source.data())+group*8;
                    const auto values=Array(source,field,4);
                    if(!values.count)continue;
                    const auto offset=static_cast<std::size_t>(values.bytes.data()-source.data());
                    std::fill_n(gravityStorage.begin()+offset,values.count*4,std::uint8_t{0});
                }
            }
            w.Put(at + 4, flags & ~(0x800000u|(multi?0x70000000u:0u)));
        }
        for (const unsigned field : {24u, 32u}) {
            const auto name = Array(source, src + field, 1);
            if (name.count == 1 && name.bytes.front() == 0)
                continue; // Empty strings do not name a child model.
            if (name.count) {
                const std::string_view path(reinterpret_cast<const char*>(name.bytes.data()), name.count - 1);
                Require(path.ends_with(".m2") || path.ends_with(".M2") ||
                    (worldBound && (path.ends_with(".mdx") || path.ends_with(".MDX"))),
                    "Unsupported particle model dependency");
            }
            String(w, at + field, name);
        }
        w.Copy(at + 40, Part(source, src + 40, 12));
        
        // Wrath SetParticleStyle reads head/tail from the emitter flags.
        // Native 8606 reads a single geometry enum at 0x2c instead.
        w.Put(at + 44, drawHead && drawTail ? 2u : (drawTail ? 1u : 0u), 2);
        for (unsigned j = 0; j < tracks.size(); ++j)
            WriteTrack(w, at + 52 + j * 28, j==4 && !gravityStorage.empty()?Bytes(gravityStorage):source, src + tracks[j], Key(zero), timeline, globals,
                false, false, particlePreview, false, worldBound);
        WriteTrack(w, at + 476, source, src + 456, Key(enabled), timeline, globals,
            false, false, particlePreview, false, worldBound);

        if(worldBound) {
            // Reserve the same worst-case life/rate capacity used by 12340.
            // Runtime reads subtract these margins before its authored RNG.
            for(const auto& [track,margin]:std::array<std::pair<unsigned,float>,2>{{{5,std::abs(worldDescriptor.lifeVariation)},{6,std::abs(worldDescriptor.rateVariation)}}}) {
                const auto field=at+52+track*28;const auto count=Get(w.data,field+20),offset=Get(w.data,field+24);
                for(unsigned key=0;key<count;++key)w.Put(offset+key*4,std::bit_cast<unsigned>(ParticleFloat(w.data,offset+key*4)+margin));
            }
            // Only structural native profiles are needed here. The installed
            // world draw hook evaluates the original, independently timed
            // tracks per particle, including discontinuities and XY scale.
            w.Put(at+332,std::bit_cast<unsigned>(.5f));
            for(unsigned j=0;j<3;++j) {
                w.Put(at+336+j*4,0xffffffffu);
                w.Put(at+348+j*4,std::bit_cast<unsigned>(1.f));
            }
            for(unsigned j=0;j<10;++j)w.Put(at+360+j*2,0,2);
        } else {

        unsigned middle = 0;
        const auto color = ReadLifetime(source, src + 260, 12, false, 255, middle, particlePreview);
        const auto alpha = ReadLifetime(source, src + 276, 2, true, 32767, middle, particlePreview);
        const auto scale = ReadLifetime(source, src + 292, 8, false, 1, middle, particlePreview);
        if (particlePreview) {
            // Prefer the strongest opacity transition when the source curves
            // use different breakpoints. Native shares one knot across all three.
            float largestDeviation = 0;
            for (unsigned j = 0; j < alpha.times.count; ++j) {
                const auto t = Get(alpha.times.bytes, j * 2, 2);
                const auto expected = std::lerp(alpha.Sample(0), alpha.Sample(32767), t / 32767.0f);
                const auto deviation = std::abs(alpha.Value(j, 0) - expected);
                if (deviation > largestDeviation) {
                    middle = t;
                    largestDeviation = deviation;
                }
            }
        }
        unsigned cellsMiddle = 0;
        const auto head = ReadLifetime(source, src + 316, 2, true, 0, cellsMiddle, particlePreview);
        cellsMiddle = 0;
        const auto tail = ReadLifetime(source, src + 332, 2, true, 0, cellsMiddle, particlePreview);
        for (const auto& cells : {head, tail})
            for (unsigned j = 1; j < cells.times.count; ++j)
                Require(particlePreview || cells.Value(j, 0) == cells.Value(0, 0), "Animated particle atlas cell");
        const auto cellCount = Get(source, src + 48, 2) * Get(source, src + 50, 2);
        const auto sampleCell = [&](const LifetimeCurve& curve, unsigned time) {
            const auto cell = std::lround(curve.Sample(time));
            Require(cell >= 0 && cell <= 32767 && (!particlePreview || cellCount != 0),
                "Particle atlas cell outside grid");
            // The experimental path loops oversized frame indices inside
            // the declared grid so the native emitter cannot sample out of bounds.
            if (particlePreview)
                return static_cast<unsigned>(cell) % cellCount;
            return static_cast<unsigned>(cell);
        };
        middle = middle ? middle : 16384;
        w.Put(at + 332, std::bit_cast<unsigned>(static_cast<float>(middle) / 32767.0f));
        const std::array<unsigned, 3> fractions{0, middle, 32767};
        for (unsigned j = 0; j < fractions.size(); ++j) {
            const auto t = fractions[j];
            for (unsigned channel = 0; channel < 4; ++channel) {
                const float value = channel == 3 ? alpha.Sample(t) * 255 / 32767 : color.Sample(t, 2 - channel);
                Require(value >= 0 && value <= 255, "Particle colour outside native range");
                w.Put(at + 336 + j * 4 + channel, static_cast<unsigned>(std::lround(value)), 1);
            }
            const auto width = scale.Sample(t);
            const auto height = scale.Sample(t, 1);
            Require(particlePreview || (width >= 0 && height >= 0 && std::abs(width - height) <= 1e-6f),
                "Particle has independent XY scale");
            const auto size = particlePreview ? std::sqrt(std::max(width, 0.0f)) *
                std::sqrt(std::max(height, 0.0f)) : width;
            Require(std::isfinite(size), "Invalid native particle scale");
            w.Put(at + 348 + 4 * j, std::bit_cast<unsigned>(size));
            const auto headCell = sampleCell(head, t);
            w.Put(at + 360 + 2 * j, headCell, 2);
            w.Put(at + 366 + 2 * j, headCell, 2);
            if (j < 2) {
                const auto tailCell = sampleCell(tail, t);
                w.Put(at + 372 + 2 * j, tailCell, 2);
                w.Put(at + 376 + 2 * j, tailCell, 2);
            }
        }
        }
        for (unsigned j = 0; j < 7; ++j)
            w.Put(at + 380 + 4 * j, std::bit_cast<unsigned>(ParticleFloat(source, src + 348 + 4 * j)));
        w.Put(at + 408, std::bit_cast<unsigned>(ParticleFloat(source, src + 384)));
        for (unsigned j = 0; j < 14; ++j)
            w.Put(at + 412 + 4 * j, std::bit_cast<unsigned>(ParticleFloat(source, src + 392 + 4 * j)));
        w.Add(at + 468, Array(source, src + 448, 12));
        if(worldBound) {
            Require((!customGravity || false) && !multi,"World particle extended modern force dialect is not original 12340");

            const auto id=bindWorldParticle(i,std::move(worldDescriptor));
            Require(id>0 && id<=65535,"Invalid world particle descriptor");
            w.Put(at+436,std::bit_cast<unsigned>(static_cast<float>(id)));w.Put(at+440,0);w.Put(at+444,0);
            w.Put(at+448,std::bit_cast<unsigned>(world::ParticleMarker));
        } else {
        bool combinedWind=false;
        if(customGravity && !multi)for(unsigned k=0;k<4;++k)combinedWind=combinedWind || ParticleFloat(w.data,at+436+k*4)!=0;
        if(multi || combinedWind){
            Require(static_cast<bool>(bindParticle),"Combined particle force binding unavailable");
            Require(multi || !(flags&0x80000000u),"Combined force with modern high-bit wind needs dialect metadata");
            std::array<float,3> wind{};
            for(unsigned k=0;k<3;++k)wind[k]=ParticleFloat(w.data,at+436+k*4);
            const auto id=bindParticle(i,flags,packed,customGravity?directional:particle::Vector{},wind,ParticleFloat(w.data,at+448));
            Require(id>0 && id<=65535,"Invalid multi-texture particle descriptor");
            w.Put(at+436,std::bit_cast<unsigned>(static_cast<float>(id)));w.Put(at+440,0);w.Put(at+444,0);
            w.Put(at+448,std::bit_cast<unsigned>(particle::MultiTextureMarker));
        }else if(customGravity){
            for(unsigned k=0;k<3;++k)w.Put(at+436+k*4,std::bit_cast<unsigned>(directional[k]));
            w.Put(at+448,std::bit_cast<unsigned>(particle::DirectionalMarker));
        }
        }
    }
}

void WriteRibbons(Writer& w, Bytes source, unsigned bones, unsigned textures, unsigned materials,
    const Timeline& timeline, Table globals, const BindRibbonPriority& bindPriority)
{
    const auto ribbons = Array(source, 0x120, 176);
    const std::vector<std::uint8_t> rows(ribbons.count * 220);
    const auto dest = w.Add(0x134, ribbons.count, rows);
    constexpr std::array<float, 3> white{1, 1, 1};
    constexpr std::uint16_t opaque = 32767, firstSlot = 0;
    constexpr float zero = 0;
    constexpr std::uint8_t enabled = 1;
    const std::array<Bytes, 6> defaults{Key(white), Key(opaque), Key(zero), Key(zero), Key(firstSlot), Key(enabled)};
    constexpr std::array<unsigned, 6> fields{36, 56, 76, 96, 132, 152};
    constexpr std::array<unsigned, 6> targets{36, 64, 92, 120, 164, 192};
    for (unsigned i = 0; i < ribbons.count; ++i) {
        const auto row = ribbons.bytes.subspan(i * 176, 176);
        const auto src = static_cast<std::size_t>(row.data() - source.data());
        const auto at = dest + i * 220;
        Require(Get(row, 4) < bones, "Unsupported ribbon bone");
        // Native reference: ribbonColorIndex is dead; RGB comes from its
        // authored track. The adjacent UV lookup is live under flag 0x20000.
        // An explicit FFFF sentinel needs no transform. Never drop an active
        // transform or accept an out-of-range lookup as an identity fallback.
        if(Get(source,16)&0x20000u){
            const auto lookup=static_cast<std::int8_t>(row[175]);
            Require(lookup>=-1,"Ribbon UV lookup below disabled sentinel");
            if(lookup>=0){
                const auto transforms=Array(source,0x98,2);
                const auto units=Get(row,20);
                Require(static_cast<unsigned>(lookup)<=transforms.count && units<=transforms.count-static_cast<unsigned>(lookup),"Ribbon UV lookup outside transform table");
                for(unsigned unit=0;unit<units;++unit)
                    Require(Get(transforms.bytes,(lookup+unit)*2,2)==0xffff,"Active ribbon UV transform runtime unavailable");
            }
        }
        const auto priority=static_cast<std::int16_t>(Get(row,172,2));
        const auto metadata=Get(row,174,2);
        if(priority || metadata){
            Require(static_cast<bool>(bindPriority), "Ribbon priority runtime unavailable");
            bindPriority(i,priority,metadata);
        }
        w.Copy(at, row.first(20));
        const auto textureLookup = Array(source, src + 20, 2);
        const auto materialLookup = Array(source, src + 28, 2);
        Require(textureLookup.count && materialLookup.count, "Missing ribbon textures or materials");
        CheckLookup(textureLookup, textures, false);
        CheckLookup(materialLookup, materials, false);
        w.Add(at + 20, textureLookup);
        w.Add(at + 28, materialLookup);
        w.Copy(at + 148, row.subspan(116, 16));
        for (unsigned track = 0; track < fields.size(); ++track)
            WriteTrack(w, at + targets[track], source, src + fields[track], defaults[track], timeline, globals);
    }
}

}

std::vector<std::uint8_t> EncodeModel(Bytes source, std::span<const Bytes> skins,
    const ReadAnimation& readAnimation, bool particlePreview, bool fullTracks, bool animated,
    AnimatedModelReport* report,const BindParticle& bindParticle={},const BindRibbonPriority& bindRibbonPriority={}, bool worldModel=false,
    const world::BindWorldParticle& bindWorldParticle={},bool nativeNAMaterials=false,Bytes itemCombiners={},NativeItemGeometry* geometry=nullptr)
{
    const auto byteLimit = animated ? 128u * 1024u * 1024u : static_cast<unsigned>(Limit);
    // Build valid 256/64/53/21-matrix profiles in client-owned memory when an
    // HD export supplies only a large palette. Never mutate archive assets or
    // disable native GPU skinning for the entire scene.
    auto paletteStorage=animated?palette::Prepare(source,skins,worldModel):palette::Result{};
    std::vector<Bytes> paletteViews;
    if(!paletteStorage.model.empty()) {
        source=paletteStorage.model;
        for(auto const& skin:paletteStorage.skins)paletteViews.emplace_back(skin);
        skins=paletteViews;
    }
    const auto model = ReadModel(source, byteLimit);
    std::vector<std::uint8_t> nativeMaterialBytes(model.materials.bytes.begin(),model.materials.bytes.end());
    const auto sourceName=Array(source,8,1);
    Require(model.profiles==skins.size() && !skins.empty(),"Missing SKIN profiles");
    const auto supportedFlags=0x0132f0bfu | (Get(source,0x128)==0?0x200u:0u);
    Require((model.flags & ~supportedFlags)==0,"Unsupported WotLK item flags");
    const auto seq=Array(source,0x1c,64);
    const auto bone = Array(source, 0x2c, 88);
    const auto particles = Array(source, 0x128, 476);
    const auto globals = Array(source, 0x14, 4);
    const auto colors = Array(source, 0x48, 40);
    const auto opacity = Array(source, 0x58, 20);
    world::PrimaryWeightLookup primaryWeights(Array(source,0x90,2).bytes,opacity.count);
    const auto textureAnimations = Array(source, 0x60, 60);
    Require(seq.count >= 1 && seq.count <= 4096 && bone.count >= 1 && bone.count <= (animated ? 1024u : 256u) &&
        (model.vertices.count >= 3 || (worldModel && !model.vertices.count)), "Unsupported item sequence or bone count");
    for (std::size_t i = 0; i < bone.count; ++i) {
        const auto row = bone.bytes.subspan(i * 88, 88);
        const auto parent = Get(row, 8, 2);
        Require(parent == 0xffff || parent < i, "Unsupported bone hierarchy");
    }
    const auto sourceSeq = Array(source, 0x24, 2);
    CheckLookup(sourceSeq, seq.count, true);
    CheckLookup(Array(source, 0x34, 2), bone.count, true);
    CheckLookup(Array(source, 0x68, 2), model.textures.count, true);
    CheckLookup(Array(source, 0x78, 2), bone.count, false);
    CheckLookup(model.textureLookup, model.textures.count, false);
    if(!worldModel)CheckLookup(Array(source, 0x88, 2), 2, true);
    CheckLookup(Array(source, 0x90, 2), std::max(1u, Get(source, 0x58)), true);
    auto transforms = Array(source, 0x98, 2);
    std::vector<std::uint8_t> identityTransforms;
    if (animated && !textureAnimations.count && transforms.count) {
        for (unsigned i=0;i<transforms.count;++i)
            Require(Get(transforms.bytes,i*2,2)==0 || Get(transforms.bytes,i*2,2)==0xffff,
                "Invalid implicit identity texture transform");
        identityTransforms.assign(transforms.count*2,255);
        transforms={identityTransforms,transforms.count};
    }
    CheckLookup(transforms, textureAnimations.count, true);
    for (std::size_t i = 0; i < model.materials.count; ++i)
        Require(Get(model.materials.bytes, i * 4 + 2, 2) <= 6u, "Unsupported native blend mode");
    for (std::size_t i = 0; i < model.vertices.count; ++i) {
        const auto v = model.vertices.bytes.subspan(i * 48, 48);
        for (unsigned j = 0; j < 4; ++j)
            Require(!v[12 + j] || v[16 + j] < bone.count, "Invalid static vertex bone");
    }
    bool hasGeometry = false;
    const auto firstPosition = model.vertices.count ? model.vertices.bytes.first(12) : Bytes{};
    for (std::size_t i = 1; i < model.vertices.count; ++i)
        hasGeometry |= !std::ranges::equal(firstPosition, model.vertices.bytes.subspan(i * 48, 12));
    Require(hasGeometry || (worldModel && !model.vertices.count), "Degenerate item geometry");

    const auto sourceCoordinates = Array(source, 0x88, 2);
    auto coordinates = sourceCoordinates;
    std::vector<std::uint8_t> repeatedPrimaryCoordinates;
    std::vector<std::uint8_t> worldCoordinates;
    std::vector<std::vector<unsigned>> worldCoordinateStarts;
    if(worldModel) {
        // 12340 CM2Shared::GetEffect/SubstituteSimpleShaders selects T1/T2
        // in the vertex shader, not by using the raw lookup as a UV array
        // index. Selector 2 is legal (Diffuse_T2); values >2 mean Env.
        // 8606 instead passes these words directly to its vertex preparer.
        // Materialize each batch's actual shader inputs, keeping UV0/UV1
        // distinct and never allowing a selector 2 to read past M2Vertex.
        for(auto skin:skins) {
            const auto profile=ReadWorldProfile(skin,model);auto& starts=worldCoordinateStarts.emplace_back();
            for(unsigned batch=0;batch<profile.batches.count;++batch) {
                const auto row=profile.batches.bytes.subspan(batch*24,24);
                if(Get(row,2,2)==0x8000 && !false){starts.push_back(0);continue;}
                const auto stages=Get(row,14,2),start=Get(row,18,2);
                // The same exporter convention already handled by the HD
                // route below occurs in original Wrath cosmetic wing models:
                // one zero selector denotes primary UV for both draw stages.
                const bool implicitPrimary=sourceCoordinates.count==1 && start==0 && Get(sourceCoordinates.bytes,0,2)==0;
                Require(stages>=1 && stages<=2 && (implicitPrimary ||
                    (start<=sourceCoordinates.count && stages<=sourceCoordinates.count-start)),
                    "Invalid world material coordinate span");
                starts.push_back(static_cast<unsigned>(worldCoordinates.size()/2));
                for(unsigned unit=0;unit<stages;++unit) {
                    const auto selector=implicitPrimary?0:Get(sourceCoordinates.bytes,(start+unit)*2,2);
                    const unsigned coordinate=implicitPrimary?0:selector>2?0xffffu:stages==1?(selector?1u:0u):unit;
                    worldCoordinates.push_back(static_cast<std::uint8_t>(coordinate));
                    worldCoordinates.push_back(static_cast<std::uint8_t>(coordinate>>8));
                }
            }
        }
        Require(worldCoordinates.size()/2<65535,"World coordinate table exceeds batch index");
        coordinates={worldCoordinates,static_cast<unsigned>(worldCoordinates.size()/2)};
    }
    // HD exporters encode the all-primary-UV case as a single zero lookup,
    // including two-texture draws. Materialize the implicit second UV0 entry
    // for the native resolver, which always reads both stage selectors.
    if (!worldModel && animated && sourceCoordinates.count == 1 && Get(sourceCoordinates.bytes, 0, 2) == 0) {
        repeatedPrimaryCoordinates = {0, 0, 0, 0};
        coordinates = {repeatedPrimaryCoordinates, 2};
    }
    Require(itemCombiners.empty() || (worldModel && nativeNAMaterials && itemCombiners.size()%2==0 && itemCombiners.size()/2<=65535),"Invalid owned item combiner table");
    const bool hasOverrides = (model.flags & 8) != 0 || !itemCombiners.empty();
    bool nativeOverrides = hasOverrides || (worldModel && !worldCoordinates.empty());
    if (fullTracks && !hasOverrides)
        for (auto skin : skins) {
            const auto profile = worldModel ? ReadWorldProfile(skin, model) : ReadProfile(skin, model);
            for (std::size_t i = 0; i < profile.batches.count; ++i) {
                const auto batch = profile.batches.bytes.subspan(i * 24, 24);
                nativeOverrides |= Get(batch, 14, 2) == 2 || Get(batch, 2, 2) == 0x8000;
            }
        }
    const auto overrides = !itemCombiners.empty()?Table{itemCombiners,static_cast<unsigned>(itemCombiners.size()/2)}:
        (hasOverrides ? Array(source, 0x130, 2) : Table{});
    DrawTables tables;
    std::vector<Profile> profiles;
    std::vector<std::vector<std::uint8_t>> sections;
    std::vector<std::vector<std::uint8_t>> batches;
    std::vector<NativeItemGeometry::Profile> geometryProfiles;
    unsigned profileIndex=0;
    for (auto skin : skins) {
        const auto p = worldModel ? ReadWorldProfile(skin, model) : ReadProfile(skin, model);
        if(geometry){
            NativeItemGeometry::Profile origin;origin.sourceProfile=paletteStorage.model.empty()?profileIndex:0;
            if(paletteStorage.model.empty()){
                for(unsigned i=0;i<p.sections.count;++i)origin.sections.push_back(i);
                for(unsigned i=0;i<p.batches.count;++i)origin.batches.push_back(i);
            }else{
                Require(profileIndex<paletteStorage.sectionSources.size()&&profileIndex<paletteStorage.batchSources.size(),"Native item palette provenance missing");
                origin.sections=paletteStorage.sectionSources[profileIndex];origin.batches=paletteStorage.batchSources[profileIndex];
            }
            Require(origin.sections.size()==p.sections.count&&origin.batches.size()==p.batches.count,"Native item geometry provenance shape mismatch");
            geometryProfiles.push_back(std::move(origin));
        }
        auto& nativeSections = sections.emplace_back(p.sections.bytes.begin(), p.sections.bytes.end());
        for (std::size_t i = 0; i < p.sections.count; ++i) {
            const auto section = p.sections.bytes.subspan(i * 48, 48);
            const auto start = Get(section, 4, 2);
            const auto count = Get(section, 6, 2);
            const auto paletteSize = Get(section, 12, 2);
            const auto paletteStart = Get(section, 14, 2);
            Require(Get(section, 2, 2) == 0 &&
                start + count <= p.vertices.count &&
                Get(section, 8, 2) + Get(section, 10, 2) <= p.triangles.count &&
                paletteSize != 0 && paletteStart + paletteSize <= Get(source, 0x78),
                "Unsupported section ranges");
            unsigned influences = 0;
            for (unsigned local = start; local < start + count; ++local) {
                const auto vertex = Get(p.vertices.bytes, local * 2, 2);
                const auto weights = model.vertices.bytes.subspan(vertex * 48 + 12, 4);
                const auto indices = p.boneIndices.bytes.subspan(local * 4, 4);
                for (unsigned j = 0; j < 4; ++j)
                    if (weights[j]) {
                        Require(indices[j] < paletteSize, "Invalid skin bone index");
                        influences = std::max(influences, j + 1);
                    }
            }
            // Native 8606 uses this word to select the vertex shader family.
            // Backport SKINs may leave it zero even with weighted vertices.
            nativeSections[i * 48 + 16] = static_cast<std::uint8_t>(influences);
            nativeSections[i * 48 + 17] = 0;
        }
        auto& nativeBatches = batches.emplace_back(p.batches.bytes.begin(), p.batches.bytes.end());
        std::vector<std::size_t> disabledBatches;
        for (std::size_t i = 0; i < p.batches.count; ++i) {
            const auto b = p.batches.bytes.subspan(i * 24, 24);
            const auto shader = Get(b, 2, 2);
            const auto material = Get(b, 10, 2);
            const auto stages = Get(b, 14, 2);
            const auto coord = worldModel?worldCoordinateStarts[profileIndex][i]:Get(b,18,2);
            if(worldModel){nativeBatches[i*24+18]=static_cast<std::uint8_t>(coord);nativeBatches[i*24+19]=static_cast<std::uint8_t>(coord>>8);}
            // Wrath marks merged-away batches with 0x8000. The remaining
            // active batch owns their draw; this entry must not draw twice.
            if (fullTracks && shader == 0x8000 && !false) {
                disabledBatches.push_back(i);
                continue;
            }
            // materialLayer is a sorting layer, not a material-table index.
            // ReadProfile already bounds-checks the actual material at +10.
            Require(stages >= 1 && stages <= 2 &&
                (Get(b, 8, 2) == 0xffff || Get(b, 8, 2) < colors.count) &&
                Get(b, 16, 2) + stages <= model.textureLookup.count &&
                (worldModel || coord < sourceCoordinates.count) && coord + stages <= coordinates.count &&
                Get(b, 20, 2) < Get(source, 0x90) &&
                Get(b, 22, 2) + stages <= transforms.count,
                "Unsupported static draw batch");
            if (!nativeOverrides) {
                // Without the override array Wrath recomputes a single-stage
                // shader from the material. Its stored shader number is not an
                // index into a combiner array (ordinary 264 items also use 14).
                Require(stages == 1 && !(shader & 0x8000), "Unsupported Wrath default combiner");
                nativeBatches[i * 24 + 2] = 0;
                nativeBatches[i * 24 + 3] = 0;
                continue;
            }
            const auto authoredBlend=Get(model.materials.bytes,material*4+2,2);
            // Native Alpha selects the required Mod shader family. The final
            // draw overrides its blend state using the explicit native tag.
            const auto blend=authoredBlend;
            const auto environment = (Get(coordinates.bytes, coord * 2, 2) == 0xffff ? 1u : 0u) |
                (stages == 2 && Get(coordinates.bytes, (coord + 1) * 2, 2) == 0xffff ? 2u : 0u);
            unsigned first;
            unsigned second;
            if (shader & 0x8000) {
                if(worldModel && nativeNAMaterials && shader>=0x8001 && shader<=0x8003 &&
                    stages==2 && blend==0 && environment==2 && Get(coordinates.bytes,coord*2,2)==0){
                    first=0;second=shader==0x8001?8u:shader==0x8002?9u:10u;
                }
                else {
                if(worldModel)throw std::runtime_error("World specialized shader requires its exact pixel program: shader="+std::to_string(shader)+" blend="+std::to_string(blend)+" stages="+std::to_string(stages)+" environment="+std::to_string(environment));
                Require(shader >= 0x8001 && shader <= 0x8003 && stages == 2 && blend == 0 && environment == 2 &&
                    Get(coordinates.bytes, coord * 2, 2) == 0,
                    "Unsupported specialized Wrath shader");
                // Experimental preview of Opaque_Mod2xNA_Alpha. Use the stock
                // two-sampler UV1/environment effect. Its pixel alpha differs
                // from Wrath, so keep this translation in the isolated build.
                first = 1;
                second = shader == 0x8001 ? 4u : 3u;
                }
            } else {
                if (hasOverrides) {
                    Require(shader + stages <= overrides.count, "Wrath combiner lookup out of range");
                    first = blend == 0 ? 0 : Get(overrides.bytes, shader * 2, 2);
                    second = stages == 2 ? Get(overrides.bytes, (shader + 1) * 2, 2) : 0;
                } else {
                    // Wrath CM2Shared::SubstituteSimpleShaders (0x00836980)
                    // recomputes BOTH-stage defaults when flag 8 is absent:
                    // unit 0 is Opaque/Mod from the material blend, unit 1
                    // remains Opaque. The stored shader is only a cache.
                    first = blend == 0 ? 0u : 1u;
                    second = 0;
                }
                // TBC's stock Mod2x keeps the colour operation of Wrath's
                // Mod2xNA, but also modulates alpha. The opaque two-stage
                // variants use the closest verified Mod-based effect.
                if (!worldModel && stages == 2 && (environment == 0 || environment == 2)) {
                    if ((second == 6 || second == 7) && (first == 0 || first == 1)) {
                        first = 1;
                        second = second == 6 ? 4u : 3u;
                    } else if (blend == 0 && first == 0 && (second == 0 || second == 1 || second == 3 || second == 4)) {
                        first = 1;
                    }
                }
            }
            // 8606 ResolveModelBatchShader -> 0x7521A0 has full MapObj
            // single/dual environment recipes. The older item allowlist only
            // covered the subset previously tested for attached item assets.
            const bool worldNativeRecipe=worldModel && environment<=3 &&
                (stages==1?first<=5:(stages==2 && first<=4 &&
                    (second<=5 || (nativeNAMaterials && first<=1 && second<=7) ||
                     (nativeNAMaterials && first==0 && (second>=8 && second<=10)))));
            if (!(worldNativeRecipe || HasNativeCombiner(stages, first, second, environment)))
                throw std::runtime_error(std::string("Wrath combiner recipe absent from verified TBC effects") +
                    " stages=" + std::to_string(stages) + " modes=" + std::to_string(first) + "/" +
                    std::to_string(second) + " env=" + std::to_string(environment) +
                    " blend=" + std::to_string(blend));
            const auto index = worldModel?tables.AddWorldRecipe(stages,first,second):tables.AddRecipe(stages, first, second);
            nativeBatches[i * 24 + 2] = static_cast<std::uint8_t>(index);
            nativeBatches[i * 24 + 3] = static_cast<std::uint8_t>(index >> 8);
        }
        for (auto i = disabledBatches.rbegin(); i != disabledBatches.rend(); ++i){
            nativeBatches.erase(nativeBatches.begin() + *i * 24, nativeBatches.begin() + (*i + 1) * 24);
            if(geometry)geometryProfiles.back().batches.erase(geometryProfiles.back().batches.begin()+*i);
        }
        if(worldModel)primaryWeights.Normalize(nativeBatches);
        Require(!fullTracks || !nativeBatches.empty() || (worldModel && !model.vertices.count), "Wrath profile has no active draw batch");
        profiles.push_back(p);
        ++profileIndex;
    }

    Writer w;
    w.limit = byteLimit;
    w.report = report;
    w.data.resize(0x14c);
    bool usesSecondUv = false;
    for (unsigned i = 0; i < coordinates.count; ++i)
        usesSecondUv |= Get(coordinates.bytes, i * 2, 2) == 1;
    // Stock PrepareVertices only honors the selected UV set from 0x107.
    w.Put(0, 0x3032444d);
    w.Put(4, particles.count || usesSecondUv ? 263 : 260);
    if (nativeOverrides) {
        w.Add(0x144, static_cast<std::uint32_t>(tables.recipes.size() / 2), tables.recipes);
    }
    w.Put(0x10, (model.flags & 0x18u) | (nativeOverrides ? 8u : 0u));
    String(w, 8, sourceName);
    w.Add(0x14, globals);
    Timeline timeline{{}, seq, readAnimation, {}, 0};
    timeline.limit = byteLimit;
    timeline.animated = animated;
    timeline.world = worldModel;
    timeline.report = report;
    if (animated) {
        // Some DataNew exporters append template MD20 headers and accidentally
        // point nonvisual event arrays into them. Header DWORDs are not event
        // times, even when a particular DWORD happens to fit the duration.
        for (std::size_t i=0x130;i+8<=source.size();++i) {
            if (source[i]!='M' || source[i+1]!='D' || source[i+2]!='2' || source[i+3]!='0') continue;
            const auto version=Get(source,i+4);
            if (version==260 || version==263 || version==264)
                timeline.embeddedHeaderRanges.emplace_back(static_cast<unsigned>(i),
                    static_cast<unsigned>(std::min(source.size(),i+0x130)));
        }
    }
    std::vector<std::uint8_t> nativeSequences(seq.count * 68);
    const auto firstSequence = w.Add(0x1c, seq.count, nativeSequences);
    unsigned start = 0;
    unsigned lookupSize = std::max(148u, sourceSeq.count);
    for (unsigned i = 0; i < seq.count; ++i) {
        const auto row = seq.bytes.subspan(i * 64, 64);
        const auto root = ResolveInlineSequence(seq, i, animated);
        const auto duration = Get(seq.bytes, root * 64 + 4);
        const auto nextVariation = Get(row, 60, 2);
        Require(nextVariation == 0xffff || nextVariation < seq.count, "Invalid animation variation");
        Require(duration < UINT32_MAX - start, "Native animation timeline overflow");
        const auto end = start + duration;
        const auto at = firstSequence + i * 68;
        w.Put(at, Get(row, 0, 2));
        w.Put(at + 4, start);
        w.Put(at + 8, end);
        w.Copy(at + 12, row.subspan(8, 54));
        w.Put(at + 16, (Get(row, 12) | 0x20u) & ~0x40u);
        timeline.entries.push_back({start, end, root});
        start = worldModel ? 0u : end + 1;
        lookupSize = std::max(lookupSize, Get(row, 0, 2) + 1);
    }
    std::vector<std::uint8_t> animLookup(lookupSize * 2, 255);
    // Modern exporters store a hash table here, not TBC's direct ID array.
    // Preserve each source-selected variation-chain head, but key it by the
    // referenced sequence's actual ID. Copying bucket N to animation N can
    // select an unrelated emote (and omit the requested animation entirely).
    bool hashedAnimations=animated && sourceSeq.count;
    if(hashedAnimations)for(unsigned bucket=0;bucket<sourceSeq.count;++bucket) {
        const auto index=Get(sourceSeq.bytes,bucket*2,2);
        if(index==0xffff)continue;
        const auto id=Get(seq.bytes,index*64,2);
        auto probe=id%sourceSeq.count;bool found=false;
        for(unsigned stride=1;stride<=sourceSeq.count;++stride) {
            const auto candidate=Get(sourceSeq.bytes,probe*2,2);
            if(candidate==0xffff)break;
            if(Get(seq.bytes,candidate*64,2)==id){found=candidate==index;break;}
            probe=static_cast<unsigned>((probe+static_cast<std::uint64_t>(stride)*stride)%sourceSeq.count);
        }
        if(!found){hashedAnimations=false;break;}
    }
    if (hashedAnimations) {
        for(unsigned bucket=0;bucket<sourceSeq.count;++bucket) {
            const auto index=Get(sourceSeq.bytes,bucket*2,2);
            if(index==0xffff)continue;
            const auto id=Get(seq.bytes,index*64,2);
            const auto slot=id*2;
            Require(Get(animLookup,slot,2)==0xffff || Get(animLookup,slot,2)==index,
                "Conflicting animation lookup heads");
            animLookup[slot]=static_cast<std::uint8_t>(index);
            animLookup[slot+1]=static_cast<std::uint8_t>(index>>8);
        }
    } else if(sourceSeq.count) {
        std::ranges::copy(sourceSeq.bytes, animLookup.begin());
    } else {
        for (unsigned i = 0; i < seq.count; ++i) {
            const auto row = seq.bytes.subspan(i * 64, 64);
            const auto slot = Get(row, 0, 2) * 2;
            if (Get(row, 2, 2) == 0 && animLookup[slot] == 255 && animLookup[slot + 1] == 255) {
                animLookup[slot] = static_cast<std::uint8_t>(i);
                animLookup[slot + 1] = static_cast<std::uint8_t>(i >> 8);
            }
        }
    }
    w.Add(0x24, lookupSize, animLookup);
    if(animated) {
        std::vector<std::uint16_t> lookup(lookupSize);
        for(unsigned i=0;i<lookupSize;++i)lookup[i]=static_cast<std::uint16_t>(Get(animLookup,i*2,2));
        const auto defaultId=lookup[0]!=0xffff?0u:lookup.size()>147 && lookup[147]!=0xffff?147u:Get(seq.bytes,0,2);
        const auto playable=BuildPlayableAnimations(lookup,defaultId);
        w.Add(0x2c,static_cast<unsigned>(playable.size()),
            {reinterpret_cast<const std::uint8_t*>(playable.data()),playable.size()*4});
    }

    // Use the full native pose path for translated meshes. The one-bone
    // shortcut uses a separate draw-view path. An unreferenced identity
    // child changes neither vertex weights nor the original bone palette.
    constexpr std::array<float, 3> zeroVector{};
    constexpr std::array<float, 3> unitVector{1, 1, 1};
    constexpr std::array<float, 4> unitQuaternion{0, 0, 0, 1};
    constexpr std::array<std::int16_t, 4> unitRotation{-32767, -32767, -32767, -1};
    constexpr std::uint16_t opaque = 32767;
    const auto nativeBoneCount = std::max(2u, bone.count);
    std::vector<std::uint8_t> nativeBones(nativeBoneCount * 112);
    const auto firstBone = w.Add(0x34, nativeBoneCount, nativeBones);
    for (std::size_t i = 0; i < nativeBoneCount; ++i) {
        const auto at = firstBone + i * 112;
        if (i < bone.count) {
            const auto row = bone.bytes.subspan(i * 88, 88);
            w.Copy(at, row.first(16));
            w.Copy(at + 100, row.subspan(76, 12));
            const auto origin = static_cast<std::size_t>(row.data() - source.data());
            const std::array<Bytes, 3> defaults{Key(zeroVector), Key(unitRotation), Key(unitVector)};
            for (unsigned track = 0; track < defaults.size(); ++track) {
                const auto field = origin + 16 + track * 20;
                if (Get(source, field + 4) || Get(source, field + 12))
                    WriteTrack(w, at + 16 + track * 28, source, field, defaults[track], timeline, globals);
                else
                    w.EmptyTrack(at + 16 + track * 28);
            }
        } else {
            w.Put(at, 0xffffffff);
            for (auto offset : {16, 44, 72})
                w.EmptyTrack(at + offset);
        }
    }
    std::size_t at = 0;
    w.Add(0x3c, Array(source, 0x34, 2));
    w.Add(0x44, model.vertices);
    std::array<std::uint8_t, 176> views{};
    const auto view = w.Add(0x4c, 4, views);
    for (std::size_t i = 0; i < 4; ++i) {
        const auto& p = profiles[std::min(i, profiles.size() - 1)];
        at = view + 44 * i;
        w.Add(at, p.vertices); w.Add(at + 8, p.triangles); w.Add(at + 16, p.boneIndices);
        w.Add(at + 24, p.sections.count, sections[std::min(i, sections.size() - 1)]);
        const auto& drawBatches = batches[std::min(i, batches.size() - 1)];
        w.Add(at + 32, static_cast<std::uint32_t>(drawBatches.size() / 24), drawBatches);
        w.Put(at + 40, p.boneLimit);
    }
    std::vector<std::uint8_t> textures(model.textures.bytes.size());
    const auto tex = w.Add(0x5c, model.textures.count, textures);
    for (std::size_t i = 0; i < model.textures.count; ++i) {
        const auto row = model.textures.bytes.subspan(16 * i, 16);
        w.Copy(tex + i * 16, row.first(8));
        const auto name = Array(source, static_cast<std::size_t>(row.data() - source.data()) + 8, 1);
        Require(Get(row, 0) != 0 || name.count > 1, "Missing named texture");
        String(w, tex + i * 16 + 8, name);
    }
    const auto writeChannels = [&](unsigned header, Table rows, std::span<const Bytes> defaults) {
        const auto stride = static_cast<unsigned>(defaults.size());
        const std::vector<std::uint8_t> native(rows.count * stride * 28);
        const auto dest = w.Add(header, rows.count, native);
        for (unsigned i = 0; i < rows.count; ++i) {
            const auto origin = static_cast<std::size_t>(rows.bytes.data() - source.data());
            for (unsigned j = 0; j < stride; ++j)
                WriteTrack(w, dest + (i * stride + j) * 28, source, origin + (i * stride + j) * 20,
                    defaults[j], timeline, globals);
        }
    };
    writeChannels(0x54, colors, std::array{Key(unitVector), Key(opaque)});
    if(!primaryWeights.needsOpaque)writeChannels(0x64, opacity, std::array{Key(opaque)});
    else {
        std::vector<std::uint8_t> tracks((opacity.count+1)*28);const auto dest=w.Add(0x64,opacity.count+1,tracks);
        const auto origin=opacity.count?static_cast<std::size_t>(opacity.bytes.data()-source.data()):0u;
        for(unsigned i=0;i<opacity.count;++i)WriteTrack(w,dest+i*28,source,origin+i*20,Key(opaque),timeline,globals);
        const auto unit=dest+opacity.count*28;w.Put(unit+2,0xffff,2);
        // One explicit key, no sequence ranges: constant1 for every animation.
        constexpr unsigned zeroTime=0;w.Add(unit+12,1,Key(zeroTime));w.Add(unit+20,1,Key(opaque));
    }
    writeChannels(0x74, textureAnimations, std::array{Key(zeroVector), Key(unitQuaternion), Key(unitVector)});

    const auto lights = Array(source, 0x108, 156);
    if (lights.count) {
        const std::vector<std::uint8_t> nativeLights(lights.count * 212);
        const auto firstLight = w.Add(0x11c, lights.count, nativeLights);
        constexpr float zero = 0.0f, one = 1.0f;
        constexpr std::uint8_t visible = 1;
        const std::array defaults{Key(unitVector), Key(one), Key(unitVector), Key(one),
            Key(zero), Key(zero), Key(visible)};
        for (unsigned i = 0; i < lights.count; ++i) {
            const auto row = lights.bytes.subspan(i * 156, 156);
            const auto lightBone = Get(row, 2, 2);
            Require(Get(row, 0, 2) <= 1 && (lightBone == 0xffff || lightBone < bone.count),
                "Invalid item light type or bone");
            const auto target = firstLight + i * 212;
            const auto origin = static_cast<std::size_t>(row.data() - source.data());
            w.Copy(target, row.first(16));
            for (unsigned track = 0; track < defaults.size(); ++track)
                WriteTrack(w, target + 16 + track * 28, source, origin + 16 + track * 20,
                    defaults[track], timeline, globals, false, track == 6);
        }
    }
    const auto attachments = Array(source, 0xf0, 40);
    const auto attachmentLookup = Array(source, 0xf8, 2);
    CheckLookup(attachmentLookup, attachments.count, true);
    w.Add(0x10c, attachmentLookup);
    const std::vector<std::uint8_t> nativeAttachments(attachments.count * 48);
    const auto firstAttachment = w.Add(0x104, attachments.count, nativeAttachments);
    // 8606 samples attachments through the byte reader at 715100. DWORD
    // promotion encoded 1,0,0,0 and hid a child after the first time sample.
    constexpr std::uint8_t enabled = 1;
    for (unsigned i = 0; i < attachments.count; ++i) {
        const auto row = attachments.bytes.subspan(i * 40, 40);
        Require(Get(row, 4) < bone.count, "Invalid attachment bone");
        const auto target = firstAttachment + i * 48;
        w.Copy(target, row.first(20));
        WriteTrack(w, target + 20, source, static_cast<std::size_t>(row.data() - source.data()) + 20,
            Key(enabled), timeline, globals);
    }
    const auto events = Array(source, 0x100, 36);
    const std::vector<std::uint8_t> nativeEvents(events.count * 44);
    const auto firstEvent = w.Add(0x114, events.count, nativeEvents);
    for (unsigned i = 0; i < events.count; ++i) {
        const auto row = events.bytes.subspan(i * 36, 36);
        Require(Get(row, 8) == UINT32_MAX || Get(row, 8) < bone.count, "Invalid event bone");
        const auto target = firstEvent + i * 44;
        w.Copy(target, row.first(24));
        WriteTrack(w, target + 24, source, static_cast<std::size_t>(row.data() - source.data()) + 24,
            {}, timeline, globals, true);
    }
    WriteParticles(w, source, particles, bone.count, model.textures.count, timeline, globals, particlePreview,fullTracks && !animated,bindParticle,bindWorldParticle);
    WriteRibbons(w, source, bone.count, model.textures.count, model.materials.count, timeline, globals,bindRibbonPriority);
    w.Add(0x7c, Array(source, 0x68, 2));
    w.Add(0x84,static_cast<std::uint32_t>(nativeMaterialBytes.size()/4),nativeMaterialBytes);


    w.Add(0x8c, Array(source, 0x78, 2));
    w.Add(0x94, model.textureLookup);
    std::vector<std::uint8_t> nativeCoordinates(coordinates.bytes.begin(), coordinates.bytes.end());
    // The native resolver requires two readable coordinates even for one stage.
    nativeCoordinates.insert(nativeCoordinates.end(), {0, 0});
    w.Add(0x9c, coordinates.count + 1, nativeCoordinates);
    if(worldModel)w.Add(0xa4,static_cast<unsigned>(primaryWeights.bytes.size()/2),primaryWeights.bytes);
    else w.Add(0xa4, Array(source, 0x90, 2));
    w.Add(0xac, transforms);
    w.Copy(0xb4, Part(source, 0xa0, 56));
    if (animated || fullTracks) {
        const auto collisionVertices = Array(source, 0xe0, 12);
        const auto collisionIndices = Array(source, 0xd8, 2);
        Require(collisionIndices.count % 3 == 0, "Invalid collision triangle count");
        CheckLookup(collisionIndices, collisionVertices.count, false);
        w.Add(0xec, collisionIndices);
        w.Add(0xf4, collisionVertices);
        w.Add(0xfc, Array(source, 0xe8, 12));
    }
    if (fullTracks && Get(source, 0x110)) {
        // Wrath camera: 100 bytes, three 20-byte spline tracks. Native 8606
        // camera: 124 bytes, three 28-byte tracks (Model2 camera schema).
        const auto cameras = Array(source, 0x110, 100);
        const std::vector<std::uint8_t> nativeCameras(cameras.count * 124);
        const auto firstCamera = w.Add(0x124, cameras.count, nativeCameras);
        constexpr std::array<float, 9> vectorSpline{};
        constexpr std::array<float, 3> scalarSpline{};
        std::vector<unsigned> cameraOrder(cameras.count),nativeCameraIndex(cameras.count);
        for(unsigned i=0;i<cameras.count;++i)cameraOrder[i]=i;
        // CModel:SetCamera selects a native array index. Some HD exports put
        // character selection (type 1) before portrait (type 0), which makes
        // the TBC selection UI show the portrait camera as a giant character.
        if(animated && cameras.count==2 && Get(cameras.bytes,0)<=1 && Get(cameras.bytes,100)<=1 &&
            Get(cameras.bytes,0)!=Get(cameras.bytes,100) && Get(cameras.bytes,0)==1)
            std::swap(cameraOrder[0],cameraOrder[1]);
        for (unsigned i = 0; i < cameras.count; ++i) {
            const auto row = cameras.bytes.subspan(cameraOrder[i] * 100, 100);
            nativeCameraIndex[cameraOrder[i]]=i;
            const auto origin = static_cast<std::size_t>(row.data() - source.data());
            const auto target = firstCamera + i * 124;
            for (const unsigned field : {4u, 8u, 12u, 36u, 40u, 44u, 68u, 72u, 76u})
                Require(std::isfinite(ParticleFloat(row, field)), "Invalid camera scalar");
            Require(ParticleFloat(row, 4) > 0 && ParticleFloat(row, 8) > ParticleFloat(row, 12) &&
                ParticleFloat(row, 12) > 0, "Invalid camera projection");
            w.Copy(target, row.first(16));
            WriteTrack(w, target + 16, source, origin + 16, Key(vectorSpline), timeline, globals, false, false, false, true);
            w.Copy(target + 44, row.subspan(36, 12));
            WriteTrack(w, target + 56, source, origin + 48, Key(vectorSpline), timeline, globals, false, false, false, true);
            w.Copy(target + 84, row.subspan(68, 12));
            WriteTrack(w, target + 96, source, origin + 80, Key(scalarSpline), timeline, globals, false, false, false, true);
        }
        const auto lookup = Array(source, 0x118, 2);
        for (unsigned i = 0; i < lookup.count; ++i)
            Require(Get(lookup.bytes, i * 2, 2) == 0xffff || Get(lookup.bytes, i * 2, 2) < cameras.count,
                "Invalid camera lookup");
        std::vector<std::uint8_t> cameraLookup(lookup.bytes.begin(),lookup.bytes.end());
        for(unsigned i=0;i<lookup.count;++i) {
            const auto old=Get(lookup.bytes,i*2,2);
            if(old!=0xffff){cameraLookup[i*2]=static_cast<std::uint8_t>(nativeCameraIndex[old]);cameraLookup[i*2+1]=static_cast<std::uint8_t>(nativeCameraIndex[old]>>8);}
        }
        w.Add(0x12c,lookup.count,cameraLookup);
    } else {
        Require(Get(source, 0x118) == 0, "Camera lookup without cameras");
    }
    if(geometry){
        NativeItemGeometry staged;
        Require(geometryProfiles.size()==profiles.size()&&!geometryProfiles.empty(),"Native item geometry profile provenance missing");
        for(unsigned i=0;i<4;++i)staged.profiles.push_back(geometryProfiles[std::min<std::size_t>(i,geometryProfiles.size()-1)]);
        *geometry=std::move(staged);
    }
    return std::move(w.data);
}

std::vector<std::uint8_t> EncodeNativeItem(Bytes source, std::span<const Bytes> skins,
    const ReadAnimation& readAnimation, AnimatedModelReport* report,
    const world::BindWorldParticle& bindParticle,const BindRibbonPriority& bindRibbonPriority,Bytes itemCombiners,NativeItemGeometry* geometry)
{
    if (source.size()<8 || Get(source,0)!=0x3032444du || Get(source,4)!=264)
        throw std::runtime_error("This package accepts only original MD20/264 WotLK item input");
    if (!itemCombiners.empty())
        throw std::runtime_error("Private modern material extensions are not part of this package");
    AnimatedModelReport local;
    if(!report)report=&local;
    *report={};
    return EncodeModel(source,skins,readAnimation,false,true,true,report,{},bindRibbonPriority,true,bindParticle,true,itemCombiners,geometry);
}
}

