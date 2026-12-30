/* SPDX-License-Identifier: MIT */
/* A830Votes against a synthetic SM8750 command DB (gmxc present / dummy / absent, gbx absent, two BCM aux sets, two VCD
 * layouts) and the generated SM8750 level bins: GX, dependency (KGSL and Linux forms) and CX votes, the GMU bandwidth
 * table (x = y and x = 0), the CNOC rows, the ACD table (0x0FF0), the HFI message layouts and the level selection,
 * each checked word for word against an independent transcription of the KGSL formulas
 * (adreno_rpmh_setup_volt_dependency_tbl, setup_dependency_domain_tbl, tcs_cmd_data, gen8_gmu_acd_probe) and, where
 * both define the same thing, against UniXNU kits/AdrenoFirmware/AdrenoHfiVotes.c.
 * host-test: A830Votes.cpp platform/sm8750/Sm8750Rpmh.c platform/sm8750/Sm8750SocInfo.c */
#include "A830Votes.h"
#include "Adreno830Status.h"
#include "Sm8750GpuLevels.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define CHECK(x) do {if(!(x)) {std::fprintf(stderr,"%s:%d: CHECK failed: %s\n",__FILE__,__LINE__,#x);std::abort();} ++checks;} while(0)

static unsigned checks;

/* ---- synthetic command DB (Linux cmd-db.c layout) ------------------------------------------------------------------ */

struct Image {uint8_t bytes[Sm8750CmdDbBytes];unsigned slaves;uint32_t cursor;};
static Image image;
static Sm8750CmdDb db;

static void put16(uint8_t *p,uint32_t v) {p[0]=uint8_t(v);p[1]=uint8_t(v>>8);}
static void put32(uint8_t *p,uint32_t v) {put16(p,v);put16(p+2,v>>16);}
static uint32_t get32(const uint8_t *p) {return p[0]|p[1]<<8|p[2]<<16|uint32_t(p[3])<<24;}

struct Entry {const char *id;uint32_t addr;std::vector<uint8_t> aux;};

static void slave(uint16_t id,const std::vector<Entry> &entries)
{
    uint8_t *h=image.bytes+8+16*image.slaves++;
    const uint32_t table=image.cursor,data=table+24*uint32_t(entries.size());
    uint32_t aux=0;
    put16(h,id);put16(h+2,table);put16(h+4,data);put16(h+6,uint32_t(entries.size()));put16(h+8,0x0100);
    for(size_t n=0;n<entries.size();++n) {
        uint8_t *p=image.bytes+Sm8750CmdDbDataOffset+table+24*n;
        std::memcpy(p,entries[n].id,std::strlen(entries[n].id));
        put32(p+16,entries[n].addr);put16(p+20,uint32_t(entries[n].aux.size()));put16(p+22,aux);
        if(!entries[n].aux.empty())
            std::memcpy(image.bytes+Sm8750CmdDbDataOffset+data+aux,entries[n].aux.data(),entries[n].aux.size());
        aux+=(uint32_t(entries[n].aux.size())+3u)&~3u;
    }
    image.cursor=(data+aux+7u)&~7u;
}

static std::vector<uint8_t> arcAux(const std::vector<uint16_t> &levels)
{
    std::vector<uint8_t> out(2*16,0);
    for(size_t i=0;i<levels.size();++i)put16(&out[2*i],levels[i]);
    return out;
}

static std::vector<uint8_t> bcmAux(uint32_t unit,uint16_t width,uint8_t vcd)
{
    std::vector<uint8_t> out(8,0);
    put32(&out[0],unit);put16(&out[4],width);out[6]=vcd;
    return out;
}

/* 16 corners at most (RPMh): 1100/1150 MHz (0x1c0) vote the 0x1c4 corner, 1200 MHz exactly. */
static const std::vector<uint16_t> GfxLevels={0x0,0x30,0x32,0x34,0x38,0x3c,0x40,0x50,0x80,0x90,0xc0,0xe0,0x100,0x140,0x1a0,0x1c4};
static const std::vector<uint16_t> MxLevels={0x0,0x10,0x30,0x40,0x80,0xc0,0x100,0x140,0x180,0x1a0};
static const std::vector<uint16_t> CxLevels={0x0,0x10,0x30,0x38,0x40,0x50,0x60,0x80,0x90,0xc0,0xe0,0x100,0x120,0x140,0x180,0x1a0};
static const std::vector<uint16_t> GmxcLevels={0x0,0x10,0x30,0x40,0x80,0xc0,0x100,0x140,0x180};
/* A gfx.lvl that tops out below 900 MHz's 0x100: no vote for GMU level 11. */
static const std::vector<uint16_t> ShortGfx={0x0,0x10,0x30,0x32,0x34,0x38,0x3c,0x40,0x50,0x80,0x90,0xc0,0xe0};

