#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <vector>
#include <stdexcept>
namespace wotlkadapt::world {
constexpr unsigned MaterialMarker=0x574du;
inline unsigned RegisterType(unsigned token){return ((token>>28)&7u)|((token>>8)&24u);}
// Native 8606 Mod2x multiplies alpha by twice texture 1 alpha, while Add adds
// texture 1 alpha. 12340's NA recipes preserve stage 0 alpha. Override only
// the sampled second texture's W: .5 for Mod2xNA, 0 for AddNA. Texture RGB
// combinations, fog, lighting, samplers and existing constants are retained.
// Native secondary specular correctly uses the resulting NA alpha as well.
inline std::vector<std::uint32_t> AlphaShader(std::span<const std::uint32_t> source,unsigned mode) {
    if(((mode<6 || mode>10)) || source.size()<2 || source.size()>16384 ||
       (source[0]!=0xffff0200u && source[0]!=0xffff0300u))throw std::runtime_error("World NA material requires native ps_2_0 or ps_3_0");
    const unsigned maximum=source[0]==0xffff0200u?32:224;
    std::vector<bool> used(maximum,false);std::vector<unsigned> textureLoads;
    std::array<bool,32> temporaries{};unsigned firstEnd=0,firstDest=0;
    unsigned cursor=1;bool ended=false;
    while(cursor<source.size()) {
        const auto token=source[cursor],op=token&0xffffu;
        if(op==0xffffu){ended=true;break;}
        const unsigned count=op==0xfffeu?(token>>16)&0x7fffu:(token>>24)&15u;
        if(count>source.size()-cursor-1)throw std::runtime_error("Truncated native pixel instruction");
        if(op!=0xfffeu) {
            for(unsigned j=1;j<=count;++j) {
                if(op==81 && j>1)break; // DEF payload is float data, not operands.
                const auto value=source[cursor+j];
                if((value&0x80000000u) && RegisterType(value)==0 && (value&0x7ffu)<32)temporaries[value&0x7ffu]=true;
                if((value&0x80000000u) && RegisterType(value)==2) {
                    if(value&0x2000u)throw std::runtime_error("Relative native pixel constants require a separate NA program");
                    const auto index=value&0x7ffu;if(index<maximum)used[index]=true;
                }
            }
            if((op==66 || op==93 || op==95) && count>=3 && RegisterType(source[cursor+3])==10 &&
                (source[cursor+3]&0x7ffu)==1) {
                const auto dest=source[cursor+1];
                if(RegisterType(dest)!=0)throw std::runtime_error("Unsupported native pixel texture destination");
                textureLoads.push_back(cursor+count+1);
            }
            if((mode==8 || mode==10) && (op==66 || op==93 || op==95) && count>=3 && RegisterType(source[cursor+3])==10 && (source[cursor+3]&0x7ffu)==0){
                if(firstEnd || RegisterType(source[cursor+1])!=0)throw std::runtime_error("Opaque environment shader needs one direct base sample");
                firstEnd=cursor+count+1;firstDest=source[cursor+1];
            }
        }
        cursor+=count+1;
    }
    if(!ended || cursor+1!=source.size() || textureLoads.empty())throw std::runtime_error("Native pixel shader has no complete second texture sample");
    unsigned constant=maximum;
    while(constant && used[constant-1])--constant;
    if(!constant)throw std::runtime_error("Native pixel shader has no free local constant");
    --constant;
    unsigned scratch=0,resultRegister=0;if(mode==8 || mode==10){
        if(!firstEnd || firstEnd>=textureLoads.front())throw std::runtime_error("Opaque environment sample ordering unsupported");
        const unsigned limit=source[0]==0xffff0200u?12u:32u;
        while(scratch<limit && temporaries[scratch])++scratch;
        if(scratch==limit)throw std::runtime_error("Opaque environment shader lacks scratch register");
        if(mode==8){
            resultRegister=scratch+1;while(resultRegister<limit && temporaries[resultRegister])++resultRegister;
            if(resultRegister==limit)throw std::runtime_error("Opaque environment shader lacks result register");
        }
    }
    std::vector<std::uint32_t> out;out.reserve(source.size()+6+textureLoads.size()*3);out.push_back(source[0]);
    const unsigned scalar=(mode==6 || mode==8)?0x3f000000u:0u;
    out.insert(out.end(),{0x05000051u,0xa00f0000u|constant,scalar,mode==10?0x3f800000u:scalar,scalar,scalar});
    cursor=1;
    while(cursor<source.size()) {
        const auto token=source[cursor],op=token&0xffffu;
        if(op==0xffffu){out.push_back(token);break;}
        const unsigned count=op==0xfffeu?(token>>16)&0x7fffu:(token>>24)&15u;
        out.insert(out.end(),source.begin()+cursor,source.begin()+cursor+count+1);
        if((mode==8 || mode==10) && cursor+count+1==firstEnd){
            out[out.size()-count]|=0x00080000u; // Opaque stock programs may otherwise omit the base alpha sample.
            out.insert(out.end(),{0x02000001u,0x80080000u|scratch,0x80ff0000u|(firstDest&0x7ffu)});
        }
        if(std::binary_search(textureLoads.begin(),textureLoads.end(),cursor+count+1)) {
            const auto destination=source[cursor+1];

            // Opaque_AddAlpha / Opaque_AddAlpha_Alpha retain native diffuse,
            // lighting and fog, while scaling the added environment sample
            // by its authored alpha, optionally also by (1 - base alpha).
            // Force TEXLD's alpha write: opaque stock programs may omit it.
            if(mode==9 || mode==10){
                out[out.size()-count]|=0x00080000u;
                const auto rgb=(destination&~0x000f0000u)|0x00070000u;
                out.insert(out.end(),{0x03000005u,rgb,0x80e40000u|(destination&0x7ffu),0x80ff0000u|(destination&0x7ffu)});
                if(mode==10){
                    out.insert(out.end(),{0x03000002u,0x80080000u|scratch,0xa0550000u|constant,0x81ff0000u|scratch});
                    out.insert(out.end(),{0x03000005u,rgb,0x80e40000u|(destination&0x7ffu),0x80ff0000u|scratch});
                }
            }
            // T0 * mix(2*T1,1,T0.a), preserving all subsequent native
            // lighting/fog. This is the original opaque environment formula.
            if(mode==8){
                // Opaque_ModNA_Alpha: T0*mix(T1,1,T0.a). The native
                // Mod2x body still contributes its factor2, so halve T1
                // before the same alpha-mask interpolation. Lighting,
                // secondary colour and native fog instructions stay intact.
                if(mode==18)out.insert(out.end(),{0x03000005u,(destination&~0x000f0000u)|0x00070000u,0x80e40000u|(destination&0x7ffu),0xa0e40000u|constant});
                out.insert(out.end(),{0x04000012u,0x80070000u|resultRegister,0x80ff0000u|scratch,0xa0000000u|constant,0x80e40000u|(destination&0x7ffu)});
                out.insert(out.end(),{0x02000001u,(destination&~0x000f0000u)|0x00070000u,0x80e40000u|resultRegister});
            }
            out.insert(out.end(),{0x02000001u,(destination&~0x000f0000u)|0x00080000u,0xa0e40000u|constant});
        }
        cursor+=count+1;
    }
    return out;
}
}
