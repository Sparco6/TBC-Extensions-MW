// Standalone WotLK item adapter, extracted from the maintained MasterWoW path.
#include "Runtime.hpp"
namespace Renderer {
volatile LONG serial=0;
void Log(const char* phase,const char* detail) noexcept {
    static volatile LONG budget=128;
    if(InterlockedDecrement(&budget)<0)return;
    const DWORD saved=GetLastError();char text[1024]{};
    std::snprintf(text,sizeof(text),"[TBC-Wrath] %s: %.850s\n",phase,detail?detail:"");
    OutputDebugStringA(text);SetLastError(saved);
}
void Record(const char* phase,LONG,const char* detail,int,uintptr_t){Log(phase,detail);}
bool IsExpected8606Image() noexcept {
    const auto* base=reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    if(reinterpret_cast<uintptr_t>(base)!=0x400000)return false;
    const auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if(dos->e_magic!=IMAGE_DOS_SIGNATURE || dos->e_lfanew<64 || dos->e_lfanew>4096)return false;
    const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS32*>(base+dos->e_lfanew);
    return nt->Signature==IMAGE_NT_SIGNATURE && nt->FileHeader.Machine==IMAGE_FILE_MACHINE_I386 &&
        nt->FileHeader.TimeDateStamp==1215715495u && nt->OptionalHeader.SizeOfImage==0xAC8000u;
}
bool CopyAssetPath(const char* source,char (&path)[260],bool requireExtension=true) {
    if(!source)return false;
    __try {
        for(size_t i=0;i<sizeof(path);++i){const auto c=source[i];path[i]=c;
            if(!c){if(!requireExtension)return i!=0;const char* dot=std::strrchr(path,'.');return dot&&!_stricmp(dot,".m2");}
            if(static_cast<unsigned char>(c)<32)return false;
        }
    }__except(EXCEPTION_EXECUTE_HANDLER){return false;}
    return false;
}
#include "TextureRuntime.inc"
#include "codec/NativeWorld/RuntimeParticles.inc"
#include "codec/NativeWorld/RuntimeAnimation.inc"
namespace WorldMaterialRuntime {
using wotlkadapt::particle::Read;
thread_local unsigned activeMode=0;
unsigned Mode(void* state) {
    const auto* header=Read<const void*>(state,0x48);
    const auto* draw=Read<const void*>(state,0x32f0);
    const auto* batch=draw?Read<const void*>(draw,0x28):nullptr;
    if(!header||!batch||!(Read<unsigned>(header,0x10)&8u))return 0;
    const auto stages=Read<unsigned short>(batch,0xe);
    if(stages!=2)return 0;
    const auto count=Read<unsigned>(header,0x144);
    const auto* words=Read<const unsigned short*>(header,0x148);
    const unsigned index=Read<unsigned short>(batch,2);
    if(!words||count>65536||index+3>=count||words[index+2]!=wotlkadapt::world::MaterialMarker)return 0;
    const unsigned mode=words[index+3];
    return mode>=6&&mode<=10&&words[index]<=1&&(mode<=8||words[index]==0)?mode:0;
}
using StandardFn=void(__thiscall*)(void*);
using InstancedFn=void(__thiscall*)(void*,const void*,const unsigned*);
StandardFn originalStandard=nullptr;InstancedFn originalInstanced=nullptr;
struct Scope{unsigned prior;explicit Scope(void* state):prior(activeMode){activeMode=Mode(state);}~Scope(){activeMode=prior;}};
void __fastcall Standard(void* state,void*){Scope scope(state);originalStandard(state);}
void __fastcall Instanced(void* state,void*,const void* batches,const unsigned* sorted){Scope scope(state);originalInstanced(state,batches,sorted);}
struct Program{IDirect3DPixelShader9* source=nullptr;IDirect3DPixelShader9* patched=nullptr;unsigned mode=0;
    ~Program(){if(patched)patched->Release();if(source)source->Release();}};
std::mutex programMutex;std::list<std::shared_ptr<Program>> programs;IDirect3DDevice9* cacheDevice=nullptr;
std::shared_ptr<Program> ProgramFor(IDirect3DDevice9* device,IDirect3DPixelShader9* source,unsigned mode){
    const std::lock_guard lock(programMutex);
    if(cacheDevice!=device){programs.clear();cacheDevice=device;}
    for(auto at=programs.begin();at!=programs.end();++at)if((*at)->source==source&&(*at)->mode==mode){auto value=*at;programs.splice(programs.end(),programs,at);return value;}
    UINT bytes=0;if(FAILED(source->GetFunction(nullptr,&bytes))||bytes<8||bytes>65536||bytes%4)throw std::runtime_error("Invalid native pixel program");
    std::vector<DWORD> code(bytes/4);if(FAILED(source->GetFunction(code.data(),&bytes)))throw std::runtime_error("Cannot read native pixel program");
    const auto patched=wotlkadapt::world::AlphaShader({reinterpret_cast<const std::uint32_t*>(code.data()),code.size()},mode);
    auto result=std::make_shared<Program>();result->mode=mode;
    if(FAILED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(patched.data()),&result->patched)))throw std::runtime_error("Cannot create WotLK pixel program");
    source->AddRef();result->source=source;if(programs.size()>=64)programs.pop_front();programs.push_back(result);return result;
}
using DipFn=HRESULT(__stdcall*)(IDirect3DDevice9*,D3DPRIMITIVETYPE,INT,UINT,UINT,UINT,UINT);
DipFn originalDip=nullptr;
HRESULT __stdcall Dip(IDirect3DDevice9* device,D3DPRIMITIVETYPE kind,INT base,UINT min,UINT vertices,UINT start,UINT count){
    const auto draw=[&]{return originalDip(device,kind,base,min,vertices,start,count);};
    if(!activeMode)return draw();
    IDirect3DPixelShader9* source=nullptr;if(FAILED(device->GetPixelShader(&source))||!source)return D3DERR_INVALIDCALL;
    struct Restore{IDirect3DDevice9* device;IDirect3DPixelShader9* shader;bool pending=false;
        HRESULT Now(){if(!pending)return S_OK;auto hr=device->SetPixelShader(shader);if(SUCCEEDED(hr))pending=false;return hr;}
        ~Restore(){Now();shader->Release();}}restore{device,source};
    try{const auto program=ProgramFor(device,source,activeMode);restore.pending=true;
        if(FAILED(device->SetPixelShader(program->patched)))return D3DERR_INVALIDCALL;
        const auto hr=draw();return FAILED(restore.Now())?D3DERR_INVALIDCALL:hr;
    }catch(const std::exception& e){Log("MATERIAL_REJECTED",e.what());return D3DERR_INVALIDCALL;}
}
using QuadFn=bool(__thiscall*)(void*,void*,WorldParticleRuntime::Streams*);QuadFn originalQuad=nullptr;
bool __fastcall Quad(void* emitter,void*,void* particle,WorldParticleRuntime::Streams* streams){
    return WorldParticleRuntime::Quad(emitter,particle,streams,[](void* e,void* p,WorldParticleRuntime::Streams* s){return originalQuad(e,p,s);});
}
const char* Ensure(){
    static std::mutex mutex;const std::lock_guard lock(mutex);static bool ready=false;if(ready)return nullptr;
    auto* gx=*reinterpret_cast<void**>(0xd2a15c);if(!gx)return "D3D9_NOT_READY";
    auto* device=Read<IDirect3DDevice9*>(gx,0x3864);if(!device)return "D3D9_NOT_READY";
    D3DCAPS9 caps{};if(FAILED(device->GetDeviceCaps(&caps))||caps.PixelShaderVersion<D3DPS_VERSION(2,0))return "D3D9_PS2_REQUIRED";
    if(!NativeLuaTools::Match(0x70fb30,"\x55\x8b\xec\x83\xec\x18\x53\x56\x8b\xf1",10)||
       !NativeLuaTools::Match(0x710370,"\x55\x8b\xec\x83\xec\x30\x53\x56\x8b\xf1",10)||
       !NativeLuaTools::Match(0x7aea40,"\x55\x8b\xec\xd9\xe8\x81\xec\x98",8))return "DRAW_SIGNATURE_MISMATCH";
    void* targets[]={reinterpret_cast<void*>(0x70fb30),reinterpret_cast<void*>(0x710370),reinterpret_cast<void*>(0x7aea40),(*reinterpret_cast<void***>(device))[82]};
    void* detours[]={reinterpret_cast<void*>(&Standard),reinterpret_cast<void*>(&Instanced),reinterpret_cast<void*>(&Quad),reinterpret_cast<void*>(&Dip)};
    void** originals[]={reinterpret_cast<void**>(&originalStandard),reinterpret_cast<void**>(&originalInstanced),reinterpret_cast<void**>(&originalQuad),reinterpret_cast<void**>(&originalDip)};
    unsigned created=0;for(;created<4;++created)if(MH_CreateHook(targets[created],detours[created],originals[created])!=MH_OK)break;
    if(created!=4){while(created)MH_RemoveHook(targets[--created]);return "DRAW_HOOK_CREATE_FAILED";}
    for(auto target:targets)if(MH_QueueEnableHook(target)!=MH_OK){for(auto t:targets)MH_RemoveHook(t);return "DRAW_HOOK_QUEUE_FAILED";}
    if(MH_ApplyQueued()!=MH_OK){for(auto t:targets){MH_DisableHook(t);MH_RemoveHook(t);}return "DRAW_HOOK_ENABLE_FAILED";}
    ready=true;return nullptr;
}
}
// Rendering-only ribbon sort helper; no belt/handedness feature is included.
void RibbonLog(const char* phase,void*,int,const char* detail){Log(phase,detail);}
#include "RibbonRuntime.inc"
using Finalize=int(__thiscall*)(void*);Finalize originalFinalize=nullptr;
using Destroy=void(__thiscall*)(void*);Destroy originalDestroy=nullptr;
void __fastcall DestroyResource(void* resource,void*){
    const DWORD incoming=GetLastError();
    wotlkadapt::ribbon8606::registry.Bind(resource,nullptr,0,{});
    SetLastError(incoming);originalDestroy(resource);
}