struct Spec {
    int gmxc;               /* 0 absent, 1 table, 2 dummy (all zero) */
    bool k90;               /* SH0/MC0 aux as logged on REDMI K90 (unit 4800000, width 64/16), else unit 1000000 width 32/4 */
    uint8_t vcd[3];         /* SH0, MC0, ACV */
    bool shortGfx;
    bool noSh0;
    int bx=0;              /* 0 absent, 1 real, 2 dummy */
    bool piano=false;      /* gpu/fullopp1: piano's own gfx/mx/gmxc arcs, as its S0 logged them (R3a ARC lines, gpu-daily3b) */
};
/* piano's cmd-db (gpu-daily3b console, R3a ARC lines): gfx.lvl has 0x1c0 and 0x1c4, gmxc.lvl 0x1c4 but no 0x1c0, mx.lvl up to 0x1c0. */
static const std::vector<uint16_t> Sm8750Gfx={0x0,0x32,0x34,0x38,0x3c,0x40,0x50,0x80,0x90,0xc0,0xe0,0x100,0x140,0x1a0,0x1c0,0x1c4};
static const std::vector<uint16_t> Sm8750Mx={0x0,0x10,0x40,0x80,0xc0,0x100,0x140,0x180,0x1a0,0x1c0};
static const std::vector<uint16_t> Sm8750Gmxc={0x0,0x10,0x32,0x34,0x38,0x3c,0x40,0x50,0x80,0x90,0xc0,0xe0,0x100,0x140,0x1a0,0x1c4};

static uint32_t imageRead(void *,uint32_t offset) {return get32(image.bytes+offset);}
static void imageWrite(void *,uint32_t,uint32_t) {std::abort();}
static void imageDelay(void *,unsigned) {}

static void load(const Spec &s)
{
    std::memset(&image,0,sizeof image);
    put32(image.bytes,0x00030001);put32(image.bytes+4,Sm8750CmdDbMagic);
    std::vector<Entry> bcm={{"ACV",0x50000,bcmAux(1,1,s.vcd[2])},
                            {"MC0",0x50004,bcmAux(s.k90?4800000:1000000,s.k90?16:4,s.vcd[1])},
                            {"CN0",0x5000c,bcmAux(1000,4,2)}};
    if(!s.noSh0)bcm.push_back({"SH0",0x50008,bcmAux(s.k90?4800000:1000000,s.k90?64:32,s.vcd[0])});
    slave(Sm8750CmdDbSlaveBcm,bcm);
    std::vector<Entry> arc={{"cx.lvl",0x30000,arcAux(CxLevels)},{"mx.lvl",0x30010,arcAux(s.piano?Sm8750Mx:MxLevels)},
                            {"gfx.lvl",0x30020,arcAux(s.piano?Sm8750Gfx:s.shortGfx?ShortGfx:GfxLevels)}};
    if(s.gmxc==1)arc.push_back({"gmxc.lvl",0x30030,arcAux(s.piano?Sm8750Gmxc:GmxcLevels)});
    if(s.gmxc==2)arc.push_back({"gmxc.lvl",0x30030,arcAux({})});
    if(s.bx)arc.push_back({"gbx.lvl",0x30040,arcAux(s.bx==1?std::vector<uint16_t>{0,0x30,0x40,0x80}:std::vector<uint16_t>{})});
    slave(Sm8750CmdDbSlaveArc,arc);
    const Sm8750RpmhIo io={nullptr,imageRead,imageWrite,imageDelay};
    CHECK(Sm8750CmdDbCopy(&io,&db)==Sm8750RpmhOk);
}

/* ---- the SM8750 board inputs (generated from the running DT) ---------------------------------------------------- */

static Adreno830Board board;

