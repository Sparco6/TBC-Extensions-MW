// Adapted TBC8606 loader; see CREDITS.md and LICENSE.
#include <Windows.h>
#include <cstring>
#include <cstdint>
#include <algorithm>
#include <stdexcept>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <vector>
namespace fs=std::filesystem;
struct P{const char*n;size_t o;std::vector<unsigned char>a,b;};
static const std::vector<P> ps={
{"loader_entry",0x244A17,{0xB9,0xCC,0x51,0xD7,0},{0xE9,0x65,0x88,0x0C,0}},
{"loader_cave_1",0x30D281,std::vector<unsigned char>(10,0xCC),{0x68,0,0xD3,0x88,0,0xE9,0xF6,0x3A,0,0}},
{"loader_cave_2",0x310D81,std::vector<unsigned char>(11,0xCC),{0xFF,0x15,0x74,0xA1,0x88,0,0xE9,0x55,4,0,0}},
{"loader_cave_3",0x3111E1,std::vector<unsigned char>(10,0xCC),{0xB9,0xCC,0x51,0xD7,0,0xE9,0x31,0x38,0xF3,0xFF}},
{"dll_name",0x48B900,{0x70,0x6C,0x61,0x79,0x65,0x72,0x20,0x68,0x69,0x64,0x64,0x65,0x6E,0,0,0,0x70,0x6C},{0x54,0x42,0x43,0x45,0x78,0x74,0x65,0x6E,0x73,0x69,0x6F,0x6E,0x73,0x2E,0x64,0x6C,0x6C,0}},
{"visible_ref",0x5DD0,{0xB8,0x10,0xD3,0x88,0},{0xB8,0x31,0x1F,0x71,0}},
{"hidden_ref",0x5DD7,{0xB8,0,0xD3,0x88,0},{0xB8,1,0x1E,0x71,0}},
{"hidden_copy",0x311201,std::vector<unsigned char>(14,0xCC),{0x70,0x6C,0x61,0x79,0x65,0x72,0x20,0x68,0x69,0x64,0x64,0x65,0x6E,0}},
{"visible_copy",0x311331,std::vector<unsigned char>(15,0xCC),{0x70,0x6C,0x61,0x79,0x65,0x72,0x20,0x76,0x69,0x73,0x69,0x62,0x6C,0x65,0}}
};
static std::vector<unsigned char> read(const fs::path& path) {
    const auto size=fs::file_size(path);
    if(size<64 || size>64u*1024u*1024u)throw std::runtime_error("Executable size outside bounds");
    std::ifstream input(path,std::ios::binary);std::vector<unsigned char> bytes(static_cast<size_t>(size));
    if(!input.read(reinterpret_cast<char*>(bytes.data()),static_cast<std::streamsize>(bytes.size())))throw std::runtime_error("Executable read failed");
    return bytes;
}
static std::string st(const std::vector<unsigned char>&d,const P&p){if(p.o+p.a.size()>d.size())return"UNKNOWN";std::vector<unsigned char>x(d.begin()+p.o,d.begin()+p.o+p.a.size());return x==p.a?"NOT_APPLIED":x==p.b?"ALREADY_APPLIED":"CONFLICT";}
static std::string hexbytes(const std::vector<unsigned char>&v){std::ostringstream s;s<<std::hex<<std::setfill('0');for(auto b:v)s<<std::setw(2)<<(unsigned)b;return s.str();}
static std::string jsonstr(std::string v){std::string r;for(char c:v){if(c=='\\'||c=='\"')r+='\\';r+=c;}return r;}
static bool build(const fs::path&p){DWORD z=0,n=GetFileVersionInfoSizeW(p.c_str(),&z);std::vector<unsigned char>b(n);VS_FIXEDFILEINFO*i=0;UINT l=0;return n&&GetFileVersionInfoW(p.c_str(),0,n,b.data())&&VerQueryValueW(b.data(),L"\\",(void**)&i,&l)&&HIWORD(i->dwFileVersionMS)==2&&LOWORD(i->dwFileVersionMS)==4&&HIWORD(i->dwFileVersionLS)==3&&LOWORD(i->dwFileVersionLS)==8606;}
static bool x86(const std::vector<unsigned char>& bytes) {
    if(bytes.size()<sizeof(IMAGE_DOS_HEADER))return false;
    IMAGE_DOS_HEADER dos{};std::memcpy(&dos,bytes.data(),sizeof(dos));
    if(dos.e_magic!=IMAGE_DOS_SIGNATURE || dos.e_lfanew<static_cast<LONG>(sizeof(dos)))return false;
    const auto offset=static_cast<size_t>(dos.e_lfanew);
    if(offset>bytes.size() || sizeof(IMAGE_NT_HEADERS32)>bytes.size()-offset)return false;
    IMAGE_NT_HEADERS32 pe{};std::memcpy(&pe,bytes.data()+offset,sizeof(pe));
    return pe.Signature==IMAGE_NT_SIGNATURE && pe.FileHeader.Machine==IMAGE_FILE_MACHINE_I386 &&
        pe.FileHeader.SizeOfOptionalHeader>=sizeof(IMAGE_OPTIONAL_HEADER32) && pe.OptionalHeader.Magic==IMAGE_NT_OPTIONAL_HDR32_MAGIC &&
        pe.FileHeader.TimeDateStamp==1215715495u && pe.OptionalHeader.SizeOfImage==0xAC8000u;
}
static void report(const fs::path&p,const std::vector<unsigned char>&d,bool b,bool x){std::ofstream j("patch_report.json"),t("patch_report.txt");j<<"{\n\"file\":\""<<jsonstr(p.string())<<"\",\"build_8606\":"<<(b?"true":"false")<<",\"x86\":"<<(x?"true":"false")<<",\"supported_states\":[\"NOT_APPLIED\",\"ALREADY_APPLIED\",\"COMPATIBLE\",\"CONFLICT\",\"UNKNOWN\"],\"patches\":[\n";t<<"Target: "<<p<<"\nBuild 8606: "<<b<<"\nPE x86: "<<x<<"\n";for(size_t i=0;i<ps.size();i++){auto s=st(d,ps[i]);j<<"{\"name\":\""<<ps[i].n<<"\",\"purpose\":\"Load TBCExtensions.dll without replacing other custom patches\",\"file_offset\":\"0x"<<std::hex<<ps[i].o<<"\",\"expected_bytes\":\""<<hexbytes(ps[i].a)<<"\",\"replacement_bytes\":\""<<hexbytes(ps[i].b)<<"\",\"rollback_bytes\":\""<<hexbytes(ps[i].a)<<"\",\"state\":\""<<s<<"\",\"confidence\":\"HIGH\",\"source\":\"legacy TBC loader; byte-checked against build 8606\"}"<<(i+1<ps.size()?",":"")<<"\n";t<<ps[i].n<<": "<<s<<"\n  expected/rollback: "<<hexbytes(ps[i].a)<<"\n  replacement:      "<<hexbytes(ps[i].b)<<"\n";}j<<"]}\n";}
static std::string stamp(){auto q=std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());tm m{};localtime_s(&m,&q);std::ostringstream s;s<<std::put_time(&m,"%Y%m%d_%H%M%S");return s.str();}
static void replace(const fs::path& target,const std::vector<unsigned char>& bytes) {
    const auto temporary=fs::path(target.wstring()+L".mwpatch.tmp");
    const auto backup=fs::path(target.string()+".backup_"+stamp());
    if(fs::exists(temporary)||fs::exists(backup))throw std::runtime_error("Temporary/backup path already exists; refusing overwrite");
    {
        std::ofstream output(temporary,std::ios::binary|std::ios::trunc);
        output.write(reinterpret_cast<const char*>(bytes.data()),static_cast<std::streamsize>(bytes.size()));output.close();
        if(!output){fs::remove(temporary);throw std::runtime_error("Temporary output write failed; original not replaced");}
    }
    if(read(temporary)!=bytes){fs::remove(temporary);throw std::runtime_error("Temporary output verification failed");}
    if(!ReplaceFileW(target.c_str(),temporary.c_str(),backup.c_str(),0,nullptr,nullptr)){
        const auto error=GetLastError();if(fs::exists(temporary))fs::remove(temporary);
        throw std::runtime_error("Atomic executable replacement failed, Windows error "+std::to_string(error));
    }
    if(read(target)!=bytes)throw std::runtime_error("Post-write verification failed; restore the recorded backup");
    std::cout<<"Backup: "<<backup<<"\n";
}
int main(int argc,char** argv){try{
    if(argc<3){std::cerr<<"Patcher --analyze|--apply Wow.exe | --restore backup target\n";return 2;}
    const std::string mode=argv[1];const fs::path target=argv[2];
    if(mode=="--restore"){
        if(argc!=4)throw std::runtime_error("Restore requires explicit backup and target paths");
        const fs::path destination=argv[3];
        if(fs::equivalent(target,destination))throw std::runtime_error("Backup and target must differ");
        const auto original=read(target);if(!build(target)||!x86(original))throw std::runtime_error("Backup is not the supported build8606 image");
        replace(destination,original);std::cout<<"Backup restored\n";return 0;
    }
    if(argc!=3 || (mode!="--analyze"&&mode!="--apply"))throw std::runtime_error("Unknown arguments");
    auto bytes=read(target);const bool version=build(target),pe=x86(bytes);report(target,bytes,version,pe);
    unsigned pending=0,applied=0,bad=0;
    for(const auto& patch:ps){if(patch.a.size()!=patch.b.size())throw std::runtime_error("Invalid compiled patch table");const auto state=st(bytes,patch);pending+=state=="NOT_APPLIED";applied+=state=="ALREADY_APPLIED";bad+=state=="CONFLICT"||state=="UNKNOWN";}
    std::cout<<"Build8606: "<<version<<"; PE8606/x86: "<<pe<<"; pending: "<<pending<<"; applied: "<<applied<<"; conflicts/unknown: "<<bad<<"\n";
    if(!version||!pe||bad){std::cerr<<"Unsupported/conflicting executable; no changes made\n";return 1;}
    if(mode=="--analyze"){std::cout<<"Read-only analysis complete\n";return 0;}
    if(!pending){std::cout<<"Loader already applied; nothing changed\n";return 0;}
    for(const auto& patch:ps)if(st(bytes,patch)=="NOT_APPLIED")std::copy(patch.b.begin(),patch.b.end(),bytes.begin()+patch.o);
    replace(target,bytes);report(target,bytes,true,true);std::cout<<"Loader applied\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
