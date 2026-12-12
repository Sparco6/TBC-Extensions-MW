#pragma once
#include <array>
#include <cmath>
#include <cstring>
namespace wotlkadapt::particle {
using ForceMatrix=std::array<float,16>;
struct WorldForceFrame {
    bool valid=false;
    float actorScale=1;
    std::array<float,9> inverseReference{1,0,0,0,1,0,0,0,1};
};
inline WorldForceFrame PrepareWorldForce(const ForceMatrix& actor,const ForceMatrix* reference){
    WorldForceFrame frame;
    for(float value:actor)if(!std::isfinite(value))return frame;
    frame.actorScale=std::sqrt(actor[0]*actor[0]+actor[1]*actor[1]+actor[2]*actor[2]);
    if(!std::isfinite(frame.actorScale))return frame;
    // The source host uses unitScale=1 for a zero-sized actor. Existing
    // world particles must still age; do not freeze them during a zero scale.
    if(frame.actorScale<=0)frame.actorScale=1;
    if(reference){
        for(float value:*reference)if(!std::isfinite(value))return frame;
        const auto& m=*reference;
        const double a=m[0],b=m[1],c=m[2],d=m[4],e=m[5],f=m[6],g=m[8],h=m[9],i=m[10];
        const double det=a*(e*i-f*h)-b*(d*i-f*g)+c*(d*h-e*g);
        if(!std::isfinite(det)||det==0)return frame;
        const std::array<double,9> inverse{(e*i-f*h)/det,(c*h-b*i)/det,(b*f-c*e)/det,
            (f*g-d*i)/det,(a*i-c*g)/det,(c*d-a*f)/det,(d*h-e*g)/det,(b*g-a*h)/det,(a*e-b*d)/det};
        for(unsigned n=0;n<9;++n){frame.inverseReference[n]=static_cast<float>(inverse[n]);if(!std::isfinite(frame.inverseReference[n]))return frame;}
    }
    frame.valid=true;return frame;
}
inline bool ConvertWorldForce(const WorldForceFrame& frame,const std::array<float,3>& force,std::array<float,3>& output){
    if(!frame.valid)return false;
    for(unsigned axis=0;axis<3;++axis){
        output[axis]=frame.actorScale*(force[0]*frame.inverseReference[axis]+force[1]*frame.inverseReference[3+axis]+force[2]*frame.inverseReference[6+axis]);
        if(!std::isfinite(output[axis]))return false;
    }
    return true;
}
inline thread_local WorldForceFrame worldForceFrame;
struct WorldForceScope {
    WorldForceFrame previous;
    explicit WorldForceScope(WorldForceFrame frame):previous(worldForceFrame){worldForceFrame=frame;}
    ~WorldForceScope(){worldForceFrame=previous;}
    WorldForceScope(const WorldForceScope&)=delete;
};
// Copies only call-owned values. The native effects owner guarantees a live
// model/reference during this call; no pointer is stored in the frame.
inline WorldForceFrame ModelForceFrame(const void* model){
    if(!model)return {};
    const auto* bytes=static_cast<const unsigned char*>(model);unsigned flags=0;std::memcpy(&flags,bytes+0x10,4);
    if(!(flags&1u))return {};
    ForceMatrix actor;std::memcpy(actor.data(),bytes+0x114,64);
    const ForceMatrix* reference=nullptr;std::memcpy(&reference,bytes+0x194,sizeof(reference));
    ForceMatrix owned;
    if(reference){std::memcpy(owned.data(),reference,64);return PrepareWorldForce(actor,&owned);}
    return PrepareWorldForce(actor,nullptr);
}
}