static void makeBoard()
{
    board={};
    board.magic=Adreno830BoardMagic;board.version=Adreno830BoardVersion;
    for(unsigned i=0;i<Sm8750DtGpuBinCount;++i) {
        const Sm8750GpuBin &bin=Sm8750DtGpuBins[i];
        board.levels[i]=reinterpret_cast<const Adreno830Level *>(bin.levels);
        board.level_count[i]=bin.count;
        board.initial_level[i]=bin.initial;
        board.bin_speed[i]=bin.flags&Sm8750GpuBinHasSpeed?bin.speed_bin:0;
        board.bin_sku_count[i]=bin.flags&Sm8750GpuBinHasSku?bin.sku_count:0;
        for(unsigned k=0;k<Adreno830BinSkus;++k)board.bin_sku[i][k]=bin.sku[k];
    }
    board.common_level_count=Sm8750DtGpuCommonCount;
    board.ddr_kbps=Sm8750DtDdrKbps;board.ddr_levels=Sm8750DtDdrLevels;
    board.cnoc_levels[0]=Sm8750DtCnoc[0];board.cnoc_levels[1]=Sm8750DtCnoc[1];
    board.gmu_khz[0]=Sm8750DtGmuKhz[0];board.gmu_khz[1]=Sm8750DtGmuKhz[1];
    board.gmu_vlvl[0]=Sm8750DtGmuVlvl[0];board.gmu_vlvl[1]=Sm8750DtGmuVlvl[1];
    Adreno830KnobDefaults(&board.knobs);
}

/* ---- the KGSL formulas, transcribed independently ---------------------------------------------------------------- */

static unsigned usable(const std::vector<uint16_t> &rail)   /* adreno_rpmh_arc_cmds on a 16-entry aux */
{
    std::vector<uint16_t> v(16,0);
    for(size_t i=0;i<rail.size();++i)v[i]=rail[i];
    unsigned num;
    for(num=1;num<16;++num)if(v[num-1] && !v[num])break;
    return num;
}

static bool kgslArcVote(const std::vector<uint16_t> &pri,const std::vector<uint16_t> &sec,uint16_t vlvl,uint32_t *vote)
{
    const unsigned pn=usable(pri),sn=usable(sec);
    unsigned k;uint16_t cur=0;bool found=false;
    for(k=0;k<pn;k++)if(pri[k]>=vlvl) {cur=pri[k];found=true;break;}
    if(!found)return false;
    unsigned j;
    for(j=0;j<sn;j++)if(sec[j]>=cur || j+1==sn)break;
    if(j==sn)j=0;
    *vote=uint32_t(cur)<<16|(j&0xff)<<8|(k&0xff);
    return true;
}

static uint32_t kgslDepVote(const std::vector<uint16_t> &mx,uint16_t vlvl,bool linuxForm)
{
    const unsigned n=usable(mx);
    unsigned j;
    for(j=0;j<n;j++)if(mx[j]>=vlvl || j+1==n)break;
    const uint32_t top=linuxForm?0x0FFFC000u:0x3FFFFu<<14;
    return top|(j&0x3f)<<8|0xff;
}

static uint32_t bcmCmd(bool commit,bool valid,uint64_t x,uint64_t y)
{
    return uint32_t(commit)<<30|uint32_t(valid)<<29|uint32_t(x&0x3fff)<<14|uint32_t(y&0x3fff);
}

struct RefBcm {uint32_t unit,width,buswidth;uint8_t vcd;bool fixed;};

/* tcs_cmd_data(bcms, count, ab, ib, data, perfmode) */
static void kgslTcs(const RefBcm *b,int count,uint32_t ab,uint32_t ib,uint32_t *data,uint32_t perfmode)
{
    for(int i=0;i<count;i++) {
        const bool commit=i==count-1 || b[i].vcd!=b[i+1].vcd;
        if(b[i].fixed) {data[i]=!ab && !ib?bcmCmd(commit,false,0,0):bcmCmd(commit,true,0,perfmode);continue;}
        uint64_t avg=uint64_t(ab)*b[i].width/b[i].buswidth,peak=uint64_t(ib)*b[i].width/b[i].buswidth;
        uint64_t x=avg*1000/b[i].unit,y=peak*1000/b[i].unit;
        if(ab && !x)x=1;
        if(ib && !y)y=1;
        if(x>0x3fff)x=0x3fff;
        if(y>0x3fff)y=0x3fff;
        data[i]=bcmCmd(commit,x||y,x,y);
    }
}

static std::vector<uint16_t> secondaryOf(const Spec &s) {return s.gmxc==1?GmxcLevels:MxLevels;}

/* ---- checks -------------------------------------------------------------------------------------------------------- */

