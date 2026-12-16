#pragma once
#include "hevc_probe.hpp"

// Additional structural checks on the already validated, bounded bootdev copy.
// Identity only. No inference of DMA isolation or clock state from FDT.
namespace pectin::hevc {
constexpr uint64_t codec_base=0x1000800000ull;
constexpr uint32_t version_offset=60;
// Linux pisp_be_probe plus two matching, read-only samples. No interrupt ack.
constexpr bool isp_idle(uint32_t v,uint32_t b1,uint32_t s1,uint32_t b2,uint32_t s2) noexcept {
    return (v&~15u)==0x02252700u && !s1 && !s2 && b1==b2 && ((b1>>8)&255u)==(b1&255u);
}
static_assert((version_offset&3)==0 && version_offset+4<=65536);
inline bool same(const char *a,const char *b) noexcept {
    while (*a && *a==*b) { ++a; ++b; }
    return *a==*b;
}
inline uint64_t wide(const uint8_t *p) noexcept {
    return (static_cast<uint64_t>(load_be32(p))<<32) | load_be32(p+4);
}

[[clang::noinline]] inline bool identity_tree(Tree tree,uint32_t *err=nullptr,char *desc=nullptr) noexcept {
    auto reject=[err](uint32_t line) { if(err)*err=line;return false; };
    if (!tree.data || tree.observe()!=4095u || !tree.enabled("/soc@107c000000") ||
        !tree.enabled("/soc@107c000000/firmware")) return reject(__LINE__);
    constexpr auto isp="/axi/pisp_be@880000";
    constexpr auto mmu2="/axi/iommu@5100";
    const auto m=tree.ph(mmu2);
    if (!m || !cells(tree.get(isp,"reg"),{16u,0x880000u,0u,0x4000u}) ||
        !text(tree.get(isp,"clock-names"),"isp_be") ||
        !cells(tree.get(isp,"clocks"),{tree.ph("/soc@107c000000/firmware/clocks"),7u}) ||
        !cells(tree.get(isp,"interrupts"),{0u,72u,4u}) ||
        tree.get(isp,"power-domains").bytes || tree.get(isp,"resets").bytes ||
        tree.get(isp,"interrupt-parent").bytes || tree.get(isp,"interrupts-extended").bytes)
        return reject(__LINE__);
    const auto *b=tree.data;
    const uint32_t strings=load_be32(b+12), len=load_be32(b+32);
    uint32_t p=load_be32(b+8);
    const uint32_t end=p+load_be32(b+36);
    if (strings<end) return reject(__LINE__);
    if (end&3) return reject(__LINE__);
    if (load_be32(b+20)!=17) return reject(__LINE__ | (load_be32(b+20)<<16));
    enum Kind : uint8_t { other,root,axi,soc,fw,clocks,codec,axi_device };
    uint32_t nodes=0,consumers=0,mmus=0;
    bool vc_seen=false;
    const char *sibling=nullptr;
    Kind kinds[16];
    uint32_t keys[16];
    uint32_t seen=0,depth=0,providers=0;
    const auto handle=tree.ph("/soc@107c000000/firmware/clocks");
    while (p<end) {
        const auto token=load_be32(b+p); p+=4;
        if (token==4) continue;
        if (token==9)
            return (depth==0 && p==end && providers==1 && seen==0x7eu && nodes==31u && consumers==2u && mmus==1u) ||
                reject((depth<<24)|((p==end?0u:1u)<<20)|(providers<<12)|(seen<<4)|9u);
        if (token==2) {
            if (!depth) return reject(__LINE__);
            --depth; continue;
        }
        if (token==1) {
            if (depth>=16) return reject(__LINE__);
            const auto parent=depth ? kinds[depth-1] : other;
            auto *name=reinterpret_cast<const char *>(b+p);
            while (p<end && b[p]) ++p;
            if (p==end || (depth && !*name)) return reject(__LINE__);
            p=(p+4u)&~3u;
            Kind node=other;
            if (!depth) node=root;
            else if (parent==root && same(name,"axi")) node=axi;
            else if (parent==root && same(name,"soc@107c000000")) node=soc;
            else if (parent==soc && same(name,"firmware")) node=fw;
            else if (parent==fw && same(name,"clocks")) node=clocks;
            else if (parent==axi) node=same(name,"codec@800000") ? codec : axi_device;
            else if (parent==codec) return reject(__LINE__);
            if (node!=other && node!=axi_device) {
                if (seen&(1u<<node)) return reject(__LINE__);
                seen|=1u<<node;
            }
            if (node==axi_device) {
                sibling=name;
                const uint32_t bit=same(name,"pisp_be@880000")?1u:same(name,"iommu@5100")?2u:
                    same(name,"iommu@5200")?4u:same(name,"iommu@5280")?8u:same(name,"iommuc@5b00")?16u:0u;
                if (nodes&bit) return reject(__LINE__);
                nodes|=bit;
                if (same(name,"vc_mem")) {
                    if (vc_seen) return reject(__LINE__);
                    vc_seen=true;
                }
            }
            kinds[depth]=node;
            keys[depth++]=0;
            continue;
        }
        if (token!=3 || !depth || end-p<8) return reject(__LINE__);
        const auto n=load_be32(b+p), k=load_be32(b+p+4);
        p+=8;
        if (n>end-p || k>=len) return reject(__LINE__);
        uint32_t i=k;
        while (i<len && b[strings+i]) ++i;
        if (i==k || i==len) return reject(__LINE__);
        const auto *name=reinterpret_cast<const char *>(b+strings+k);
        const auto *val=b+p;
        p+=(n+3u)&~3u;
        const Kind node=kinds[depth-1];
        static constexpr char names[][24]={"status","phandle","compatible","reg","reg-names",
            "interrupts","clocks","clock-names","iommus","#address-cells","#size-cells","ranges",
            "dma-ranges","#clock-cells","interrupt-parent","linux,phandle"};
        for (unsigned j=0;j<sizeof(names)/sizeof(*names);++j) {
            if (!same(name,names[j])) continue;
            uint32_t &bits=keys[depth-1];
            if (bits&(1u<<j)) return reject(__LINE__ | (j<<8) | (node<<16));
            bits|=1u<<j;
            break;
        }
        if (same(name,"phandle") || same(name,"linux,phandle")) {
            if (n!=4) return reject(__LINE__);
            if (load_be32(val)==m) {
                if (node!=axi_device || !same(sibling,"iommu@5100")) return reject(__LINE__);
                if (same(name,"phandle")) ++mmus;
            }
            if (load_be32(val)==handle) {
                if (node!=clocks) return reject(__LINE__);
                if (same(name,"phandle")) ++providers;
            } else if (node==clocks) return reject(__LINE__);
        }
        if (same(name,"iommus")) {
            if (!n || (n&3u)) return reject(__LINE__);
            for (unsigned off=0;off<n;off+=4u) if (load_be32(val+off)==m) {
                if (n!=4u || !(node==codec || (node==axi_device && same(sibling,"pisp_be@880000"))))
                    return reject(__LINE__);
                ++consumers;
            }
        }
        if (same(name,"iommu-map")) {
            if (n&3u) return reject(__LINE__);
            for (unsigned off=0;off<n;off+=4u) if (load_be32(val+off)==m) return reject(__LINE__);
        }
        if (node!=codec && same(name,"compatible") &&
            text({val,n},"brcm,bcm2712-hevc-dec\0raspberrypi,hevc-dec")) return reject(__LINE__);
        if (node==axi_device && same(name,"reg")) {
            // Raspberry Pi firmware appends /axi/vc_mem. bcm_host_get_sdram_address
            // reads word 2 as SDRAM metadata, not an ordinary AXI resource.
            // Even interpreting the first two cells as a 64-bit address and
            // the third as an extent cannot alias either device aperture.
            if (same(sibling,"vc_mem")) {
                if (n!=12u) return reject(__LINE__);
                const auto a=wide(val);
                const auto extent=load_be32(val+8);
                if (extent>UINT64_MAX-a ||
                    (a<0x1000884000ull && a+extent>=0x1000880000ull) ||
                    (a<codec_base+65536 && a+extent>=codec_base) ||
                    (a<0x1000844000ull && a+extent>=0x1000840000ull) ||
                    (a<0x1000008000ull && a+extent>=0x1000004000ull))
                    return reject(__LINE__);
                continue;
            }
            if (!n || n%16) {
                if(desc && sibling) {
                    unsigned j=0;
                    while (j<39u && sibling[j]) {desc[j]=sibling[j]; ++j;}
                    desc[j]=0;
                }
                return reject(98u | (n<<8));
            }
            for (unsigned off=0;off<n;off+=16) {
                const auto start=wide(val+off), bytes=wide(val+off+8);
                if (bytes>UINT64_MAX-start ||
                    (start<codec_base+65536 && start+bytes>codec_base) ||
                    (start<0x1000844000ull && start+bytes>0x1000840000ull) ||
                    (!same(sibling,"pisp_be@880000") && start<0x1000884000ull && start+bytes>0x1000880000ull) ||
                    (!same(sibling,"iommu@5200") && start<0x1000005280ull && start+bytes>0x1000005200ull) ||
                    (!same(sibling,"iommu@5280") && start<0x1000005300ull && start+bytes>0x1000005280ull) ||
                    (!same(sibling,"iommu@5100") && start<0x1000005180ull && start+bytes>0x1000005100ull) ||
                    (!same(sibling,"iommuc@5b00") && start<0x1000005b80ull && start+bytes>0x1000005b00ull)) return reject(__LINE__);
            }
        }
    }
    return reject(__LINE__);
}
}
