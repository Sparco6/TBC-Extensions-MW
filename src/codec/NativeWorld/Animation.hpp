#pragma once
#include <cstdint>
#include <span>
#include <stdexcept>
#include <algorithm>
namespace wotlkadapt::world {
constexpr std::uint32_t TrackGuardFirst=0x574d5731u,TrackGuardLast=0x414e494du;
struct TrackRange {std::uint32_t first,last;};
struct TrackSample {std::uint32_t index,next;float factor;};
// Sequence-local keys retain original uint32 time words, including upper
// neighbors beyond a sequence's duration. Per-sequence ranges are authoritative;
// a cached index from another animation is never reused outside that range.
inline TrackSample SampleTrack(std::span<const std::uint32_t> times,TrackRange range,std::uint32_t time,std::uint32_t cached=0) {
    if(range.first>range.last || range.last>=times.size())throw std::runtime_error("Invalid world animation range");
    if(range.first==range.last)return {range.first,range.first,0};
    // 12340 CM2Model::FindKey, including the cache-dependent forward/backward
    // paths. Do not sort authored global tracks: Sunwell_FX has two overlapping
    // runs and the original engine intentionally retains its cached position.
    const auto count=range.last-range.first+1;
    unsigned key=cached>=range.first && cached<=range.last?cached-range.first:0u;
    const auto at=[&](unsigned i){return times[range.first+i];};
    const auto delta=time-at(key);
    if(delta<500)while(key<count-1 && at(key+1)<=time)++key;
    else if(delta>=0xfffffe0cu)while(key && at(key)>time)--key;
    else {
        key=0;
        if(time<500)while(key<count-1 && at(key+1)<=time)++key;
        else {
            unsigned high=count;
            while(key<high) {
                const auto middle=(high+key)>>1;
                if(middle>=count)break;
                if(time<at(middle)){if(!middle){key=0;break;}high=middle-1;}
                else {key=middle+1;if(key>=count || time<at(key)){key=middle;break;}}
            }
        }
    }
    const auto index=range.first+std::min(key,count-1);
    const auto next=index<range.last?index+1:index;
    if(next==index)return {index,index,0};
    const auto span=times[next]-times[index];
    if(!span)throw std::runtime_error("Zero width world animation interval");
    return {index,next,static_cast<float>(time-times[index])/static_cast<float>(span)};
}
}
