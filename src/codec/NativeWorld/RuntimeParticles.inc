// Original 12340 particle lifetime data is owned by this registry. Native
// emitters retain only an integer descriptor id in explicitly marked storage.
// No emitter/particle pointer survives a call and item descriptors are separate.
namespace WorldParticleRuntime {
using Desc=wotlkadapt::world::Particle;
using wotlkadapt::particle::Read;
using wotlkadapt::particle::Put;
using Vec=std::array<float,3>;
std::mutex mutex;
std::vector<std::shared_ptr<const Desc>> descriptors;
std::map<std::string,unsigned> keys;
std::size_t descriptorBytes=0;
std::shared_ptr<const Desc> Get(void* emitter) {
    if(!emitter || Read<float>(emitter,0x1e4)!=wotlkadapt::world::ParticleMarker)return {};
    const auto id=Read<float>(emitter,0x1d8);
    if(!std::isfinite(id) || id<1 || id>65535 || id!=std::floor(id))return {};
    const std::lock_guard<std::mutex> lock(mutex);
    return id<=descriptors.size()?descriptors[static_cast<unsigned>(id)-1]:nullptr;
}
unsigned Register(const std::string& key,Desc desc) {
    const std::lock_guard<std::mutex> lock(mutex);
    if(auto at=keys.find(key);at!=keys.end())return at->second;
    const auto bytes=desc.color.values.size()*16+desc.alpha.values.size()*8+
        desc.scale.values.size()*12+desc.head.values.size()*8+desc.tail.values.size()*8+sizeof(Desc)+key.size();
    if(descriptors.size()>=65535 || bytes>64u*1024u*1024u-descriptorBytes)
        throw std::runtime_error("World particle registry capacity reached");
    // Publish the key and descriptor as one transaction. A map allocation
    // failure must not consume an unreachable descriptor or its byte budget.
    auto descriptor=std::make_shared<const Desc>(std::move(desc));
    const auto id=static_cast<unsigned>(descriptors.size()+1);
    const auto inserted=keys.emplace(key,id);
    try{descriptors.push_back(std::move(descriptor));}
    catch(...){keys.erase(inserted.first);throw;}
    descriptorBytes+=bytes;return id;
}
// A converted model publishes all new immutable descriptors together, after
// encoding and client allocation succeeded. Existing published IDs never move.
using PendingParticle=std::pair<std::string,Desc>;
std::vector<unsigned> RegisterBatch(std::vector<PendingParticle>& batch){
    const std::lock_guard<std::mutex> lock(mutex);
    std::vector<unsigned> ids(batch.size());
    struct Pending {const std::string* key;std::shared_ptr<const Desc> descriptor;};
    std::vector<Pending> pending;pending.reserve(batch.size());
    std::map<std::string,unsigned> local;std::size_t extraBytes=0;
    for(std::size_t i=0;i<batch.size();++i){
        auto& [key,desc]=batch[i];
        if(auto found=keys.find(key);found!=keys.end()){ids[i]=found->second;continue;}
        if(auto found=local.find(key);found!=local.end()){ids[i]=found->second;continue;}
        const auto bytes=desc.color.values.size()*16+desc.alpha.values.size()*8+
            desc.scale.values.size()*12+desc.head.values.size()*8+desc.tail.values.size()*8+sizeof(Desc)+key.size();
        if(descriptors.size()+pending.size()>=65535||descriptorBytes>64u*1024u*1024u||
           extraBytes>64u*1024u*1024u-descriptorBytes||bytes>64u*1024u*1024u-descriptorBytes-extraBytes)
            throw std::runtime_error("World particle registry capacity reached");
        ids[i]=static_cast<unsigned>(descriptors.size()+pending.size()+1);
        local.emplace(key,ids[i]);pending.push_back({&key,std::make_shared<const Desc>(std::move(desc))});extraBytes+=bytes;
    }
    using Iterator=decltype(keys)::iterator;std::vector<Iterator> inserted;inserted.reserve(pending.size());
    descriptors.reserve(descriptors.size()+pending.size());
    try{
        for(std::size_t i=0;i<pending.size();++i)inserted.push_back(keys.emplace(*pending[i].key,static_cast<unsigned>(descriptors.size()+i+1)).first);
    }catch(...){for(auto entry:inserted)keys.erase(entry);throw;}
    // Capacity and all throwing work are complete before descriptor publication.
    for(auto& entry:pending)descriptors.push_back(std::move(entry.descriptor));
    descriptorBytes+=extraBytes;return ids;
}

std::vector<std::size_t> StagedModelSlots(wotlkadapt::Bytes bytes,std::size_t expected){
    const auto count=wotlkadapt::world::Word(bytes,0x13c),offset=wotlkadapt::world::Word(bytes,0x140);
    if(count!=expected||count>65535||offset>bytes.size()||count>(bytes.size()-offset)/504)
        throw std::runtime_error("Staged native particle table mismatch");
    std::vector<std::size_t> slots;slots.reserve(count);
    for(unsigned i=0;i<count;++i){
        const auto at=static_cast<std::size_t>(offset)+i*504;
        if(wotlkadapt::world::Scalar(bytes,at+436)!=static_cast<float>(i+1)||
           wotlkadapt::world::Scalar(bytes,at+448)!=wotlkadapt::world::ParticleMarker)
            throw std::runtime_error("Staged native particle descriptor mismatch");
        slots.push_back(at+436);
    }
    return slots;
}

unsigned Seed(void* particle){return Read<std::uint16_t>(particle,0xe);}
float BaseLife(void* emitter,const Desc& desc){return Read<float>(emitter,0xa0)-std::abs(desc.lifeVariation);}
using SpawnFn=void(__thiscall*)(void*,float,void*);
using ScheduleFn=void(__thiscall*)(void*,float,void*);
using SimulateFn=void(__thiscall*)(void*,float,unsigned);
SpawnFn originalSpawn=nullptr;ScheduleFn originalSchedule=nullptr;SimulateFn originalSimulate=nullptr;
using ModelDrawFn=bool(__thiscall*)(void*,void*,const void*);
ModelDrawFn originalModelDraw=nullptr;
using SnapFn=void(__thiscall*)(void*,void*);
SnapFn originalSnap=nullptr;
using ProjectFn=int(__cdecl*)(const void*,float*,void*);
int NativeProject(const void* position,float* height,void*) {
    const auto project=*reinterpret_cast<ProjectFn*>(0xe2a40c);
    return project?project(position,height,*reinterpret_cast<void**>(0xe2a408)):0;
}
ProjectFn projectGround=&NativeProject;
struct Birth {std::uintptr_t emitter=0;unsigned seed=0;};
thread_local Birth birth;
using RandomFn=unsigned(__cdecl*)(void*);
using AppendFn=void(__thiscall*)(void*,const unsigned*);
using IntegrateFn=bool(__thiscall*)(void*,void*,float);
RandomFn nextRandom=reinterpret_cast<RandomFn>(0x41c0b0);
AppendFn appendSlot=reinterpret_cast<AppendFn>(0x42b860);
IntegrateFn integrateSprite=reinterpret_cast<IntegrateFn>(0x7ad9e0),integrateModel=reinterpret_cast<IntegrateFn>(0x7ae940);
const float* viewMatrix=reinterpret_cast<const float*>(0xbc4888);
Vec Transform(const Vec& v,bool position) {
    Vec out{};for(unsigned axis=0;axis<3;++axis)out[axis]=v[0]*viewMatrix[axis]+v[1]*viewMatrix[4+axis]+v[2]*viewMatrix[8+axis]+(position?viewMatrix[12+axis]:0.f);
    return out;
}
void __fastcall Spawn(void* emitter,void*,float dt,void* transform) {
    const auto desc=Get(emitter);if(!desc){originalSpawn(emitter,dt,transform);return;}
    const auto prior=birth;birth={reinterpret_cast<std::uintptr_t>(emitter),static_cast<std::uint16_t>(nextRandom(static_cast<char*>(emitter)+0x28))};
    struct Restore {Birth saved;~Restore(){birth=saved;}} restore{prior};
    originalSpawn(emitter,dt,transform);
    const auto count=Read<unsigned>(emitter,0x54);if(!count)return;
    const auto slots=Read<unsigned*>(emitter,0x58);const auto index=slots[count-1];
    const bool model=Read<unsigned>(emitter,0x24)!=0;
    auto* particle=Read<char*>(emitter,model?0x48:0x38)+index*(model?64:32);
    const auto seed=static_cast<std::uint16_t>(birth.seed);
    Put(particle,0xe,seed);
}
void __fastcall Snap(void* emitter,void*,void* particle) {
    const auto desc=Get(emitter);if(!desc){originalSnap(emitter,particle);return;}
    float height=0;if(!projectGround(particle,&height,nullptr))return;
    const auto seed=birth.emitter==reinterpret_cast<std::uintptr_t>(emitter)?birth.seed:Seed(particle);
    const auto scale=desc->scale.Sample(Read<float>(particle,0x1c)/wotlkadapt::world::Life(*desc,BaseLife(emitter,*desc),seed));
    Put(particle,8,height+std::max(scale[0],scale[1]));
}
void __fastcall Schedule(void* emitter,void*,float dt,void* transform) {
    const auto desc=Get(emitter);if(!desc){originalSchedule(emitter,dt,transform);return;}
    const float saved=Read<float>(emitter,0x9c);
    // Native emission accumulator/burst/path interpolation is retained. Only
    // the missing authored rate variation is supplied before that calculation.
    const unsigned seed=nextRandom(static_cast<char*>(emitter)+0x28);
    const float rate=std::max(0.f,saved-std::abs(desc->rateVariation)+wotlkadapt::world::Random(seed,5)*desc->rateVariation);
    Put(emitter,0x9c,rate);
    struct Restore {void* emitter;float value;~Restore(){Put(emitter,0x9c,value);}} restore{emitter,saved};
    originalSchedule(emitter,dt,transform);
}
void __fastcall Simulate(void* emitter,void*,float dt,unsigned options) {
    const auto desc=Get(emitter);if(!desc){originalSimulate(emitter,dt,options);return;}
    if(desc->worldGravity&&!wotlkadapt::particle::worldForceFrame.valid){
        static volatile LONG budget=8;if(InterlockedDecrement(&budget)>=0)Record("WORLD_PARTICLE_FORCE_CONTEXT_MISSING",InterlockedIncrement(&serial),"world force requires current actor/effect reference scope",0,0);
        return;
    }
    if(!std::isfinite(dt) || dt<=0)return;
    // 8606 0x7AFF90, preserving its owner lists, virtual prepare/retire,
    // child emission and swap/pop semantics. Retirement uses each particle's
    // authored life rather than the allocation margin stored in emitter A0.
    const unsigned flags=Read<unsigned>(emitter,0x1a0);
    auto** vtable=Read<void**>(emitter,0);
    if((flags&2) && (flags&0x21))reinterpret_cast<void(__thiscall*)(void*)>(vtable[0])(emitter);
    if(!options)Schedule(emitter,nullptr,dt,static_cast<char*>(emitter)+0x1f0);
    for(unsigned i=0;i<Read<unsigned>(emitter,0x54);) {
        auto* live=Read<unsigned*>(emitter,0x58);const auto index=live[i];
        const bool model=Read<unsigned>(emitter,0x24)!=0;
        auto* particle=Read<char*>(emitter,model?0x48:0x38)+index*(model?64:32);
        const float age=Read<float>(particle,0x1c)+dt;Put(particle,0x1c,age);
        bool alive=age<wotlkadapt::world::Life(*desc,BaseLife(emitter,*desc),Seed(particle));
        if(alive) {
            Put(particle,0xc,std::uint8_t{0});
            const auto previous=Read<Vec>(particle,0);
            auto gravity=wotlkadapt::particle::SampledForce(desc->gravity,desc->sampledGravityAxis,Read<float>(emitter,0x174));
            if(desc->worldGravity){Vec converted{};if(!wotlkadapt::particle::ConvertWorldForce(wotlkadapt::particle::worldForceFrame,gravity,converted))return;gravity=converted;}
            alive=wotlkadapt::particle::StepCombined(emitter,particle,dt,gravity,desc->wind,desc->windTime,
                [&](void* e,void* p,float t){return (model?integrateModel:integrateSprite)(e,p,t);},false,desc->replaceScalarGravity);
            if(alive) {
                for(unsigned childIndex=0;childIndex<Read<unsigned>(emitter,0x70);++childIndex) {
                    auto* child=Read<void*>(emitter,0x74+childIndex*4);
                    const auto origin=Read<Vec>(emitter,0x220);Put(emitter,0x220,Read<Vec>(particle,0));
                    const unsigned childFlags=Read<unsigned>(child,0x1a0);
                    if(childFlags&0x400)Put(child,0x24c,Read<Vec>(particle,0x10));
                    if(childFlags&0x1000)Put(child,0x23c,previous);
                    Schedule(child,nullptr,dt,static_cast<char*>(emitter)+0x1f0);
                    Put(emitter,0x220,origin);
                }
                ++i;continue;
            }
        }
        reinterpret_cast<void(__thiscall*)(void*,void*)>(vtable[3])(emitter,particle);
        const auto value=Read<unsigned*>(emitter,0x58)[i];
        appendSlot(static_cast<char*>(emitter)+0x60,&value);
        live=Read<unsigned*>(emitter,0x58);const auto count=Read<unsigned>(emitter,0x54);
        live[i]=live[count-1];Put(emitter,0x54,count-1);
    }
    for(unsigned i=0;i<Read<unsigned>(emitter,0x70);++i)
        reinterpret_cast<SimulateFn>(0x7ae170)(Read<void*>(emitter,0x74+i*4),dt,1);
}
struct Streams {char *position,*normal,*color,*uv;unsigned ps,ns,cs,us,count;};
static_assert(sizeof(Streams)==36);
bool __fastcall ModelDraw(void* emitter,void*,void* particle,const void* relativeTo) {
    const auto desc=Get(emitter);if(!desc)return originalModelDraw(emitter,particle,relativeTo);
    const auto a=wotlkadapt::world::Sample(*desc,Read<float>(particle,0x1c),
        wotlkadapt::world::Life(*desc,BaseLife(emitter,*desc),Seed(particle)),Seed(particle),Read<float>(emitter,0x19c));
    const auto saved=Read<std::array<std::uint8_t,192>>(emitter,0xb0);
    const auto phase=Read<std::uint8_t>(particle,0xc);
    struct Restore {void* e;void* p;std::array<std::uint8_t,192> b;std::uint8_t phase;
        ~Restore(){Put(e,0xb0,b);Put(p,0xc,phase);}} restore{emitter,particle,saved,phase};
    std::array<std::uint8_t,192> neutral{};Put(emitter,0xb0,neutral);
    for(unsigned i=0;i<2;++i){const auto at=0xb0+i*96;Put(emitter,at,0xffffffffu);Put(emitter,at+0x24,1.f);Put(emitter,at+0x50,1.f);}
    Put(particle,0xc,std::uint8_t{0});const bool result=originalModelDraw(emitter,particle,relativeTo);
    if(result)if(auto* model=Read<void*>(particle,0x3c)) {
        auto transform=Read<std::array<float,16>>(model,0xd4);
        const float scales[]={a.scale[0],a.scale[1],(a.scale[0]+a.scale[1])*.5f};
        for(unsigned row=0;row<3;++row)for(unsigned col=0;col<3;++col)transform[row*4+col]*=scales[row];
        Put(model,0xd4,transform);
        const Vec color{std::clamp(std::nearbyint(a.color[0]),0.f,255.f)/255.f,std::clamp(std::nearbyint(a.color[1]),0.f,255.f)/255.f,std::clamp(std::nearbyint(a.color[2]),0.f,255.f)/255.f};
        Put(model,0x1a0,color);Put(model,0x198,std::clamp(std::nearbyint(a.alpha*255.f),0.f,255.f)/255.f);
    }
    return result;
}
template<class Original> bool Quad(void* emitter,void* particle,Streams* streams,Original original,std::span<float> softOutput={}) {
    const auto desc=Get(emitter);if(!desc)return original(emitter,particle,streams);
    const auto age=Read<float>(particle,0x1c);
    auto a=wotlkadapt::world::Sample(*desc,age,wotlkadapt::world::Life(*desc,BaseLife(emitter,*desc),Seed(particle)),Seed(particle),Read<float>(emitter,0x19c));
    const auto saved=Read<std::array<std::uint8_t,192>>(emitter,0xb0);
    const float spin=Read<float>(emitter,0x180);const auto phase=Read<std::uint8_t>(particle,0xc);
    struct Restore {void* e;void* p;std::array<std::uint8_t,192> bytes;float spin;std::uint8_t phase;
        ~Restore(){Put(e,0xb0,bytes);Put(e,0x180,spin);Put(p,0xc,phase);}} restore{emitter,particle,saved,spin,phase};
    std::array<std::uint8_t,192> neutral{};Put(emitter,0xb0,neutral);
    for(unsigned i=0;i<2;++i) {
        const unsigned at=0xb0+i*96;
        Put(emitter,at,0xffffffffu);Put(emitter,at+0x24,1.f);Put(emitter,at+0x38,0xffffffffu);
        Put(emitter,at+0x4c,1.f);Put(emitter,at+0x50,1.f);
    }
    Put(particle,0xc,std::uint8_t{0});Put(emitter,0x180,0.f);
    const auto before=*streams;const bool result=original(emitter,particle,streams);
    const auto count=streams->count-before.count;
    if(count!=4 && count!=8)return result;
    if(!softOutput.empty() && softOutput.size()<count)throw std::runtime_error("Soft particle capture capacity");
    const auto byte=[](float v){return static_cast<unsigned>(std::clamp(std::nearbyint(v),0.f,255.f));};
    const unsigned color=(byte(a.alpha*255)<<24)|(byte(a.color[0])<<16)|(byte(a.color[1])<<8)|byte(a.color[2]);
    constexpr float corners[4][2]={{-1,1},{-1,-1},{1,1},{1,-1}};
    const unsigned nativeFlags=Read<unsigned>(emitter,0x1a0);
    if((nativeFlags&0x8000u) && (reinterpret_cast<std::uintptr_t>(particle)&0x20u))a.angle=-a.angle;
    for(unsigned group=0;group<count;group+=4) {
        Vec vertices[4],center{},u{},v{};
        for(unsigned j=0;j<4;++j){vertices[j]=Read<Vec>(before.position+(group+j)*before.ps,0);for(unsigned k=0;k<3;++k)center[k]+=vertices[j][k]*.25f;}
        const bool head=group==0 && (nativeFlags&4);
        if(head) {
            auto headScale=a.scale;float headAngle=a.angle;
            for(unsigned k=0;k<3;++k){u[k]=(vertices[2][k]-vertices[0][k])*.5f;v[k]=(vertices[0][k]-vertices[1][k])*.5f;}
            if(!softOutput.empty()){
                const auto basis=std::sqrt(std::hypot(u[0],u[1],u[2])*std::hypot(v[0],v[1],v[2]));
                const auto factor=wotlkadapt::particle::SoftParticleScale(a.scale[0],a.scale[1],basis);
                for(unsigned j=0;j<4;++j)softOutput[group+j]=factor;
            }
            if(desc->flags&4u) {
                auto direction=Transform(Read<Vec>(particle,0x10),false);
                for(auto& value:direction)value=-value;
                const float flat=direction[0]*direction[0]+direction[1]*direction[1];
                const float full=flat+direction[2]*direction[2];
                if(flat>0.00000023841858f && full>0.00000023841858f) {
                    const float unit=std::sqrt(u[0]*u[0]+u[1]*u[1]+u[2]*u[2]);
                    const float inverse=1.f/std::sqrt(flat),x=direction[0]*inverse,y=direction[1]*inverse;
                    u={x*unit,y*unit,0};v={-y*unit,x*unit,0};headScale[0]*=std::sqrt(flat/full);headAngle=0;
                }
            }
            const float c=std::cos(headAngle),s=std::sin(headAngle);
            for(unsigned j=0;j<4;++j)for(unsigned k=0;k<3;++k)vertices[j][k]=center[k]+
                (corners[j][0]*headScale[0]*c-corners[j][1]*headScale[1]*s)*u[k]+
                (corners[j][0]*headScale[0]*s+corners[j][1]*headScale[1]*c)*v[k];
        } else {
            // Reproduce 12340's independent X/Y tail width and its slow-motion
            // fallback, rather than stretching the length of an existing quad.
            float unit=0;for(unsigned k=0;k<3;++k)unit+=(vertices[0][k]-vertices[1][k])*(vertices[0][k]-vertices[1][k]);unit=std::sqrt(unit)*.5f;
            if(!softOutput.empty()){
                const auto factor=wotlkadapt::particle::SoftParticleScale(a.scale[0],a.scale[1],unit);
                for(unsigned j=0;j<4;++j)softOutput[group+j]=factor;
            }
            const auto origin=Transform(Read<Vec>(particle,0),true);auto delta=Transform(Read<Vec>(particle,0x10),false);
            const float length=(nativeFlags&0x10000u)?std::min(age,Read<float>(emitter,0xa8)):Read<float>(emitter,0xa8);
            for(auto& value:delta)value*=-length;
            const float flat=delta[0]*delta[0]+delta[1]*delta[1];
            if(flat<.00077160494f)for(unsigned j=0;j<4;++j)vertices[j]={origin[0]+corners[j][0]*a.scale[0]*unit,origin[1]+corners[j][1]*a.scale[1]*unit,origin[2]};
            else {
                const float inverse=unit/std::sqrt(flat),px=delta[0]*a.scale[0]*inverse,py=delta[1]*a.scale[1]*inverse;
                vertices[0]={origin[0]-py,origin[1]+px,origin[2]};vertices[1]={origin[0]+py,origin[1]-px,origin[2]};
                vertices[2]={origin[0]+delta[0]-py,origin[1]+delta[1]+px,origin[2]+delta[2]};
                vertices[3]={origin[0]+delta[0]+py,origin[1]+delta[1]-px,origin[2]+delta[2]};
            }
        }
        const auto cell=head?a.head:a.tail;const float du=1.f/desc->cols,dv=1.f/desc->rows;
        const float x=static_cast<float>(cell%desc->cols)*du,y=static_cast<float>(cell/desc->cols)*dv;
        for(unsigned j=0;j<4;++j) {
            Put(before.position+(group+j)*before.ps,0,vertices[j]);Put(before.color+(group+j)*before.cs,0,color);
            const std::array<float,2> uv{x+(j>=2?du:0),y+(j%2?dv:0)};Put(before.uv+(group+j)*before.us,0,uv);
        }
    }
    return result;
}
const char* Install() {
    static bool installed=false;if(installed)return nullptr;
    const unsigned char spawn[]={0x55,0x8b,0xec,0x51,0x56,0x8b,0xf1};
    const unsigned char schedule[]={0x55,0x8b,0xec,0x83,0xec,0x3c};
    const unsigned char simulate[]={0x55,0x8b,0xec,0xd9,0xee,0x83,0xec,0x1c};
    const unsigned char modelDraw[]={0x55,0x8b,0xec,0xd9,0xe8,0x83,0xec,0x7c};
    const unsigned char snap[]={0x55,0x8b,0xec,0xa1,0x0c,0xa4,0xe2,0x00};
    if(!IsExpected8606Image() || std::memcmp(reinterpret_cast<void*>(0x7afbd0),spawn,sizeof(spawn)) ||
        std::memcmp(reinterpret_cast<void*>(0x7afd00),schedule,sizeof(schedule)) ||
        std::memcmp(reinterpret_cast<void*>(0x7aff90),simulate,sizeof(simulate)) ||
        std::memcmp(reinterpret_cast<void*>(0x7add30),modelDraw,sizeof(modelDraw)) ||
        std::memcmp(reinterpret_cast<void*>(0x7ad4f0),snap,sizeof(snap)))return "WORLD_PARTICLE_8606_SIGNATURE_MISMATCH";
    void* targets[]={reinterpret_cast<void*>(0x7afbd0),reinterpret_cast<void*>(0x7afd00),reinterpret_cast<void*>(0x7aff90),reinterpret_cast<void*>(0x7add30),reinterpret_cast<void*>(0x7ad4f0)};
    void* detours[]={reinterpret_cast<void*>(&Spawn),reinterpret_cast<void*>(&Schedule),reinterpret_cast<void*>(&Simulate),reinterpret_cast<void*>(&ModelDraw),reinterpret_cast<void*>(&Snap)};
    void** originals[]={reinterpret_cast<void**>(&originalSpawn),reinterpret_cast<void**>(&originalSchedule),reinterpret_cast<void**>(&originalSimulate),reinterpret_cast<void**>(&originalModelDraw),reinterpret_cast<void**>(&originalSnap)};
    const auto init=MH_Initialize();if(init!=MH_OK && init!=MH_ERROR_ALREADY_INITIALIZED)return "WORLD_PARTICLE_HOOK_INIT_FAILED";
    unsigned created=0;for(;created<5;++created)if(MH_CreateHook(targets[created],detours[created],originals[created])!=MH_OK)break;
    if(created!=5){for(unsigned i=0;i<created;++i)MH_RemoveHook(targets[i]);return "WORLD_PARTICLE_HOOK_CREATE_FAILED";}
    for(auto* target:targets)if(MH_EnableHook(target)!=MH_OK){for(auto* t:targets){MH_DisableHook(t);MH_RemoveHook(t);}return "WORLD_PARTICLE_HOOK_ENABLE_FAILED";}
    installed=true;return nullptr;
}
}