using Open=int(__stdcall*)(void*,const char*,uint32_t,HANDLE*);
using Size=uint32_t(__stdcall*)(HANDLE,uint32_t*);using Close=void(__stdcall*)(HANDLE);
using Allocate=uint8_t*(__cdecl*)(uint32_t,const char*,int);using Release=void(__cdecl*)(void*);
constexpr uintptr_t OpenClientFile=0x657590,GetClientFileSize=0x654080,CloseClientFile=0x655290;
constexpr uintptr_t AllocateModelBytes=0x720ed0,ReleaseModelBytes=0x720f10;
std::string Member(const char* path){
    std::string name(path?path:"");std::replace(name.begin(),name.end(),'/','\\');
    if(name.size()>1&&name[1]==':'){
        char exe[MAX_PATH]{};auto n=GetModuleFileNameA(nullptr,exe,MAX_PATH);if(!n||n>=MAX_PATH)return {};
        auto slash=std::strrchr(exe,'\\');const auto prefix=slash?slash-exe+1:0;
        if(!prefix||_strnicmp(name.c_str(),exe,prefix))return {};name.erase(0,prefix);
    }
    for(auto& c:name)if(c>='A'&&c<='Z')c=char(c+32);
    if(!name.starts_with("item\\objectcomponents\\")||!name.ends_with(".m2")||name.find("..")!=name.npos)return {};
    return name;
}
std::vector<uint8_t> ReadMember(const std::string& name,unsigned minimum){
    HANDLE file=nullptr;if(!reinterpret_cast<Open>(OpenClientFile)(nullptr,name.c_str(),3,&file)||!file){if(file)reinterpret_cast<Close>(CloseClientFile)(file);throw std::runtime_error("Missing companion: "+name);}
    struct Guard{HANDLE file;~Guard(){reinterpret_cast<Close>(CloseClientFile)(file);}}guard{file};
    const auto size=reinterpret_cast<Size>(GetClientFileSize)(file,nullptr);
    if(size<minimum||size>128u*1024u*1024u)throw std::runtime_error("Companion size outside bounds");
    std::vector<uint8_t> bytes(size);uint32_t got=0;
    if(!reinterpret_cast<ReadTexture>(TextureRead)(file,bytes.data(),size,reinterpret_cast<uintptr_t>(&got),0,0)||got!=size)throw std::runtime_error("Incomplete companion read");
    return bytes;
}
bool Adapt(void* resource,const std::string& member){
    using namespace wotlkadapt;
    auto* fields=static_cast<uint32_t*>(resource);auto* original=reinterpret_cast<uint8_t*>(fields[0x134/4]);
    const Bytes source(original,fields[0x138/4]);const auto model=ReadModel(source,128u*1024u*1024u);
    const auto stem=member.substr(0,member.size()-3);std::vector<std::vector<uint8_t>> buffers;
    for(unsigned i=0;i<model.profiles;++i)buffers.push_back(ReadMember(stem+"0"+std::to_string(i)+".skin",48));
    std::vector<Bytes> skins;for(const auto& b:buffers)skins.emplace_back(b);
    if(auto error=WorldMaterialRuntime::Ensure())throw std::runtime_error(error);
    if(auto error=WorldAnimationRuntime::Ensure())throw std::runtime_error(error);
    if(world::Word(source,0x128)){static std::mutex mutex;const std::lock_guard lock(mutex);if(auto error=WorldParticleRuntime::Install())throw std::runtime_error(error);}
    AnimatedModelReport report;std::vector<WorldParticleRuntime::PendingParticle> particles;std::vector<ribbon8606::Priority> priorities;
    const auto fingerprint=particle::Fingerprint(source);
    auto output=EncodeNativeItem(source,skins,[&](unsigned id,unsigned variant){char suffix[32]{};std::snprintf(suffix,sizeof(suffix),"%04u-%02u.anim",id,variant);return ReadMember(stem+suffix,1);},&report,
      [&](unsigned index,world::Particle desc){particles.emplace_back(member+":"+std::to_string(fingerprint)+":"+std::to_string(index),std::move(desc));return static_cast<unsigned>(particles.size());},
      [&](unsigned index,int plane,unsigned metadata){if(metadata)throw std::runtime_error("Modern ribbon metadata is excluded");if(plane){if(auto error=RibbonPriorityNative::Ensure())throw std::runtime_error(error);priorities.push_back({index,plane});}});
    if(report.invalidEventGroups||report.invalidEventMarkers||report.invalidCameraGroups||report.invalidValueGroups)throw std::runtime_error("Lossy source track repair rejected");
    ribbon8606::Append(output,priorities);std::vector<size_t> slots;
    if(!particles.empty())slots=WorldParticleRuntime::StagedModelSlots(output,particles.size());
    auto* native=reinterpret_cast<Allocate>(AllocateModelBytes)(static_cast<uint32_t>(output.size()),"Wrath item",0);
    if(!native)throw std::runtime_error("Client model allocation failed");std::memcpy(native,output.data(),output.size());
    try{
        if(!ribbon8606::registry.Bind(resource,native,output.size(),priorities))throw std::runtime_error("Ribbon resource registration failed");
        const auto ids=WorldParticleRuntime::RegisterBatch(particles);
        for(size_t i=0;i<ids.size();++i){const float id=static_cast<float>(ids[i]);std::memcpy(native+slots[i],&id,sizeof(id));}
    }catch(...){ribbon8606::registry.Bind(resource,nullptr,0,{});reinterpret_cast<Release>(ReleaseModelBytes)(native);throw;}
    fields[0x134/4]=reinterpret_cast<uintptr_t>(native);fields[0x138/4]=static_cast<uint32_t>(output.size());
    reinterpret_cast<Release>(ReleaseModelBytes)(original);return true;
}
int __fastcall FinalizeModel(void* resource,void*){
    const DWORD incoming=GetLastError();auto* fields=static_cast<uint32_t*>(resource);
    if(fields&&!(fields[2]&1)&&!fields[3]&&fields[0x134/4]&&fields[0x138/4]>=8){
        const auto* raw=reinterpret_cast<const uint32_t*>(fields[0x134/4]);
        if(raw[0]==0x3032444du&&raw[1]==264){
            char path[260]{};
            try{if(!CopyAssetPath(static_cast<const char*>(resource)+0x20,path))throw std::runtime_error("Unreadable model path");
                const auto member=Member(path);if(member.empty())throw std::runtime_error("Only WotLK item objectcomponents are supported");
                Adapt(resource,member);
            }catch(const std::exception& e){Log("MODEL_REJECTED",e.what());SetLastError(incoming);return 0;}
            catch(...){Log("MODEL_REJECTED","Unexpected adapter failure");SetLastError(incoming);return 0;}
        }else if(raw[0]==0x3132444du||(raw[0]==0x3032444du&&raw[1]>264)){
            Log("MODEL_REJECTED","Retail/Cata is not included in this package");SetLastError(incoming);return 0;
        }
    }
    SetLastError(incoming);return originalFinalize(resource);
}
bool Initialize() noexcept {
    if(!IsExpected8606Image())return false;
    if(MH_Initialize()!=MH_OK)return false;
    const auto fail=[](const char* why){Log("INSTALL_FAILED",why);MH_DisableHook(MH_ALL_HOOKS);MH_Uninitialize();return false;};
    if(!NativeLuaTools::Match(0x7204e0,"\x56\x8b\xf1\x83\x7e\x04\x00\x74\x3c",9)||
       !NativeLuaTools::Match(0x720b90,"\x56\x8b\xf1\xf6\x46\x08\x01\x0f\x85\x90\x00\x00\x00",13)||
       !NativeLuaTools::Match(AllocateModelBytes,"\x55\x8b\xec\x8b\x45\x10\x8b\x4d\x0c",9)||
       !NativeLuaTools::Match(ReleaseModelBytes,"\x55\x8b\xec\x8b\x45\x08\x85\xc0",8)||
       !NativeLuaTools::Match(OpenClientFile,"\x6a\xff\x68\xee\x56\x87\x00",7)||
       !NativeLuaTools::Match(GetClientFileSize,"\x8b\x44\x24\x04\x8b\x08",6)||
       !NativeLuaTools::Match(CloseClientFile,"\x56\x8b\x74\x24\x08",5))return fail("MODEL_SIGNATURE_MISMATCH");
    if(auto error=EnsureTextureCompatibility())return fail(error);
    auto* target=reinterpret_cast<void*>(0x720b90);
    auto* destroy=reinterpret_cast<void*>(0x7204e0);
    if(MH_CreateHook(target,reinterpret_cast<void*>(&FinalizeModel),reinterpret_cast<void**>(&originalFinalize))!=MH_OK ||
       MH_CreateHook(destroy,reinterpret_cast<void*>(&DestroyResource),reinterpret_cast<void**>(&originalDestroy))!=MH_OK ||
       MH_QueueEnableHook(target)!=MH_OK || MH_QueueEnableHook(destroy)!=MH_OK || MH_ApplyQueued()!=MH_OK)
        return fail("MODEL_LIFECYCLE_HOOK_FAILED");
    return true;
}
}
BOOL WINAPI DllMain(HINSTANCE dll,DWORD reason,LPVOID){
    if(reason==DLL_PROCESS_ATTACH){DisableThreadLibraryCalls(dll);return Renderer::Initialize()?TRUE:FALSE;}
    return TRUE;
}
