namespace RibbonPriorityNative {
using Compare=int(__cdecl*)(unsigned,unsigned,const void*);
using SortFn=void(__cdecl*)(Compare,unsigned*,unsigned,const void*);
SortFn originalSort=nullptr;
void __cdecl Sort(Compare compare,unsigned* indices,unsigned count,const void* context){
    const DWORD error=GetLastError();
    const auto address=reinterpret_cast<std::uintptr_t>(compare);
    if(address==0x70bbd0 || address==0x70c020 || address==0x70c0a0 || address==0x70c260){

        wotlkadapt::ribbon8606::registry.BeforeSort(context,indices,count);
    }
    SetLastError(error);
    originalSort(compare,indices,count,context);
}
const char* Ensure(){
    static std::mutex mutex;const std::lock_guard<std::mutex> lock(mutex);if(originalSort)return nullptr;
    if(!NativeLuaTools::Match(0x720d70,"\x55\x8b\xec\x83\xec\x18\x53\x8b\x5d\x10\x83\xfb\x01",13))return "RIBBON_PRIORITY_SIGNATURE_MISMATCH";
    const auto init=MH_Initialize();if(init!=MH_OK && init!=MH_ERROR_ALREADY_INITIALIZED)return "RIBBON_PRIORITY_INIT_FAILED";
    const auto target=reinterpret_cast<void*>(0x720d70);void* trampoline=nullptr;
    if(MH_CreateHook(target,reinterpret_cast<void*>(&Sort),&trampoline)!=MH_OK)return "RIBBON_PRIORITY_HOOK_CREATE_FAILED";
    originalSort=reinterpret_cast<SortFn>(trampoline);
    if(MH_EnableHook(target)!=MH_OK){MH_RemoveHook(target);originalSort=nullptr;return "RIBBON_PRIORITY_HOOK_ENABLE_FAILED";}
    RibbonLog("RIBBON_PRIORITY_READY",nullptr,0,"8606 M2 sort 00720D70; per-resource signed priority, fingerprint footer");return nullptr;
}
}
