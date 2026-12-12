#pragma once
#include <cstdint>
#include <span>
#include <vector>
#include <map>
#include <stdexcept>
namespace wotlkadapt::world {
// 8606 GatherSkinBatches consumes only lookup[batch.weightCombo] for mesh
// alpha and culls before GPU draw. Modern batch flag0x40 skips that factor.
// Preserve the complete original lookup/track prefix (including secondary
// shader weights); append one neutral primary entry and rebind flagged rows.
class PrimaryWeightLookup {
    unsigned originalCount_,trackCount_;std::map<unsigned,unsigned> neutral_;
    static unsigned Word(std::span<const std::uint8_t> b,unsigned at){if(at>b.size()||b.size()-at<2)throw std::runtime_error("Primary weight field extent");return b[at]|unsigned(b[at+1])<<8;}
public:
    std::vector<std::uint8_t> bytes;bool needsOpaque=false;unsigned rebound=0;
    PrimaryWeightLookup(std::span<const std::uint8_t> source,unsigned tracks):originalCount_(unsigned(source.size()/2)),trackCount_(tracks),bytes(source.begin(),source.end()){
        if(source.size()%2)throw std::runtime_error("Primary weight lookup byte extent");
    }
    void Normalize(std::vector<std::uint8_t>& batches){
        if(batches.size()%24)throw std::runtime_error("Primary weight batch extent");
        for(unsigned at=0;at<batches.size();at+=24){
            if(!Word(batches,at+14))continue;
            const unsigned combo=Word(batches,at+20);
            if(combo>=originalCount_)throw std::runtime_error("Primary weight combo outside authored lookup");
            const auto weight=Word(bytes,combo*2);const bool ignore=(batches[at]&0x40u)!=0;
            if(!ignore&&weight!=65535){if(weight>=trackCount_)throw std::runtime_error("Primary weight references missing authored track");continue;}
            if(trackCount_>=65535)throw std::runtime_error("Neutral primary opacity track capacity");
            auto found=neutral_.find(combo);
            if(found==neutral_.end()){
                if(bytes.size()/2>=65535)throw std::runtime_error("Neutral primary lookup capacity");
                const unsigned index=unsigned(bytes.size()/2);bytes.push_back(std::uint8_t(trackCount_));bytes.push_back(std::uint8_t(trackCount_>>8));found=neutral_.emplace(combo,index).first;
            }
            const auto index=found->second;batches[at+20]=std::uint8_t(index);batches[at+21]=std::uint8_t(index>>8);needsOpaque=true;++rebound;
        }
    }
};
}
