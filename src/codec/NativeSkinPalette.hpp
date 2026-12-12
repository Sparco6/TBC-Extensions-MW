#pragma once
#include "WrathProfile.hpp"
#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <stdexcept>

namespace wotlkadapt::palette {
inline void Need(bool value,const char* why){if(!value)throw std::runtime_error(why);}
inline unsigned Word(Bytes data,std::size_t at,unsigned width=2){
    Need(at<=data.size()&&width<=data.size()-at,"Palette field outside buffer");
    unsigned value=0;for(unsigned i=0;i<width;++i)value|=unsigned(data[at+i])<<(i*8);return value;
}
inline void Put(std::vector<std::uint8_t>& data,std::size_t at,unsigned value,unsigned width=2){
    Need(at<=data.size()&&width<=data.size()-at,"Palette output field outside buffer");
    Need(width==4||value<65536,"Palette word exceeds native range");
    for(unsigned i=0;i<width;++i)data[at+i]=static_cast<std::uint8_t>(value>>(i*8));
}
inline void AppendWord(std::vector<std::uint8_t>& data,unsigned value){
    Need(value<65536,"Palette index exceeds native range");data.push_back(static_cast<std::uint8_t>(value&255));data.push_back(static_cast<std::uint8_t>(value>>8));
}
struct Result {
    std::vector<std::uint8_t> model;std::vector<std::vector<std::uint8_t>> skins;
    // Per output hardware profile, in logical section/batch order (not buffer
    // packing order). Consumers can preserve authored LOD/other provenance.
    std::vector<std::vector<unsigned>> sectionSources,batchSources;
};
struct Part {unsigned section=0;std::vector<unsigned> triangles;std::set<unsigned> bones;};

// Rebuild only assets which have no profile eligible for the native 64-matrix
// GPU path. Original files, global vertices/weights, animations, bounds and
// materials remain untouched. Geometry is partitioned, never reduced.
inline Result Prepare(Bytes source,std::span<const Bytes> skins,bool worldProfile=false){
    const auto model=ReadModel(source,128u*1024u*1024u);
    Need(!skins.empty()&&skins.size()==model.profiles,"Palette source profiles missing");
    std::vector<Profile> profiles;profiles.reserve(skins.size());
    for(auto raw:skins)profiles.push_back(worldProfile?ReadWorldProfile(raw,model):ReadProfile(raw,model));
    if(std::any_of(profiles.begin(),profiles.end(),[](auto const& p){return p.boneLimit<=64;}))return {};
    // Keep the source's highest detail profile for every hardware capacity.
    const auto& p=profiles.front();
    const auto lookupCount=Word(source,0x78,4),lookupAt=Word(source,0x7c,4);
    Need(lookupAt<=source.size()&&lookupCount<65536&&lookupCount*2<=source.size()-lookupAt,"Palette lookup outside model");
    std::vector<std::uint8_t> lookup(source.begin()+lookupAt,source.begin()+lookupAt+lookupCount*2);
    auto vertexBones=[&](unsigned local,unsigned section){
        Need(local<p.vertices.count&&section<p.sections.count,"Palette vertex/section absent");
        const auto row=p.sections.bytes.subspan(section*48,48);
        const auto first=Word(row,4),count=Word(row,6),size=Word(row,12),start=Word(row,14);
        Need(local>=first&&local-first<count&&size&&start+size<=lookupCount,"Palette section ranges invalid");
        const auto vertex=Word(p.vertices.bytes,local*2);
        Need(vertex<model.vertices.count&&local<p.boneIndices.count,"Palette properties absent");
        std::array<unsigned,4> result{};result.fill(~0u);
        for(unsigned j=0;j<4;++j)if(model.vertices.bytes[vertex*48+12+j]){
            const auto index=p.boneIndices.bytes[local*4+j];Need(index<size,"Palette influence outside section");
            result[j]=Word(source,lookupAt+(start+index)*2);
            Need(result[j]<Word(source,0x2c,4),"Palette references absent skeleton bone");
        }
        return result;
    };
    Result result;result.skins.reserve(4);
    for(unsigned capacity:{256u,64u,53u,21u}){
        std::vector<Part> parts;
        for(unsigned section=0;section<p.sections.count;++section){
            const auto row=p.sections.bytes.subspan(section*48,48);
            Need(Word(row,2)==0,"Palette section level unsupported");
            const auto first=Word(row,8),count=Word(row,10);
            Need(count%3==0&&first<=p.triangles.count&&count<=p.triangles.count-first,"Palette triangles outside section");
            Part part;part.section=section;
            for(unsigned index=first;index<first+count;index+=3){
                std::array<unsigned,3> triangle{};std::set<unsigned> needed;
                for(unsigned j=0;j<3;++j){triangle[j]=Word(p.triangles.bytes,(index+j)*2);
                    for(auto bone:vertexBones(triangle[j],section))if(bone!=~0u)needed.insert(bone);}
                auto combined=part.bones;combined.insert(needed.begin(),needed.end());
                if(!part.triangles.empty()&&(combined.size()>capacity||part.triangles.size()+3>65535)){
                    parts.push_back(std::move(part));part=Part{};part.section=section;combined=needed;
                }
                Need(combined.size()<=capacity,"One triangle exceeds native bone capacity");
                part.bones=std::move(combined);part.triangles.insert(part.triangles.end(),triangle.begin(),triangle.end());
            }
            if(!part.triangles.empty())parts.push_back(std::move(part));
            else {part.bones.insert(Word(source,lookupAt+Word(row,14)*2));parts.push_back(std::move(part));}
        }
        Need(parts.size()<65536,"Palette split exceeds section index range");
        std::vector<std::uint8_t> vertices,triangles,properties,sections(parts.size()*48),batches;
        std::vector<unsigned> sectionSources(parts.size()),batchSources;
        std::vector<unsigned> order(parts.size());
        for(unsigned i=0;i<order.size();++i)order[i]=i;
        // Native firstIndex is 16-bit, but the final range may cross 65535.
        // Pack the largest group last; section/batch order remains unchanged.
        if(!order.empty())std::swap(order.back(),*std::max_element(order.begin(),order.end(),[&](unsigned a,unsigned b){return parts[a].triangles.size()<parts[b].triangles.size();}));
        for(auto index:order){
            auto& part=parts[index];const auto old=p.sections.bytes.subspan(part.section*48,48);
            sectionSources[index]=part.section;
            std::copy(old.begin(),old.end(),sections.begin()+index*48);
            if(part.bones.empty())part.bones.insert(Word(source,lookupAt+Word(old,14)*2));
            Need(lookup.size()/2+part.bones.size()<=65535,"Palette lookup capacity exceeded");
            const auto paletteStart=unsigned(lookup.size()/2);std::map<unsigned,unsigned> remap;
            for(auto bone:part.bones){remap.emplace(bone,unsigned(remap.size()));AppendWord(lookup,bone);}
            const auto vertexStart=unsigned(vertices.size()/2),triangleStart=unsigned(triangles.size()/2);
            Need(vertexStart<65536&&triangleStart<65536,"Palette split exceeds native vertex/index offset");
            std::map<unsigned,unsigned> localVertices;
            for(auto local:part.triangles){
                auto [it,inserted]=localVertices.emplace(local,unsigned(vertices.size()/2));
                if(inserted){
                    Need(vertices.size()/2<65535,"Palette split exceeds native vertex capacity");
                    AppendWord(vertices,Word(p.vertices.bytes,local*2));
                    for(auto bone:vertexBones(local,part.section))properties.push_back(bone==~0u?0:static_cast<std::uint8_t>(remap.at(bone)));
                }
                AppendWord(triangles,it->second);
            }
            Put(sections,index*48+4,vertexStart);Put(sections,index*48+6,unsigned(vertices.size()/2)-vertexStart);
            Put(sections,index*48+8,triangleStart);Put(sections,index*48+10,unsigned(part.triangles.size()));
            Put(sections,index*48+12,unsigned(part.bones.size()));Put(sections,index*48+14,paletteStart);
        }
        for(unsigned i=0;i<p.batches.count;++i){
            const auto batch=p.batches.bytes.subspan(i*24,24);const auto original=Word(batch,4);
            for(unsigned index=0;index<parts.size();++index)if(parts[index].section==original){
                const auto at=batches.size();batches.insert(batches.end(),batch.begin(),batch.end());Put(batches,at+4,index);
                batchSources.push_back(i);
            }
        }
        Profile output{{vertices,unsigned(vertices.size()/2)},{triangles,unsigned(triangles.size()/2)},
            {properties,unsigned(properties.size()/4)},{sections,unsigned(parts.size())},{batches,unsigned(batches.size()/24)},{},capacity};
        result.skins.push_back(WriteDrawProfile(output));
        result.sectionSources.push_back(std::move(sectionSources));result.batchSources.push_back(std::move(batchSources));
    }
    result.model.assign(source.begin(),source.end());
    while(result.model.size()%4)result.model.push_back(0);
    Need(result.model.size()+lookup.size()<=128u*1024u*1024u,"Palette output exceeds model bound");
    Put(result.model,0x44,4,4);Put(result.model,0x78,unsigned(lookup.size()/2),4);Put(result.model,0x7c,unsigned(result.model.size()),4);
    result.model.insert(result.model.end(),lookup.begin(),lookup.end());return result;
}
}