static void checkTables(const A830VoteTables &t,const Spec &s,uint32_t options)
{
    const bool linuxForm=options&A830VotesLinuxDependency;
    /* GX: level 0 off, then the KGSL formula per GMU level. */
    CHECK(t.gx_count==t.levels+1);
    CHECK(t.gx[0].vote==0);
    CHECK(t.gx[0].dep==0xFFFFFFFFu);
    CHECK(t.gx[0].khz==0);
    CHECK(t.gx_secondary==(s.gmxc==1?uint32_t(Sm8750RpmhResGmxc):uint32_t(Sm8750RpmhResMx)));
    for(unsigned g=1;g<=t.levels;++g) {
        uint32_t vote=0;
        CHECK(kgslArcVote(GfxLevels,secondaryOf(s),uint16_t(t.level[g-1].vlvl),&vote));
        CHECK(t.gx[g].vote==vote);
        CHECK(t.gx[g].dep==kgslDepVote(MxLevels,uint16_t(t.level[g-1].vlvl),linuxForm));
        CHECK(t.gx[g].khz==t.level[g-1].khz);
    }
    /* CX: off, 500 MHz at 0x40, 650 MHz at 0x80 on cx.lvl over mx.lvl. */
    const uint16_t cxv[3]={0,0x40,0x80};
    const uint32_t cxk[3]={0,500000,650000};
    CHECK(t.cx_count==3);
    for(unsigned i=0;i<3;++i) {
        uint32_t vote=0;
        CHECK(kgslArcVote(CxLevels,MxLevels,cxv[i],&vote));
        CHECK(t.cx[i].vote==vote);
        CHECK(t.cx[i].khz==cxk[i]);
    }
    /* BW: x = y (Linux a8xx / KGSL with AB) or x = 0 (KGSL without AB), ACV BIT(2) from DDR level 7, valid 0 at level 0. */
    const RefBcm bcms[3]={{s.k90?4800000u:1000000u,s.k90?64u:32u,16,s.vcd[0],false},
                          {s.k90?4800000u:1000000u,s.k90?16u:4u,4,s.vcd[1],false},{1,1,1,s.vcd[2],true}};
    uint32_t wait=0;
    for(int i=0;i<3;++i)if(i==2 || bcms[i].vcd!=bcms[i+1].vcd)wait|=1u<<i;
    CHECK(t.ddr_levels==12);
    CHECK(t.bw_wait_mask==wait);
    const uint32_t *b=t.bw;
    CHECK(b[0]==0x0000A003u);
    CHECK(b[A830BwLevelNum]==12);
    CHECK(b[A830BwCnocCmds]==1);
    CHECK(b[A830BwDdrCmds]==3);
    CHECK(b[A830BwCnocWait]==1);
    CHECK(b[A830BwDdrWait]==wait);
    CHECK(b[A830BwCnocAddrs]==0x5000c);
    CHECK(b[A830BwCnocData]==0x40000000u);
    CHECK(b[A830BwCnocData+A830_HFI_BW_MAX_CNOC_CMDS]==0x60000001u);
    CHECK(b[A830BwDdrAddrs]==0x50008);
    CHECK(b[A830BwDdrAddrs+1]==0x50004);
    CHECK(b[A830BwDdrAddrs+2]==0x50000);
    for(unsigned i=0;i<16;++i) {
        uint32_t row[3]={};
        if(i<12) {
            const uint32_t kbps=Sm8750DtDdrKbps[i];
            kgslTcs(bcms,3,kbps,kbps,row,i>=7?4u:0u);
        }
        for(unsigned j=0;j<8;++j)CHECK(b[A830BwDdrData+i*8+j]==(j<3?row[j]:0u));
    }
    /* ACD: GMU levels with an acd value, ascending. */
    uint32_t mask=0;unsigned n=0;
    for(unsigned g=1;g<=t.levels;++g)
        if(t.level[g-1].acd) {mask|=1u<<g;CHECK(t.acd[A830AcdData+n]==t.level[g-1].acd);++n;}
    CHECK(t.acd_mask==mask);
    CHECK(t.acd_levels==n);
    CHECK(t.acd[0]==0x00002507u);
    CHECK(t.acd[A830AcdVersion]==1);
    CHECK(t.acd[A830AcdEnableByLevel]==mask);
    CHECK(t.acd[A830AcdStride]==1);
    CHECK(t.acd[A830AcdNumLevels]==n);
    for(unsigned i=A830AcdData+n;i<A830_HFI_ACD_TABLE_DWORDS;++i)CHECK(t.acd[i]==0);
    /* Perf message: {hdr, 0, GPU_PERF, count, 3, {vote, dep, kHz}..., 3, 2, {vote, kHz}...}. */
    const uint32_t dwords=3+2+3*t.gx_count+2+2*3;
    CHECK(t.perf_dwords==dwords);
    CHECK(t.perf[0]==A830_HFI_HDR(15,0,dwords,0));
    CHECK(t.perf[1]==0);
    CHECK(t.perf[2]==1);
    CHECK(t.perf[3]==t.gx_count);
    CHECK(t.perf[4]==3);
    for(unsigned g=0;g<t.gx_count;++g) {
        CHECK(t.perf[5+3*g]==t.gx[g].vote);
        CHECK(t.perf[6+3*g]==t.gx[g].dep);
        CHECK(t.perf[7+3*g]==t.gx[g].khz);
    }
    const unsigned cxAt=5+3*t.gx_count;
    CHECK(t.perf[cxAt]==3);
    CHECK(t.perf[cxAt+1]==2);
    for(unsigned i=0;i<3;++i)CHECK(t.perf[cxAt+2+2*i]==t.cx[i].vote && t.perf[cxAt+3+2*i]==t.cx[i].khz);
}

