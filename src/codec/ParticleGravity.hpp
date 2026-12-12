#pragma once
#include "ParticleForceSpace.hpp"
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
namespace wotlkadapt::particle {
// This opt-in marker is emitted only by our static-item adapter, never by a
// normal native model. It occupies the otherwise inactive wind-time field.
constexpr float DirectionalMarker=-8388608.0f;
using Vector=std::array<float,3>;
inline Vector SampledForce(const Vector& constant,const Vector& axis,float nativeScalar){
    Vector result=constant;for(unsigned i=0;i<3;++i)if(axis[i]!=0)result[i]+=axis[i]*nativeScalar;return result;
}
inline bool Decode(std::uint32_t packed,Vector& gravity) {
    const float x=static_cast<std::int8_t>(packed&255)/128.0f;
    const float y=static_cast<std::int8_t>((packed>>8)&255)/128.0f;
    const auto magnitude=static_cast<std::int16_t>(packed>>16);
    const float radius=1-x*x-y*y;
    if(radius<0)return false;
    const float scale=std::abs(static_cast<float>(magnitude))*0.04238648f;
    gravity={x*scale,y*scale,std::sqrt(radius)*(magnitude<0?-scale:scale)};
    return true;
}
template<class T> inline T Read(const void* bytes,unsigned at){T v;std::memcpy(&v,static_cast<const char*>(bytes)+at,sizeof(v));return v;}
template<class T> inline void Put(void* bytes,unsigned at,const T& v){std::memcpy(static_cast<char*>(bytes)+at,&v,sizeof(v));}

// The registry marker temporarily occupies native wind storage. Restore the
// authored wind for the native step, integrate the additional vector force,
// and always put the scalar descriptor storage back before returning.
template<class Original> bool StepCombined(void* system,void* particle,float dt,
    const Vector& gravity,const Vector& wind,float windTime,Original original,bool localImplosion=false,bool replaceScalarGravity=false){
    if(!std::isfinite(dt) || dt<0)return original(system,particle,dt);
    const auto saved=Read<std::array<float,4>>(system,0x1d8);
    const auto scalar=Read<float>(system,0x174);
    struct Restore {void* system;std::array<float,4> values;float scalar;bool replace;
        ~Restore(){Put(system,0x1d8,values);if(replace)Put(system,0x174,scalar);}} restore{system,saved,scalar,replaceScalarGravity};
    if(replaceScalarGravity)Put(system,0x174,0.f);
    Put(system,0x1d8,wind);Put(system,0x1e4,windTime);
    const auto velocity=Read<Vector>(particle,0x10);auto adjusted=velocity;
    for(unsigned k=0;k<3;++k)adjusted[k]+=gravity[k]*dt*0.5f;
    Put(particle,0x10,adjusted);
    const bool result=original(system,particle,dt);auto output=Read<Vector>(particle,0x10);
    const float damping=1-std::min(1.f,Read<float>(system,0x1d4)*dt);
    for(unsigned k=0;k<3;++k){output[k]+=gravity[k]*dt*0.5f*damping;if(std::abs(output[k])<1.e-8f)output[k]=0;}
    Put(particle,0x10,output);
    if(localImplosion || (Read<unsigned>(system,0x1a0)&0x800u)){
        auto motion=velocity;
        if(windTime>Read<float>(particle,0x1c))for(unsigned k=0;k<3;++k)motion[k]+=wind[k]*dt;
        const auto p=Read<Vector>(particle,0);return !(p[0]*motion[0]*dt+p[1]*motion[1]*dt+p[2]*motion[2]*dt>0);
    }
    return result;
}
template<class Original> bool Step(void* system,void* particle,float dt,Original original) {
    if(Read<float>(system,0x1e4)!=DirectionalMarker || !std::isfinite(dt) || dt<0)
        return original(system,particle,dt);
    const auto acceleration=Read<Vector>(system,0x1d8);
    const auto velocity=Read<Vector>(particle,0x10);
    auto half=velocity;
    for(unsigned k=0;k<3;++k)half[k]+=acceleration[k]*dt*0.5f;
    Put(particle,0x10,half);
    const bool result=original(system,particle,dt);
    auto updated=Read<Vector>(particle,0x10);
    const float drag=Read<float>(system,0x1d4);
    const float damping=1-std::min(1.0f,dt*drag);
    for(unsigned k=0;k<3;++k){
        updated[k]+=acceleration[k]*dt*0.5f*damping;
        if(updated[k]!=0 && std::abs(updated[k])<1.e-8f)updated[k]=0;
    }
    Put(particle,0x10,updated);
    if(Read<unsigned>(system,0x1a0)&0x800u){
        const auto position=Read<Vector>(particle,0);
        const float dot=position[0]*(velocity[0]*dt)+position[1]*(velocity[1]*dt)+position[2]*(velocity[2]*dt);
        return !(dot>0);
    }
    return result;
}
}
