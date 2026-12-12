#pragma once
#include "../WrathProfile.hpp"
#include "../ParticleMultiTexture.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <functional>
#include <stdexcept>

namespace wotlkadapt::world {
constexpr float ParticleMarker=-8388605.f;
inline unsigned Word(Bytes b,std::size_t at,unsigned n=4) {
    if(at>b.size() || n>b.size()-at) throw std::runtime_error("World particle field outside model");
    unsigned v=0;for(unsigned i=0;i<n;++i)v|=unsigned(b[at+i])<<(8*i);return v;
}
inline float Scalar(Bytes b,std::size_t at) {
    const auto v=std::bit_cast<float>(Word(b,at));
    if(!std::isfinite(v))throw std::runtime_error("Nonfinite world particle scalar");return v;
}
template<unsigned N> struct Curve {
    std::vector<unsigned> times;
    std::vector<std::array<float,N>> values;
    std::array<float,N> Sample(float t) const {
        if(values.empty())return {};
        if(values.size()==1)return values.front();
        unsigned lo=0,hi=1;float blend=t;
        // Match 12340 PartTrackKeys: the two-key fast path uses normalized age
        // directly. General tracks choose the last equal-time lower key.
        if(values.size()!=2) {
            const float stamp=t*32767.f;
            const auto upper=std::upper_bound(times.begin(),times.end(),stamp);
            lo=upper==times.begin()?0u:static_cast<unsigned>(upper-times.begin()-1);
            lo=std::min(lo,static_cast<unsigned>(times.size()-2));hi=lo+1;
            const auto span=times[hi]-times[lo];
            blend=span ? (stamp-times[lo])/static_cast<float>(span) : 1.f;
        }
        std::array<float,N> out{};
        for(unsigned i=0;i<N;++i)out[i]=std::lerp(values[lo][i],values[hi][i],blend);
        return out;
    }
};
template<unsigned N> Curve<N> ReadCurve(Bytes b,std::size_t at,bool integer=false,bool signedFixed=false) {
    Curve<N> out;const auto count=Word(b,at),offset=Word(b,at+4);
    const auto keys=Word(b,at+8),values=Word(b,at+12);const unsigned size=integer?2:4;
    if(count!=keys || count>65536 || offset>b.size() || count>(b.size()-offset)/2 ||
       values>b.size() || count>(b.size()-values)/(size*N))throw std::runtime_error("Invalid world particle curve");
    for(unsigned i=0;i<count;++i) {
        const auto t=Word(b,offset+i*2,2);
        if(t>32767 || (i && t<out.times.back()))throw std::runtime_error("Unordered world particle curve");
        out.times.push_back(t);std::array<float,N> value{};
        for(unsigned j=0;j<N;++j) {
            const auto pos=values+(i*N+j)*size;
            value[j]=integer ? (signedFixed?static_cast<float>(static_cast<std::int16_t>(Word(b,pos,2)))/32767.f:static_cast<float>(Word(b,pos,2))) : Scalar(b,pos);
        }
        out.values.push_back(value);
    }
    return out;
}
struct Particle {
    std::array<float,3> gravity{};
    std::array<float,3> sampledGravityAxis{};
    bool replaceScalarGravity=false;
    bool worldGravity=false;
    unsigned flags=0,rows=0,cols=0;
    float lifeVariation=0,rateVariation=0,initialSpin=0,initialSpinVariation=0,spin=0,spinVariation=0;
    std::array<float,2> scaleVariation{};
    std::array<float,3> wind{};float windTime=0;
    Curve<3> color;Curve<1> alpha,head,tail;Curve<2> scale;
};
inline Particle ReadParticle(Bytes b,std::size_t at) {
    if(at>b.size() || 476>b.size()-at)throw std::runtime_error("Truncated world particle");
    Particle p;p.flags=Word(b,at+4);p.rows=Word(b,at+48,2);p.cols=Word(b,at+50,2);
    if(!p.rows || !p.cols || (p.rows&(p.rows-1)) || (p.cols&(p.cols-1)) || p.rows*p.cols>65536)throw std::runtime_error("Invalid world particle atlas");
    p.lifeVariation=Scalar(b,at+172);p.rateVariation=Scalar(b,at+196);
    p.scaleVariation={Scalar(b,at+308),Scalar(b,at+312)};
    p.initialSpin=Scalar(b,at+376);p.initialSpinVariation=Scalar(b,at+380);
    p.spin=Scalar(b,at+384);p.spinVariation=Scalar(b,at+388);
    for(unsigned i=0;i<3;++i)p.wind[i]=Scalar(b,at+416+i*4);
    p.windTime=Scalar(b,at+428);
    p.color=ReadCurve<3>(b,at+260);p.alpha=ReadCurve<1>(b,at+276,true,true);
    p.scale=ReadCurve<2>(b,at+292);p.head=ReadCurve<1>(b,at+316,true);p.tail=ReadCurve<1>(b,at+332,true);
    if(p.color.values.empty() || p.alpha.values.empty() || p.scale.values.empty())throw std::runtime_error("World particle lacks lifetime values");
    for(const auto& v:p.color.values)for(float c:v)if(c<0 || c>255)throw std::runtime_error("World particle color range");
    return p;
}
using BindWorldParticle=std::function<unsigned(unsigned,Particle)>;
inline unsigned Mix(unsigned v){v^=v>>16;v*=0x7feb352d;v^=v>>15;v*=0x846ca68b;return v^(v>>16);}
inline float Random(unsigned seed,unsigned component){return static_cast<float>(Mix(seed+component*0x9e3779b9u)>>8)*(2.f/16777216.f)-1.f;}
inline float Life(const Particle& p,float base,unsigned seed){return std::max(.001f,base+Random(seed,0)*p.lifeVariation);}
struct Appearance {std::array<float,3> color;float alpha;std::array<float,2> scale;unsigned head,tail;float angle;};
inline Appearance Sample(const Particle& p,float age,float life,unsigned seed,float opacity) {
    const float t=age/std::max(.001f,life);Appearance a{};
    a.color=p.color.Sample(t);a.alpha=p.alpha.Sample(t)[0]*opacity;a.scale=p.scale.Sample(t);
    const float x=std::max(.0001f,1+Random(seed,1)*p.scaleVariation[0]);
    const float y=(p.flags&0x80000u)?std::max(.0001f,1+Random(seed,2)*p.scaleVariation[1]):x;
    a.scale[0]*=x;a.scale[1]*=y;
    const unsigned cells=p.rows*p.cols;
    // 12340 masks the column and computes the row without clamping the authored
    // index. Oversized rows are texture coordinates handled by the sampler,
    // not CPU atlas array accesses (Missle_rocket02 deliberately uses these).
    const auto cell=[&](const Curve<1>& c){return c.values.empty()?0u:static_cast<unsigned>(std::clamp(std::nearbyint(c.Sample(t)[0]),0.f,65535.f));};
    a.head=cell(p.head);a.tail=cell(p.tail);
    if(p.head.values.empty() && (p.flags&0x10000u))a.head=Mix(seed+3)%cells;
    a.angle=p.initialSpin+Random(seed,3)*p.initialSpinVariation+age*(p.spin+Random(seed,4)*p.spinVariation);
    return a;
}
}