/* The 11-level common table of ARCHITECTURE 4.1.4. */
static void checkCommonTable(const A830VoteTables &t)
{
    static const uint32_t mhz[11]={160,222,342,389,443,525,607,660,734,832,900};
    static const uint32_t vlvl[11]={0x32,0x34,0x38,0x3c,0x40,0x50,0x80,0x90,0xc0,0xe0,0x100};
    static const uint8_t bus[11][3]={{2,2,2},{2,2,2},{2,3,3},{2,4,6},{2,4,6},{2,4,6},{4,6,8},{4,6,8},{6,8,10},{7,10,10},{7,10,10}};
    static const uint32_t acd[11]={0,0,0,0xC8285FFD,0xC02E5FFD,0xC02E5FFD,0xA82E5FFD,0x882C5FFD,0xA82A5FFD,0x882A5FFD,0x882A5FFD};
    CHECK(t.levels==11);
    CHECK(t.initial==2);
    CHECK(t.fused==0);
    for(unsigned i=0;i<11;++i) {
        CHECK(t.level[i].khz==mhz[i]*1000);
        CHECK(t.level[i].vlvl==vlvl[i]);
        CHECK(t.level[i].acd==acd[i]);
        CHECK(t.level[i].bus_min==bus[i][0]);
        CHECK(t.level[i].bus==bus[i][1]);
        CHECK(t.level[i].bus_max==bus[i][2]);
    }
    CHECK(t.acd_mask==0x0FF0);
    CHECK(t.acd_levels==8);
    CHECK(t.perf_dwords==49);
    CHECK(t.gx_count==12);
}

static void testDefaultBuild()
{
    const Spec specs[]={{1,true,{1,0,0},false,false},{0,true,{0,0,0},false,false},{2,false,{1,1,0},false,false},
                        {1,false,{0,0,1},false,false}};
    for(const Spec &s:specs) {
        load(s);
        static A830VoteTables t;
        CHECK(A830Votes::build(db,board,&t)==kIOReturnSuccess);
        CHECK(t.error_step==A830VotesStepNone);
        CHECK(t.options==0);
        CHECK(t.bin>=-1);
        checkCommonTable(t);
        checkTables(t,s,0);
        /* The design-named form and the S0 forms agree. */
        static A830VoteTables u;
        const A830VoteInputs inputs={A830VotesNoFuse,0,0,0};
        CHECK(A830Votes::build(db,board,inputs,&u)==kIOReturnSuccess);
        CHECK(!std::memcmp(&t,&u,sizeof t));
        Sm8750RpmhResources res;
        CHECK(Sm8750RpmhResourcesParse(&db,&res)==Sm8750RpmhOk);
        Sm8750GpuLevelTable levels;
        CHECK(Sm8750GpuLevelsSelect(Sm8750DtGpuBins,6,A830VotesNoFuse,0,0,&levels)==Sm8750SocInfoOk);
        CHECK(A830Votes::build(res,board,levels,0,&u)==kIOReturnSuccess);
        CHECK(!std::memcmp(&t,&u,sizeof t));
        /* S0 diagnostic words. */
        uint64_t aux[6]={};
        CHECK(A830Votes::statusAux(res,aux)==(A830S0Arc|A830S0Bcm));
        CHECK(aux[1]==(usable(GfxLevels)|uint64_t(usable(MxLevels))<<8|uint64_t(usable(CxLevels))<<16|
                       uint64_t(s.gmxc==1?usable(GmxcLevels):0xff)<<24));
        CHECK(aux[2]==((s.k90?4800000u:1000000u)|uint64_t(s.k90?64:32)<<32));
        CHECK(aux[3]==((s.k90?4800000u:1000000u)|uint64_t(s.k90?16:4)<<32));
        CHECK(aux[4]==(s.vcd[2]|uint64_t(2)<<8));
    }
}

