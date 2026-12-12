#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>
#include <stdexcept>
namespace wotlkadapt::ribbon8606 {
struct Priority {unsigned emitter;int plane;};
static_assert(sizeof(Priority)==8);
struct Footer {unsigned magic=0x5052574d,version=1;std::uint64_t token{};unsigned count{},size{};};
static_assert(sizeof(Footer)==24);
inline std::atomic<std::uint64_t> nextToken{1};
inline void Append(std::vector<std::uint8_t>& bytes,const std::vector<Priority>& rows){
    if(rows.empty())return;
    Footer footer;footer.token=nextToken.fetch_add(1);footer.count=static_cast<unsigned>(rows.size());footer.size=static_cast<unsigned>(bytes.size()+rows.size()*sizeof(Priority)+sizeof(Footer));
    const auto* entries=reinterpret_cast<const std::uint8_t*>(rows.data());bytes.insert(bytes.end(),entries,entries+rows.size()*sizeof(Priority));
    const auto* p=reinterpret_cast<const std::uint8_t*>(&footer);bytes.insert(bytes.end(),p,p+sizeof(footer));
}
inline bool Copy(void* to,const void* from,std::size_t n){SIZE_T got=0;return from && ReadProcessMemory(GetCurrentProcess(),from,to,n,&got) && got==n;}
template<class T> inline bool Read(const void* p,unsigned at,T& v){return p && Copy(&v,static_cast<const unsigned char*>(p)+at,sizeof(v));}
class Registry {
    struct Model {void* header;Footer footer;std::vector<Priority> rows;};
    std::mutex mutex;std::map<void*,Model> models;std::atomic<bool> active{false};
public:
    bool Bind(void* resource,void* header,unsigned size,const std::vector<Priority>& rows){
        if(rows.empty()){
            const std::lock_guard<std::mutex> lock(mutex);models.erase(resource);active=!models.empty();return true;
        }
        Footer footer;unsigned count=0;
        if(size<0x14c+sizeof(Footer) || !Read(header,size-static_cast<unsigned>(sizeof(Footer)),footer) || footer.magic!=0x5052574d || footer.version!=1 || footer.count!=rows.size() || footer.size!=size || !Read(header,0x134,count))return false;
        for(const auto& row:rows)if(row.emitter>=count || row.plane<-32768 || row.plane>32767)return false;
        if(rows.size()>(size-0x14c-sizeof(Footer))/sizeof(Priority))return false;
        const auto start=size-static_cast<unsigned>(sizeof(Footer)+rows.size()*sizeof(Priority));
        for(unsigned i=0;i<rows.size();++i){Priority stored{};if(!Read(header,start+i*8u,stored) || stored.emitter!=rows[i].emitter || stored.plane!=rows[i].plane)return false;}
        const std::lock_guard<std::mutex> lock(mutex);
        if(models.size()>=4096 && !models.contains(resource))return false;
        models.insert_or_assign(resource,Model{header,footer,rows});active=true;return true;
    }
    bool PatchBatch(void* batch){
        if(!active.load())return false;
        unsigned kind=0,index=0;void* instance=nullptr;void* resource=nullptr;void* header=nullptr;unsigned size=0;
        if(!Read(batch,0,kind) || kind!=3 || !Read(batch,4,instance) || !Read(instance,0x2c,resource))return false;
        const std::lock_guard<std::mutex> lock(mutex);auto found=models.find(resource);if(found==models.end())return false;
        const auto& model=found->second;Footer footer;
        if(!Read(resource,0x134,header) || header!=model.header || !Read(resource,0x138,size) || size!=model.footer.size || !Read(header,size-static_cast<unsigned>(sizeof(Footer)),footer) || std::memcmp(&footer,&model.footer,sizeof(footer)) || !Read(batch,24,index))return false;
        for(const auto& row:model.rows)if(row.emitter==index){SIZE_T written=0;return WriteProcessMemory(GetCurrentProcess(),static_cast<unsigned char*>(batch)+36,&row.plane,sizeof(row.plane),&written) && written==sizeof(row.plane);}
        return false;
    }
    // Called only with authenticated M2 comparison callbacks and native-owned
    // index/batch storage, after all pose jobs have joined and before sorting.
    void BeforeSort(const void* context,const unsigned* indices,unsigned count){
        if(!active.load() || !context || !indices || count>1000000)return;
        unsigned char* batches=nullptr;if(!Read(context,0x34,batches) || !batches)return;
        for(unsigned i=0;i<count;++i){const auto index=indices[i];if(index>=1000000)continue;
            auto* batch=batches+static_cast<std::size_t>(index)*64;unsigned kind=0;std::memcpy(&kind,batch,4);if(kind==3)PatchBatch(batch);
        }
    }
};
inline Registry registry;
}
