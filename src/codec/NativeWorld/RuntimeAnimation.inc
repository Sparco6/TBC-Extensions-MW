namespace WorldAnimationRuntime {
using wotlkadapt::particle::Read;
using Range=wotlkadapt::world::TrackRange;
using AdvanceFn=void(__thiscall*)(void*,unsigned,unsigned,const void*,unsigned*,unsigned*,float*);
AdvanceFn originalAdvance=nullptr;
void __fastcall Advance(void* context,void*,unsigned time,unsigned sequence,const void* track,unsigned* index,unsigned* next,float* factor) {
    const unsigned count=Read<unsigned>(track,4);
    const auto* ranges=Read<const Range*>(track,8);
    if(count<2 || count>4097 || !ranges ||
       ranges[count-1].first!=wotlkadapt::world::TrackGuardFirst || ranges[count-1].last!=wotlkadapt::world::TrackGuardLast) {
        originalAdvance(context,time,sequence,track,index,next,factor);return;
    }
    const auto timestamps=Read<unsigned>(track,0xc);
    const auto* values=Read<const unsigned*>(track,0x10);
    const auto global=Read<std::uint16_t>(track,2);
    if(global!=0xffff) {
        sequence=0;
        const auto* globalTimes=Read<const unsigned*>(context,0x84);
        if(globalTimes)time=globalTimes[global];
    }
    if(sequence>=count-1 || !values || !timestamps || timestamps>32u*1024u*1024u) {
        *index=*next=0;*factor=0;
        static volatile LONG budget=8;if(InterlockedDecrement(&budget)>=0)
            Record("WORLD_ANIMATION_INVALID_RUNTIME_TRACK",InterlockedIncrement(&serial),"invalid marked sequence/range",0,0);
        return;
    }
    try {
        const auto sample=wotlkadapt::world::SampleTrack({values,timestamps},ranges[sequence],time,*index);
        *index=sample.index;*next=sample.next;*factor=sample.factor;
    } catch (...) {
        *index=*next=0;*factor=0;
        static volatile LONG budget=8;if(InterlockedDecrement(&budget)>=0)
            Record("WORLD_ANIMATION_INVALID_RUNTIME_RANGE",InterlockedIncrement(&serial),"marked track range outside timestamp buffer",0,0);
    }
}
const char* Ensure() {
    static std::mutex mutex;const std::lock_guard<std::mutex> lock(mutex);
    static bool installed=false;if(installed)return nullptr;
    const unsigned char prefix[]={0x55,0x8b,0xec,0x8b,0x45,0x10,0x83,0x78,0x04,0x00};
    if(!IsExpected8606Image() || std::memcmp(reinterpret_cast<void*>(0x713140),prefix,sizeof(prefix)))return "WORLD_ANIMATION_8606_SIGNATURE_MISMATCH";
    const auto status=MH_Initialize();if(status!=MH_OK && status!=MH_ERROR_ALREADY_INITIALIZED)return "WORLD_ANIMATION_INIT_FAILED";
    const auto target=reinterpret_cast<void*>(0x713140);
    if(MH_CreateHook(target,reinterpret_cast<void*>(&Advance),reinterpret_cast<void**>(&originalAdvance))!=MH_OK)return "WORLD_ANIMATION_CREATE_FAILED";
    if(MH_EnableHook(target)!=MH_OK){MH_RemoveHook(target);return "WORLD_ANIMATION_ENABLE_FAILED";}
    installed=true;return nullptr;
}
}