static void testOptions()
{
    const Spec s={1,true,{1,0,0},false,false};
    load(s);
    static A830VoteTables t;
    /* pagani-gpu-hfi bit0: the Linux/author dependency form, through the board knob of the design form. */
    board.knobs.hfi=1;
    CHECK(A830Votes::build(db,board,&t)==kIOReturnSuccess);
    CHECK(t.options==A830VotesLinuxDependency);
    checkTables(t,s,A830VotesLinuxDependency);
    for(unsigned g=1;g<=t.levels;++g)CHECK((t.gx[g].dep>>28)==0 && (t.gx[g].dep&0x0fffc000u)==0x0fffc000u);
    board.knobs.hfi=0;
    /* Every GMU bus level votes both the aggregate bandwidth and a per-channel peak. */
    const A830VoteInputs stock={A830VotesNoFuse,0,0,0};
    CHECK(A830Votes::build(db,board,stock,&t)==kIOReturnSuccess);
    checkTables(t,s,0);
    for(unsigned i=1;i<12;++i)for(unsigned j=0;j<2;++j)CHECK(((t.bw[A830BwDdrData+i*8+j]>>14)&0x3fff)!=0);
}

static void testLevelSelection()
{
    const Spec s={1,true,{1,0,0},false,false};
    load(s);
    static A830VoteTables t;
    struct Case {uint32_t fuse,soc,fused;int bin;uint8_t levels;uint32_t topMhz;};
    const Case cases[]={
        {A830VotesNoFuse,0,1,5,11,900},    /* no fuse: never fused, whatever the knob (the fallback SKU group still matches) */
        {0xBE,0,1,0,11,900},               /* bin 0: nothing above 900 MHz */
        {0xDD,0,1,1,13,1050},              /* bin 1: 967, 1050 (the repeated 1050 once) */
        {0xE8,0,1,2,14,1100},
        {0xF2,0,1,4,14,1150},
        {0x123,1,1,3,14,1100},             /* SKU group {1, 2} */
        {0x123,3,1,5,15,1200},             /* fallback SKU group {3, 0} */
        {0xDD,0,0,1,11,900},               /* matched but pagani-gpu-speedbin=0: recorded only */
    };
    for(const Case &c:cases) {
        const A830VoteInputs inputs={c.fuse,c.soc,c.fused,0};
        CHECK(A830Votes::build(db,board,inputs,&t)==kIOReturnSuccess);
        CHECK(t.bin==c.bin);
        CHECK(t.levels==c.levels);
        CHECK(t.level[t.levels-1].khz==c.topMhz*1000);
        CHECK(t.initial==(c.fused && c.bin==1?3:2));
        CHECK(t.fused==(c.fused && c.fuse!=A830VotesNoFuse && c.bin>=0));
        for(unsigned i=1;i<t.levels;++i)CHECK(t.level[i].khz>t.level[i-1].khz);
        checkTables(t,s,0);
        CHECK(t.perf_dwords==3+2+3*(t.levels+1)+2+6);
    }
    /* Selection on its own, and the common-count cross-check. */
    const A830VoteInputs common={A830VotesNoFuse,0,0,0};
    CHECK(A830Votes::selectLevels(board,common,&t)==kIOReturnSuccess);
    CHECK(t.levels==11);
    board.common_level_count=10;
    CHECK(A830Votes::selectLevels(board,common,&t)==kIOReturnBadArgument);
    CHECK(t.error_step==A830VotesStepCommon);
    CHECK(t.error_value==11);
    board.common_level_count=11;
    /* Bins: an empty board, and a bin list that ends early. */
    Sm8750GpuBin bins[Adreno830BinCount];
    CHECK(A830Votes::boardBins(board,bins)==6);
    CHECK((bins[3].flags&Sm8750GpuBinHasSku));
    CHECK(!(bins[3].flags&Sm8750GpuBinHasSpeed));
    CHECK((bins[0].flags&Sm8750GpuBinHasSpeed));
    CHECK(bins[0].speed_bin==0xBE);
    CHECK(bins[5].sku_count==2);
    const Adreno830Level *saved=board.levels[2];
    board.levels[2]=nullptr;
    CHECK(A830Votes::boardBins(board,bins)==2);
    board.levels[2]=saved;
    Adreno830Board empty=board;
    for(auto &level:empty.levels)level=nullptr;
    CHECK(A830Votes::selectLevels(empty,common,&t)==kIOReturnBadArgument);
    CHECK(t.error_step==A830VotesStepBins);
}

static void testFailures()
{
    static A830VoteTables t;
    /* gfx.lvl without a corner for 0x100: GMU level 11 cannot be voted. */
    Spec s={1,true,{1,0,0},true,false};
    load(s);
    CHECK(A830Votes::build(db,board,&t)==kIOReturnUnsupported);
    CHECK(t.error_step==A830VotesStepGx);
    CHECK(t.error_value==11);
    CHECK(t.error_resource==0x100);
    /* No SH0 in cmd-db. */
    s={1,true,{1,0,0},false,true};
    load(s);
    CHECK(A830Votes::build(db,board,&t)==kIOReturnBadArgument);
    CHECK(t.error_step==A830VotesStepCmdDb);
    CHECK(t.error_resource==Sm8750RpmhResSh0);
    /* Bad board tables. */
    s={1,true,{1,0,0},false,false};
    load(s);
    Adreno830Board bad=board;
    static const uint32_t unsorted[12]={0,781250,2136718,5285156,5285156,6671875,8171875,10687500,12449218,14398437,
                                        16500000,18597656};
    bad.ddr_kbps=unsorted;
    CHECK(A830Votes::build(db,bad,&t)==kIOReturnBadArgument);
    CHECK(t.error_step==A830VotesStepDdr);
    CHECK(t.error_value==4);
    bad=board;bad.ddr_levels=17;
    CHECK(A830Votes::build(db,bad,&t)==kIOReturnBadArgument);
    CHECK(t.error_step==A830VotesStepDdr);
    bad=board;bad.ddr_levels=8;   /* 900 MHz wants bus 10 */
    CHECK(A830Votes::build(db,bad,&t)==kIOReturnBadArgument);
    CHECK(t.error_step==A830VotesStepDdr);
    bad=board;bad.gmu_khz[1]=400000;   /* GMU clocks not ascending */
    CHECK(A830Votes::build(db,bad,&t)==kIOReturnBadArgument);
    CHECK(t.error_step==A830VotesStepCx);
    bad=board;bad.gmu_vlvl[1]=0x400;   /* above every cx.lvl corner */
    CHECK(A830Votes::build(db,bad,&t)==kIOReturnUnsupported);
    CHECK(t.error_step==A830VotesStepCx);
    CHECK(t.error_value==2);
    bad=board;bad.cnoc_levels[0]=100;
    CHECK(A830Votes::build(db,bad,&t)==kIOReturnBadArgument);
    CHECK(t.error_step==A830VotesStepCnoc);
    /* A level table straight from the caller must be ascending and in range. */
    Sm8750RpmhResources res;
    CHECK(Sm8750RpmhResourcesParse(&db,&res)==Sm8750RpmhOk);
    Sm8750GpuLevelTable levels={};
    CHECK(A830Votes::build(res,board,levels,0,&t)==kIOReturnBadArgument);
    CHECK(t.error_step==A830VotesStepLevels);
    CHECK(Sm8750GpuLevelsSelect(Sm8750DtGpuBins,6,A830VotesNoFuse,0,0,&levels)==Sm8750SocInfoOk);
    levels.levels[3].khz=levels.levels[2].khz;
    CHECK(A830Votes::build(res,board,levels,0,&t)==kIOReturnBadArgument);
    CHECK(t.error_step==A830VotesStepLevels);
    CHECK(A830Votes::selectLevels(board,{A830VotesNoFuse,0,0,0},nullptr)==kIOReturnBadArgument);
}

static void testHelpers()
{
    const Spec s={1,true,{1,0,0},false,false};
    load(s);
    static A830VoteTables t;
    /* Knobs to inputs: pagani-gpu-speedbin and pagani-gpu-hfi bit0 (bit1 belongs to A830Hfi). */
    A830VoteInputs in=A830Votes::inputsFor(board,0xDD,7);
    CHECK(in.speed_bin==0xDD);
    CHECK(in.soc_code==7);
    CHECK(in.fused==0);
    CHECK(in.options==0);
    board.knobs.speedbin=1;board.knobs.hfi=3;
    in=A830Votes::inputsFor(board,A830VotesNoFuse,0);
    CHECK(in.fused==1);
    CHECK(in.options==A830VotesLinuxDependency);
    CHECK(in.speed_bin==A830VotesNoFuse);
    board.knobs.speedbin=0;board.knobs.hfi=0;
    CHECK(A830Votes::build(db,board,&t)==kIOReturnSuccess);
    CHECK(A830Votes::ddrKbps(t,11)==18597656);
    CHECK(A830Votes::ddrKbps(t,2)==2136718);
    CHECK(A830Votes::ddrKbps(t,12)==0);
    CHECK(A830Votes::levelAtOrAbove(t,160)==1);
    CHECK(A830Votes::levelAtOrAbove(t,734)==9);
    CHECK(A830Votes::levelAtOrAbove(t,735)==10);
    CHECK(A830Votes::levelAtOrAbove(t,2000)==0);
    CHECK(A830Votes::levelAtOrBelow(t,607)==7);
    CHECK(A830Votes::levelAtOrBelow(t,100)==0);
    CHECK(A830Votes::levelAtOrBelow(t,5000)==11);
    /* 4.16: no AB -> 0xFFFF0000 | bus; AB -> quantized << 16 | 1 << 8 | bus (KGSL adreno_gmu_bus_ab_quantize). */
    const uint32_t top=18597656;
    CHECK(A830Votes::bwWord(6,false,1000000,top)==0xFFFF0006u);
    CHECK(A830Votes::bwWord(0xFF,false,0,top)==0xFFFF00FFu);
    CHECK(A830Votes::abQuantize(0,top)==0);
    CHECK(A830Votes::abQuantize(1,top)==1);
    CHECK(A830Votes::abQuantize(top*4u,top)==0xFFFE);
    CHECK(A830Votes::abQuantize(top,top)==0x4000);   /* a quarter of the four channels */
    CHECK(A830Votes::abQuantize(5000000,top)==uint32_t(5000000ull*65536/(uint64_t(top)*4)));
    CHECK(A830Votes::bwWord(4,true,top,top)==(0x4000u<<16|1u<<8|4u));
    CHECK(A830Votes::bwWord(4,true,0,top)==0x00000104u);
    CHECK(A830Votes::abQuantize(5,0)==0xFFFE);
    /* The pieces on bad rails. */
    Sm8750RpmhArc none={};
    uint32_t vote=0;
    Sm8750RpmhResources res;
    CHECK(Sm8750RpmhResourcesParse(&db,&res)==Sm8750RpmhOk);
    CHECK(A830Votes::arcVote(none,res.mx,0x40,&vote)==kIOReturnBadArgument);
    CHECK(A830Votes::arcVote(res.gfx,res.mx,0x40,nullptr)==kIOReturnBadArgument);
    CHECK(A830Votes::arcVote(res.gfx,res.mx,0x1c5,&vote)==kIOReturnBadArgument);
    CHECK(A830Votes::arcVote(res.gfx,res.mx,0x1a0,&vote)==kIOReturnSuccess);
    CHECK(vote==(0x1a0u<<16|9u<<8|14u));
    CHECK(A830Votes::arcVote(res.gfx,res.mx,0x1c0,&vote)==kIOReturnSuccess);
    CHECK(vote==(0x1c4u<<16|9u<<8|15u));
    CHECK(A830Votes::dependencyVote(res.mx,0x1000,false)==(0xFFFFC000u|9u<<8|0xffu));   /* above every mx: the last one */
    CHECK(&A830Votes::gxSecondary(res)==&res.gmxc);
    uint32_t row[3],wait;
    CHECK(A830Votes::bwRow(res,0,row,&wait)==kIOReturnSuccess);
    CHECK(row[0]==0x40000000u);
    CHECK(row[1]==0);
    CHECK(row[2]==0x40000000u);
    CHECK(wait==5);   /* SH0 (VCD 1) commits before MC0/ACV (VCD 0); valid 0 at 0 kBps */
    CHECK(A830Votes::bwRow(res,0,nullptr,&wait)==kIOReturnBadArgument);
}

int main()
{
    makeBoard();
    testDefaultBuild();
    testOptions();
    testLevelSelection();
    testFailures();
    testHelpers();
    std::printf("PASS: A830 vote tables, DDR levels, options, speed bins and malformed resources (%u checks)\n",checks);
    return 0;
}
