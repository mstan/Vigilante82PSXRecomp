/* Native-wide compositor adapted from our V8 Custom Renderer. Sequel frustum,
 * row-padding and packet-arena seams follow the authorized V82Compat reference
 * (copyright (c) 2026 flaffy, MIT; tools/third_party/LICENSE_RECOMPONE), checked
 * against SLUS-00868. No generated source or guest instruction is rewritten. */
#include "mod_plugins.h"
#include "cpu_state.h"
#include "gpu.h"
#include "psx_icache.h"
#include "psx_netplay.h"
#include <algorithm>
#include <cstring>
#include <cstdint>
#include <iterator>

namespace {
// Two mods share this renderer, each of use without the other: Widescreen, and
// Longer draw distance. The third plugin is the fixed view of a netplay match.
constexpr const char *Widescreen="v82.widescreen",*Distance="v82.draw-distance",*NetView="v82.netplay-view";
constexpr uint32_t GP=0x8006A7F0, Pool=0x80200000, PoolBytes=0x80000;
// 80200000..802FFFFF is reserved for the two packet arenas. Combined content
// metadata begins at80300000; its heap begins at80400000. Both features opt in
// to8MiB RAM, and ordinary retail code cannot allocate into this reservation.
uint32_t sky_slot=0,sky_head=0,hud_slot=0,hud_head=0;
uint32_t hud_mode=0;
bool enabled=false;
// The engine looks a counter up by its text, too slow for what happens for each
// cell of ground. Count here, and hand the sums over once per VBlank.
struct Tally{const char* name;uint32_t count=0;Tally* next=nullptr;bool listed=false;};
Tally* tallies=nullptr;
void add(Tally& t,uint32_t n){if(!t.listed){t.listed=true;t.next=tallies;tallies=&t;}t.count+=n;}
#define TALLY(name,n) do{static Tally tally{name};add(tally,n);}while(0)
// What a picture needs from one hook to the next, as words in guest memory: a
// loaded state, a rewind and a netplay rollback then bring it back with
// everything else, also in the middle of a picture.
uint32_t scene=0;
enum SceneWord:uint32_t{
    Clock=0,     // VBlanks so far
    Drawn=4,     // the count at the last terrain draw, plus one
    ObjectSeen=8,// exact plane test of the object being tested: 0 none, 1 outside, 2 inside
    Detailed=12, // the ground cell being drawn already has its detailed picture
    FarCursor=16,// where the next packet past the original distances goes
    Fog=20,      // two words: the fog of the longer view, as the GTE takes it
    DetailRows=64, // 512 bits: ground rows whose detailed cells are all drawn
    FarGround=128, // where the far ground starts in the far packets
    FarObjects=132, // and where it ends; 0 once the packets are sorted
    SceneBytes=136
};
// Draw distance in cells of 0x10000 world units. The original ends terrain and
// fog at 80, objects at 64 and roads at 32.
constexpr int OriginalReach=80,OriginalObjects=64,OriginalRoads=32,FarReach=120;
int reach=OriginalReach;
bool extended(){return reach>OriginalReach;}
// The game's own drawing keeps its original distances, and with them its exact
// cost. What lies beyond is drawn by free passes before each of its drawers:
// Probe only notes which ground the game is about to draw, Far draws the rest.
// A free pass runs inside one hook, so this is never more than Game between two.
enum class Pass{Game,Probe,Far};
Pass pass=Pass::Game;
// The free passes put their packets in memory of their own, a half per frame
// buffer. Reading them takes the GPU, and so the game, no time either.
constexpr uint32_t ArenaBytes=0x80000;
uint32_t arena=0;
int cull_margin=0;
uint32_t water_base_start=0;
int water_base_margin=0;
// The native base layer emits seven-word, screen-space water strips. Its
// widened analytic plane must be shifted back around the original camera.
void finish_water_base(uint32_t end){
    const auto start=water_base_start;const int m=water_base_margin;
    water_base_start=0;water_base_margin=0;
    if(!start || !m || end==start)return;
    if(start<Pool || end<start || start>=Pool+2*PoolBytes || end>Pool+((start-Pool)/PoolBytes+1)*PoolBytes || (end-start)%28){
        TALLY("v82.ws.water_base_rejected",1);return;
    }
    for(auto p=start;p<end;p+=28){
        if((psx_mod_read_word(p)>>24)!=6 || psx_mod_read_word(p+4)!=0xE1000600 ||
           psx_mod_read_byte(p+11)!=0x2A){
            TALLY("v82.ws.water_base_rejected",1);return;
        }
    }
    for(auto p=start;p<end;p+=28)for(unsigned i=0;i<4;++i){
        const auto a=p+12+4*i,v=psx_mod_read_word(a);
        psx_mod_write_word(a,(v&0xFFFF0000)|uint16_t(int16_t(v)-m));
    }
    TALLY("v82.ws.water_base_packets",(end-start)/28);
}
bool outside_s32(int64_t v){return v<INT32_MIN || v>INT32_MAX;}

uint32_t rd(uint32_t p){return psx_mod_read_word(p);}
void wr(uint32_t p,uint32_t v){psx_mod_write_word(p,v);}
// The committed option, not the host window, determines guest geometry. Peers
// using Fit may have different monitors; both generate the same 32:9 scene.
bool renderer_enabled(){return enabled || psx_netplay_active();}
int viewport_width(){return int(rd(GP+0xEDC));}
bool battle_view(){const int w=viewport_width();return psx_mod_display_width()==320 && (w==320 || (w==160 && gpu_ws_netplay_local_viewport_width()>160));}
int margin(){
    if(!renderer_enabled())return 0;
    if(viewport_width()==160){const int w=gpu_ws_netplay_local_viewport_width();return w>160?(w-160)/2:0;}
    return cull_margin;
}
int world(){
    if(!scene)return 0;
    const uint32_t drawn=rd(scene+Drawn);
    return drawn && rd(scene+Clock)-(drawn-1)<=12;
}
// The original 128 KiB per frame does not hold the wide view.
bool big_arena(){return renderer_enabled() && world() && psx_mod_display_width()==320 && battle_view();}
void vblank(){
    for(auto* t=tallies;t;t=t->next)if(t->count){psx_mod_counter_add(t->name,t->count);t->count=0;}
    if(scene)wr(scene+Clock,rd(scene+Clock)+1);
}
bool ram(uint32_t p){return (p&3)==0 && (p&0x1FFFFFFF)<0x800000;}
int command_words(uint8_t op){
    if(op>=0x20 && op<=0x3F){int n=(op&8)?4:3;return 1+n+((op&4)?n:0)+((op&16)?n-1:0);}
    if(op>=0x60 && op<=0x7F)return (((op>>3)&3)?2:3)+((op&4)?1:0);
    if(op==0 || op==1 || (op>=0xE1 && op<=0xE6))return 1;
    return 0;
}
struct Box{int left,right,top,bottom;};
Box bounds(uint32_t c,uint8_t op){
    Box b{int16_t(psx_mod_read_half(c+4)),0,int16_t(psx_mod_read_half(c+6)),0};
    b.right=b.left;b.bottom=b.top;
    if(op>=0x20 && op<=0x3F){
        const int n=(op&8)?4:3,stride=4+((op&4)?4:0)+((op&16)?4:0);
        for(int i=1;i<n;++i){
            const int x=int16_t(psx_mod_read_half(c+4+i*stride)),y=int16_t(psx_mod_read_half(c+6+i*stride));
            b.left=std::min(b.left,x);b.right=std::max(b.right,x);b.top=std::min(b.top,y);b.bottom=std::max(b.bottom,y);
        }
    }else{
        const unsigned size=(op>>3)&3;
        const int fixed=size==1?1:size==2?8:16;
        b.right+=size?fixed:psx_mod_read_half(c+((op&4)?12:8));
        b.bottom+=size?fixed:psx_mod_read_half(c+((op&4)?14:10));
    }
    return b;
}
int edge(const Box& b){return 3*(b.left+b.right)<640?-1:3*(b.left+b.right)>1280?1:0;}
// A HUD widget is one backing panel plus the sprites and bars drawn inside it.
// Classifying every packet by its own centre splits a widget that straddles
// the left/centre cutoff: the single-player status panel (x80-164) keeps its
// frame centred while its vehicle icon (x76-116) and the green part of its
// health bar move left with the radar, leaving the red damage part behind.
// A packet whose centre lies inside a larger, smaller-than-half-screen HUD
// packet takes that container's (already resolved) anchor instead.
struct HudPrim{uint32_t cmd,order;Box box;int area,anchor;};
void group_hud_anchors(HudPrim* prims,unsigned n){
    std::stable_sort(prims,prims+n,[](const HudPrim& a,const HudPrim& b){return a.area>b.area;});
    for(unsigned i=0;i<n;++i){
        const auto& b=prims[i].box;
        const int cx2=b.left+b.right,cy2=b.top+b.bottom;
        int best=-1;
        for(unsigned j=0;j<i;++j){
            const auto& k=prims[j].box;
            if(prims[j].area<=prims[i].area || k.right-k.left>=160)continue;
            if(cx2<2*k.left || cx2>=2*k.right || cy2<2*k.top || cy2>=2*k.bottom)continue;
            if(best<0 || prims[j].area<prims[best].area)best=int(j);
        }
        if(best>=0)prims[i].anchor=prims[best].anchor;
    }
}
void tag_chain(uint32_t slot,uint32_t stop,bool sky,bool left_hud=false){
    if(!slot || !ram(slot))return;
    uint32_t packets[512],count=0,current=rd(slot)&0xFFFFFF;
    while(current!=stop){
        if(!ram(current)||current>=0x800000||count==512){TALLY("v82.ws.tag_chain_rejected",1);return;}
        const uint32_t p=current|0x80000000,tag=rd(p),words=tag>>24;
        if(current+4+words*4>0x800000)return;
        for(unsigned i=0;i<words;){int n=command_words(psx_mod_read_byte(p+7+4*i));if(n<=0||unsigned(n)>words-i)return;i+=n;}
        packets[count++]=p;current=tag&0xFFFFFF;
    }
    static HudPrim prims[2048];
    unsigned n=0;
    for(unsigned j=0;j<count;++j)for(unsigned i=0,words=rd(packets[j])>>24;i<words;){
        const auto c=packets[j]+4+4*i;const auto op=psx_mod_read_byte(c+3);
        if(op>=0x20 && op<=0x3F && sky)gpu_ws_tag_background_prim(c-4);
        else if(!sky && ((op>=0x20 && op<=0x3F) || (op>=0x60 && op<=0x7F)) && n<std::size(prims)){
            const Box b=bounds(c,op);
            prims[n]={c,n,b,(b.right-b.left+1)*(b.bottom-b.top+1),edge(b)};++n;
        }
        i+=command_words(op);
    }
    if(!sky){
        // The producer's complete HUD uses one common anchor. Container/edge
        // classification would leave its target/weapon panel near the centre
        // while the radar moves left. Only presentation tags change; native
        // coordinates, spacing and the OT tail outside this interval do not.
        if(left_hud)for(unsigned i=0;i<n;++i)prims[i].anchor=-1;
        else group_hud_anchors(prims,n);
        // Tag in emission order; grouping only changes the anchors.
        std::sort(prims,prims+n,[](const HudPrim& a,const HudPrim& b){return a.order<b.order;});
        for(unsigned i=0;i<n;++i)gpu_ws_tag_hud_prim(prims[i].cmd-4,prims[i].anchor);
    }
    if(sky)TALLY("v82.ws.sky_tagged",count);else TALLY("v82.ws.hud_tagged",count);
}
// Which of the two mods needs a hook. One that both need runs once: for
// Widescreen where that is on, else for Longer draw distance.
enum Use:uint8_t{Wide=1,Far=2,Both=Wide|Far};
struct Site{uint32_t pc,word;Use use=Wide;};
constexpr Site instructions[]={
    {0x80015FB0,0x4891F000}, // base-water viewport loads retired
    {0x8001665C,0x03E00008}, // completed base-water packet interval
    {0x800166BC,0x87A70014}, // textured-water viewport loads retired
    {0x80016DD8,0x8FAF0068}, // observe water grid before native 32x32 cap
    {0x80016FE8,0x04A10002}, // water vertex left outcode
    {0x80016FF4,0x14400002}, // water vertex right outcode

    {0x80024E6C,0x14200005}, // subdivision right bound, all X loads retired
    {0x80024E84,0x05010007}, // subdivision left bound, coordinate copies only
    {0x800250C4,0x14200005}, // subdivision right bound, all X loads retired
    {0x800250DC,0x05010007}, // subdivision left bound, coordinate copies only
    {0x800259F4,0x14200005}, // subdivision right bound, all X loads retired
    {0x80025A0C,0x05010007}, // subdivision left bound, coordinate copies only
    {0x80025C74,0x14200005}, // subdivision right bound, all X loads retired
    {0x80025C8C,0x05010007}, // subdivision left bound, coordinate copies only
    {0x800266C0,0x14200005}, // subdivision right bound, all X loads retired
    {0x800266D8,0x05010007}, // subdivision left bound, coordinate copies only
    {0x80026940,0x14200005}, // subdivision right bound, all X loads retired
    {0x80026958,0x05010007}, // subdivision left bound, coordinate copies only
    {0x800273A8,0x14200005}, // subdivision right bound, all X loads retired
    {0x800273C0,0x05010007}, // subdivision left bound, coordinate copies only
    {0x80027650,0x14200005}, // subdivision right bound, all X loads retired
    {0x80027668,0x05010007}, // subdivision left bound, coordinate copies only

    {0x8001C250,0x00021FC2}, // terrain width was loaded into v0
    {0x8001C304,0x2A220004}, // corner transformed; repair signed-halfword overflow
    {0x8001C414,0x0062001A,Both}, // ground outline: edge cut at the lowest height
    {0x8001C450,0x0062001A,Both},
    {0x8001C4C8,0x0062001A,Both}, // edge cut at the greatest height
    {0x8001C504,0x0062001A,Both},
    {0x8001C620,0x00901023,Both}, // angular-sort determinant
    {0x8001C76C,0x0083102A,Both}, // convex-hull product comparison
    {0x8001C050,0x0044001A,Both}, // ground row: left and right end on the outline
    {0x8001C078,0x0062001A,Both},
    {0x8002E2E0,0x03E00008,Both}, // native whole-object visibility result
    {0x8002E024,0x00031823}, // object width was loaded into v1
    {0x80029320,0x1D000006}, // terrain left screen test; coordinate copies only
    {0x80029338,0x05600077}, // final left vertex, after its pending load retires
    {0x80029344,0x0101402A}, // terrain right screen test
    {0x80014B60,0x00711823,Both}, // packet usage relative to original arena
    {0x80014BBC,0xAF820610,Both}, // new packet cursor
    {0x80014BD8,0xAF830CDC,Both}, // new packet limit
    {0x8001CE14,0x03E00008}, // finished sky packets

    {0x8004FC80,0x28820140,Both}, // road strip right bound: the original tests a fixed 320
    {0x8004FC98,0x046000D1}, // road strip left bound
    {0x800503DC,0x28820140,Both}, // the same two bounds in the untextured-edge road drawer
    {0x800503F4,0x046000A3},
    {0x8001C190,0xA7820DB4,Far}, // terrain and fog end, in cells, one or two players
    {0x8001C198,0xA7820DB6,Far}, // fog start
    {0x8001C838,0xCB860DDC,Far}, // fog set in the GTE
    {0x8001BEA4,0xAF820610,Far}, // ground cell finished
    {0x8002DA40,0x0043102A,Far}, // map object farther than 64 cells
    {0x8002DBB8,0x10400009,Far}, // map object past its own full-model distance
    {0x8002DD34,0x30620008,Far}, // does the map object have a shadow
    {0x80022634,0x3C010300,Far}, // line of a model finished
    {0x80050B98,0x0262102A,Far}, // road farther than 32 cells
    {0x80050BC8,0x48C42800,Far}, // road position, about to be loaded into the GTE
    {0x80050BDC,0x02408821,Far}, // road strip finished or skipped
    {0x80050824,0x0043102A,Far}, // road junction farther than 32 cells
    {0x80022124,0x01684007,Both}, // model position, before the shift to the model's own scale
};
// Four native subdivision emitters, each with a 3D and a screen-space walker.
// Their root objects already passed the widened frustum. The walkers must also
// admit triangles wholly inside either reveal strip, beyond the retail 0..320.
constexpr uint32_t subdivision_right_sites[]={
    0x80024E6C,0x800250C4,0x800259F4,0x80025C74,
    0x800266C0,0x80026940,0x800273A8,0x80027650,
};
bool widen_subdivision(CPUState* c,uint32_t pc,int m){
    for(const auto right:subdivision_right_sites){
        if(pc!=right && pc!=right+24)continue;
        const int width=viewport_width();
        if(!world() || c->gpr[2]!=uint32_t(width))return true;
        if(pc==right){
            // The last X load has retired here. Replace the first branch's
            // predicate with the OR of all three widened right comparisons.
            // If all fail, the remaining native comparisons also fail.
            const int lo=std::min({int32_t(c->gpr[8]),int32_t(c->gpr[9]),int32_t(c->gpr[10])});
            const int hi=std::max({int32_t(c->gpr[8]),int32_t(c->gpr[9]),int32_t(c->gpr[10])});
            TALLY("v82.ws.subdivision_samples",1);
            if(hi>=-m && lo<width+m){
                if(hi<0)TALLY("v82.ws.subdivision_reveal_left",1);
                if(lo>=width)TALLY("v82.ws.subdivision_reveal_right",1);
            }
            c->gpr[1]=uint32_t(lo<width+m);
        }else{
            // Bias only these transient copies for the native >=0 left tests.
            // The 3D walker overwrites them with Y; the screen walker uses
            // pairwise X differences (the common bias cancels). Both emitters
            // reload the unchanged vertex records before writing packets.
            for(unsigned i=8;i<=10;++i)c->gpr[i]+=m;
            TALLY("v82.ws.subdivision_widened",1);
        }
        return true;
    }
    return false;
}
// Keep the retail 32x32 wave/visibility buffers. Wide views need more cells,
// so run the native water renderer over adjacent grids sharing one vertex.
// Wave phase is world-based; shared edges are emitted exactly once.
struct WaterGrid {
    bool active=false,planned=false;
    unsigned tile=0,count=1,columns=1,rows=1;
    int x0=0,z0=0,x1=0,z1=0;
} water_grid;
void plan_water_grid(CPUState* c){
    if(!water_grid.active)return;
    auto& g=water_grid;
    if(!g.planned){
        g.planned=true;g.x0=int32_t(c->gpr[14]);g.z0=int32_t(rd(c->gpr[29]+0xA0));
        g.x1=int32_t(rd(c->gpr[29]+0x68));g.z1=int32_t(rd(c->gpr[29]+0x6C));
        const int64_t dx=int64_t(g.x1)-g.x0,dz=int64_t(g.z1)-g.z0;
        if(dx<=0 || dz<=0)return;
        const int64_t cols=(dx+30)/31;
        // The retail row setup also compares row index with the X span.
        // Balance columns instead of leaving a tiny final column, then keep
        // each batch's Z span no greater than its shortest X span.
        const int64_t min_width=dx/cols,rows=(dz+min_width-1)/min_width;
        if(cols>16 || rows>16 || cols*rows>16){
            TALLY("v82.ws.water_grid_rejected",1);return;
        }
        g.columns=unsigned(cols);g.rows=unsigned(rows);g.count=unsigned(cols*rows);
        if(g.count>1)TALLY("v82.ws.water_grid_split",1);
    }
    if(g.count<=1)return;
    const int64_t dx=int64_t(g.x1)-g.x0,dz=int64_t(g.z1)-g.z0;
    const auto col=g.tile%g.columns,row=g.tile/g.columns;
    c->gpr[14]=uint32_t(g.x0+dx*col/g.columns);
    wr(c->gpr[29]+0xA0,uint32_t(g.z0+dz*row/g.rows));
    wr(c->gpr[29]+0x68,uint32_t(g.x0+dx*(col+1)/g.columns));
    wr(c->gpr[29]+0x6C,uint32_t(g.z0+dz*(row+1)/g.rows));
}
void render_water_grids(CPUState* c){
    if(water_grid.active)return;
    const uint32_t sp=c->gpr[29],ra=c->gpr[31];
    const uint32_t args[]={c->gpr[4],c->gpr[5],c->gpr[6],c->gpr[7]};
    water_grid={};water_grid.active=true;
    for(;water_grid.tile<water_grid.count;++water_grid.tile){
        const auto base=Pool+(rd(GP+0x20)&1)*PoolBytes,cur=rd(GP+0x610);
        // At most 31x31 cells, each emitting up to two 32-byte packets.
        if(cur<base || cur>base+PoolBytes-0x11000){
            TALLY("v82.ws.water_budget_reject",1);break;
        }
        c->gpr[29]=sp-0x40;
        for(unsigned i=0;i<4;++i)c->gpr[4+i]=args[i];
        psx_dispatch_call(c,0x80016664,ra);
        TALLY("v82.ws.water_grid_tiles",1);
    }
    water_grid={};c->gpr[29]=sp;c->gpr[31]=ra;
    psx_mod_finish_function(c);
}
// The GTE keeps a point's sideways distance in 16 bits: 128 cells for terrain
// and roads, half of that per scale step for models. Farther points slide
// towards the middle. Halving rotation and translation projects to the same
// pixel and doubles the range. Halve the fog slope and double the sorting
// factors with them, because both work on the halved depth.
struct GteView{uint32_t rotation[8],fog,sort3,sort4;};
GteView gte_view(const CPUState* c){
    GteView v;std::copy_n(c->gte_ctrl,8,v.rotation);
    v.fog=c->gte_ctrl[27];v.sort3=c->gte_ctrl[29];v.sort4=c->gte_ctrl[30];return v;
}
void set_gte_view(CPUState* c,const GteView& v){
    std::copy_n(v.rotation,8,c->gte_ctrl);
    c->gte_ctrl[27]=v.fog;c->gte_ctrl[29]=v.sort3;c->gte_ctrl[30]=v.sort4;
}
void halve_rotation(CPUState* c){
    for(unsigned i=0;i<4;++i){
        const auto r=c->gte_ctrl[i];
        c->gte_ctrl[i]=uint16_t(int16_t(r)>>1)|(uint32_t(uint16_t(int16_t(r>>16)>>1))<<16);
    }
    c->gte_ctrl[4]=uint32_t(int32_t(int16_t(c->gte_ctrl[4]))>>1);
}
void halve_view(CPUState* c){
    halve_rotation(c);
    for(unsigned i=5;i<8;++i)c->gte_ctrl[i]=uint32_t(int32_t(c->gte_ctrl[i])>>1);
    c->gte_ctrl[27]=uint32_t(int32_t(int16_t(c->gte_ctrl[27]))>>1);
    c->gte_ctrl[29]=uint32_t(int32_t(int16_t(c->gte_ctrl[29]))*2);
    c->gte_ctrl[30]=uint32_t(int32_t(int16_t(c->gte_ctrl[30]))*2);
}
// The game sorts by depth in 32 steps per cell, from the 64th of 4096 slots.
// A packet past slot 4095 lands outside the table.
constexpr int SortEnd=126;
// Terrain height where four cells meet, in the units of the camera transform.
int terrain_height(uint32_t x,uint32_t z){
    const auto block=rd(0x800B93F0+0x80+4*((x>>6)*32+(z>>6)));
    return (psx_mod_read_half(block+2*((x&63)*64+(z&63)))&0x7FF)<<3;
}
// The distances change only with one or two players on the screen.
bool longer(){return extended() && scene && int8_t(psx_mod_read_byte(GP+0x31))<6 && world();}
// Runs a guest function in no guest time. It leaves nothing but what it draws:
// with the GTE or the instruction cache changed, the game would go on in
// another way or pay for loading its own code again.
uint32_t draw_free(CPUState* c,uint32_t pc,uint32_t a0,uint32_t a1,uint32_t a2,uint32_t a3){
    uint32_t data[32],control[32],cache[1024];
    std::memcpy(data,c->gte_data,sizeof(data));std::memcpy(control,c->gte_ctrl,sizeof(control));
    std::memcpy(cache,g_psx_icache_tv,sizeof(cache));
    const auto result=psx_mod_call_guest_uncharged(c,pc,c->gpr[31],a0,a1,a2,a3,0,nullptr);
    std::memcpy(c->gte_data,data,sizeof(data));std::memcpy(c->gte_ctrl,control,sizeof(control));
    std::memcpy(g_psx_icache_tv,cache,sizeof(cache));
    return result;
}
uint32_t arena_start(){return arena+(rd(GP+0x20)&1)*ArenaBytes;}
uint32_t arena_cursor(){
    const auto start=arena_start(),at=rd(scene+FarCursor);
    return at>=start && at<=start+ArenaBytes?at:start;
}
// Two views share one frame's memory. No single object, strip or cell needs more.
constexpr uint32_t Reserve=0x4000;
bool room(uint32_t cursor){
    if(cursor<=arena_start()+ArenaBytes-Reserve)return true;
    TALLY("v82.dd.arena_full",1);return false;
}
// The GPU takes polygons of the arena in no time, but not lines. Draw the far
// ones, such as cables, as polygons one pixel thick.
uint32_t lines[1024];
unsigned line_count=0;
void draw_lines(){
    for(unsigned i=0;i<line_count;++i){
        const auto line=lines[i],to=rd(GP+0x610),a=rd(line+8),b=rd(line+12);
        if(!room(to))break;
        const int dx=int16_t(b)-int16_t(a),dy=int16_t(b>>16)-int16_t(a>>16);
        const bool steep=(dy<0?-dy:dy)>(dx<0?-dx:dx);
        const auto beside=[&](uint32_t v){return steep?(v&0xFFFF0000)|((v+1)&0xFFFF):v+0x10000;};
        wr(to,0x05000000|(rd(line)&0xFFFFFF));wr(to+4,0x28000000|(rd(line+4)&0x02FFFFFF)); // keeps colour and transparency
        wr(to+8,a);wr(to+12,b);wr(to+16,beside(a));wr(to+20,beside(b));
        wr(line,to&0xFFFFFF);wr(GP+0x610,to+24); // the line itself is now empty
    }
    line_count=0;
}
// The ground is plain and objects are textured. Sorted among each other one by
// one they make the renderer start over for nearly every polygon, which costs
// far more than drawing them. So from 40 cells on, far ground goes first and
// far objects last within each cell of depth, both still sorted in themselves.
// Ground is sorted by the middle of triangles of that size in any case. Nothing
// passes what the game blends over the picture, such as the strips of its water.
void sort_far_packets(){
    constexpr int Slots=32; // per cell
    const auto ground=rd(scene+FarGround),objects=rd(scene+FarObjects),end=rd(scene+FarCursor),table=rd(GP+0xCE0);
    wr(scene+FarObjects,0);
    const auto at=[](uint32_t p){return p&0xFFFFFF;};
    const auto link=[&](uint32_t node,uint32_t to){wr(node,(rd(node)&0xFF000000)|at(to));};
    const auto insert=[&](uint32_t after,uint32_t head,uint32_t last){link(last,rd(after));link(after,head);};
    for(int top=(OriginalReach/2+1)*Slots;top<=4096;top+=Slots){
        auto before=table+4*(top-1),start=before;uint32_t head=0,last=0;
        const auto stop=at(table+4*(top-Slots-1));
        for(auto node=at(rd(before));node && node!=stop && node!=0xFFFFFF;node=at(rd(before))){
            const auto p=0x80000000|node,word=rd(p);
            if(p>=ground && p<end){
                link(before,word);
                if(!(word>>24))continue; // an empty one
                if(p<objects){
                    insert(start,p,p);if(before==start)before=p;
                    start=p;
                }else{if(last)link(last,p);else head=p;last=p;}
                continue;
            }
            const auto op=psx_mod_read_byte(p+7);
            if(word>>24 && op && (op<0x20 || op>0x3F || op&2)){
                if(last)insert(before,head,last);
                last=0;start=p;
            }
            before=p;
        }
        if(last)insert(before,head,last);
    }
}
// What the renderer draws in one go: packets in a row that are all flat, all
// flat and blended, or all textured.
enum Kind{Flat,Blended,Textured,Alone};
// The kind of a packet and the picture area it touches, in tiles of 32x2 pixels
// with two pixels to spare. Alone is one whose place in the list may matter to
// others: anything but polygons of one kind, or a change of the drawing mode.
constexpr int Columns=18,Rows=128;
Kind packet_kind(uint32_t p,unsigned words,uint32_t& mode,Box& area){
    int kind=-1;bool own_mode=false;area={32767,-32768,32767,-32768};
    for(unsigned i=0;i<words;){
        const auto command=rd(p+4+4*i),op=command>>24;
        if(!op){++i;continue;}
        if(op==0xE1){
            if(mode!=(command&0x600)){mode=command&0x600;return Alone;}
            own_mode=true;++i;continue;
        }
        const int found=op<0x20 || op>0x3F?-1:op&4?Textured:op&2?Blended:Flat;
        if(found<0 || (kind>=0 && kind!=found) || (found==Blended && !own_mode)){mode=~0u;return Alone;}
        kind=found;
        const unsigned count=op&8?4:3,stride=1+((op&4)!=0)+((op&16)!=0);
        for(unsigned v=0;v<count;++v){
            const auto at=rd(p+8+4*(i+v*stride));int x=int16_t(at),y=int16_t(at>>16);
            // Cut off by the hardware's range, so it may be anywhere beyond.
            if(x<=-1023 || x>=1022 || y<=-1023 || y>=1022){area={-32768,32767,-32768,32767};continue;}
            area={std::min(area.left,x),std::max(area.right,x),std::min(area.top,y),std::max(area.bottom,y)};
        }
        i+=1+count*stride-((op&16)!=0);
    }
    const auto tile=[](int at,int size,int tiles){return std::clamp(at/size,0,tiles-1);};
    area={tile(area.left+126,32,Columns),tile(area.right+130,32,Columns),tile(area.top-2,2,Rows),tile(area.bottom+2,2,Rows)};
    return kind<0?Alone:Kind(kind);
}
// Depth order mixes the kinds, and each change of kind costs the host more than
// the packets do. Put a packet with the last ones of its kind where nothing it
// touches was drawn since: the picture stays the same. The list keeps its
// length, so the game's time does too. The nearest cells stay as they are.
void join_packets(){
    constexpr int Nearest=16*32;
    static uint16_t drawn[Rows][Columns];std::memset(drawn,0,sizeof drawn);
    struct{uint32_t last=0;uint16_t run=0;}open[Alone];
    uint16_t run=1;Kind current=Alone;uint32_t mode=~0u;
    const auto table=rd(GP+0xCE0),stop=(table+4*(Nearest-1))&0xFFFFFF;
    auto before=table+4*4094; // past the sky
    for(auto node=rd(before)&0xFFFFFF;node && node!=stop && node!=0xFFFFFF && run<0xFFFF;node=rd(before)&0xFFFFFF){
        const auto p=0x80000000|node,word=rd(p);
        if(!(word>>24)){before=p;continue;}
        Box area;const auto kind=packet_kind(p,word>>24,mode,area);
        if(kind==Alone){++run;current=Alone;for(auto& o:open)o={};before=p;continue;}
        auto& to=open[kind];
        if(kind!=current){
            uint16_t newest=0;
            if(to.last)for(int y=area.top;y<=area.bottom;++y)for(int x=area.left;x<=area.right;++x)newest=std::max(newest,drawn[y][x]);
            if(!to.last || newest>to.run){to.run=++run;current=kind;}
        }
        if(kind==current)before=p;
        else{wr(before,(rd(before)&0xFF000000)|(word&0xFFFFFF));wr(p,(word&0xFF000000)|(rd(to.last)&0xFFFFFF));wr(to.last,(rd(to.last)&0xFF000000)|node);}
        to.last=p;
        for(int y=area.top;y<=area.bottom;++y)for(int x=area.left;x<=area.right;++x)drawn[y][x]=std::max(drawn[y][x],to.run);
    }
}
// Runs one of the game's drawers for what lies past the original distances.
void draw_beyond(CPUState* c,uint32_t pc,Pass what){
    uint32_t scratch[256];
    for(unsigned i=0;i<256;++i)scratch[i]=rd(0x1F800000+4*i);
    const auto cursor=rd(GP+0x610);
    psx_mod_set_host_gpu_draw_range(rd(GP+0x20)&1,arena_start(),ArenaBytes);
    wr(GP+0x610,arena_cursor());pass=what;
    draw_free(c,pc,c->gpr[4],c->gpr[5],c->gpr[6],c->gpr[7]);
    draw_lines();
    pass=Pass::Game;wr(scene+FarCursor,rd(GP+0x610));wr(GP+0x610,cursor);
    for(unsigned i=0;i<256;++i)wr(0x1F800000+4*i,scratch[i]);
}
bool moving_cell=false;
// A point of the ground as the camera sees it, and the edges of the picture it
// lies past: left, right, top, bottom, and behind the camera.
struct Sight{int64_t x,y,z;unsigned past;};
Sight sight(const CPUState* c,int64_t x,int64_t y,int64_t z){
    const int64_t v[3]={x,y,z};int64_t p[3];
    for(unsigned row=0;row<3;++row){
        p[row]=int64_t(int32_t(c->gte_ctrl[5+row]))*4096;
        for(unsigned col=0;col<3;++col){const auto n=row*3+col;p[row]+=int16_t(c->gte_ctrl[n/2]>>(16*(n&1)))*v[col];}
        p[row]>>=12;
    }
    // Two pixels to spare.
    const int64_t focal=c->gte_ctrl[26]&0xFFFF,side=(viewport_width()/2+margin()+2)*p[2],end=122*p[2];
    return {p[0],p[1],p[2],(p[0]*focal<-side?1u:0)|(p[0]*focal>side?2u:0)|(p[1]*focal<-end?4u:0)|(p[1]*focal>end?8u:0)|(p[2]<=0?16u:0)};
}
// The corners of a ground cell. Out of sight is a cell wholly past one edge.
struct CellView{int64_t nearest=INT64_MAX,farthest=INT64_MIN,side=0;unsigned past=31;};
CellView cell_view(const CPUState* c,uint32_t x,uint32_t z){
    const int64_t cell_x=int64_t(x)*256+int32_t(rd(0x1F800084)),cell_z=int64_t(z)*256+int32_t(rd(0x1F80008C));
    const int base_y=int16_t(rd(0x1F800088));CellView seen;
    for(unsigned i=0;i<4;++i){
        const auto p=sight(c,cell_x+(i&1?1024:0),int16_t(terrain_height(x+(i&1?4:0),z+(i&2?4:0))+base_y),cell_z+(i&2?1024:0));
        seen.nearest=std::min(seen.nearest,p.z);seen.farthest=std::max(seen.farthest,p.z);
        seen.side=std::max({seen.side,p.x<0?-p.x:p.x,p.y<0?-p.y:p.y});seen.past&=p.past;
    }
    if(!seen.past || seen.nearest>=reach/2*256)return seen; // a plain cell is two triangles between its corners
    int low=32767,high=-32768;
    for(unsigned i=0;i<25;++i){const int y=int16_t(terrain_height(x+i%5,z+i/5)+base_y);low=std::min(low,y);high=std::max(high,y);}
    for(unsigned i=0;i<8;++i)seen.past&=sight(c,cell_x+(i&1?1024:0),i&4?high:low,cell_z+(i&2?1024:0)).past;
    return seen;
}
// Terrain vertices are 16-bit offsets from the camera, which reach 127 cells.
// Draw a cell beyond that from an origin moved 128 cells towards it: the offset
// goes to the GTE's 32-bit translation instead, which gives the same picture.
// Returns true when the cell is finished.
bool draw_far_cell(CPUState* c,int64_t cell_x,int64_t cell_z){
    const auto near_by=[](int64_t v){return v>=-16384 && v<=16384-1024;};
    if(near_by(cell_x) && near_by(cell_z))return false;
    const auto side=cell_view(c,c->gpr[4],c->gpr[5]).side;
    const auto shift=[](int64_t v){return v<-32768?-32768:v+1024>32767?32768:0;};
    const int32_t sx=shift(cell_x),sz=shift(cell_z);
    const bool halve=side>32767;
    if(!sx && !sz && !halve)return false;
    const uint32_t x=rd(0x1F800084),z=rd(0x1F80008C),detail=rd(0x1F800098);
    const auto view=gte_view(c);
    for(unsigned row=0;row<3;++row){
        const auto matrix=[&](unsigned i){return int32_t(int16_t(c->gte_ctrl[i/2]>>(16*(i&1))));};
        c->gte_ctrl[5+row]+=uint32_t(matrix(row*3)*(sx/4096)+matrix(row*3+2)*(sz/4096));
    }
    wr(0x1F800084,x-uint32_t(sx));wr(0x1F80008C,z-uint32_t(sz));
    if(halve){halve_view(c);wr(0x1F800098,(detail>>1)&0x7FFF7FFF);} // both detail depths
    moving_cell=true;
    c->gpr[2]=psx_mod_call_guest(c,0x800288E0,c->gpr[31],c->gpr[4],c->gpr[5],c->gpr[6],c->gpr[7]);
    moving_cell=false;
    wr(0x1F800084,x);wr(0x1F80008C,z);wr(0x1F800098,detail);set_gte_view(c,view);
    if(halve)TALLY("v82.dd.cells_halved",1);else TALLY("v82.dd.cells_moved",1);
    psx_mod_finish_function(c);return true;
}
// The rows also ask for cells past the end of the fog and out of sight.
bool in_sight(const CellView& seen){return seen.nearest<reach*256 && seen.farthest<SortEnd*256 && !seen.past;}
// The detail of the ground ends where the fog starts, now farther away. The
// game still draws the cells in between as plain as before, at their old cost.
// What shows is a free detailed one; the plain one is blanked afterwards.
bool detailed(const CPUState* c,uint32_t x,uint32_t z){
    const auto seen=cell_view(c,x,z);
    return seen.farthest>=OriginalReach/2*256 && seen.nearest<reach/2*256 && !seen.past;
}
void blank_cell(uint32_t from,uint32_t end){
    for(auto p=from;p<end;){
        const auto words=rd(p)>>24;
        if(!words || words>12)return;
        for(unsigned i=1;i<=words;++i)wr(p+4*i,0); // as long as before, but does nothing
        p+=4*(words+1);
    }
}
// A row of ground runs from its left cell up to its right end, four units a
// cell. Cells of the wide view's padding that lie past the original distance or
// outside the picture are left to the free pass.
void trim_row(CPUState* c){
    const int first=int32_t(c->gpr[4]),last=int32_t(c->gpr[5]),row=int32_t(c->gpr[6]);
    const int base_y=int16_t(rd(0x1F800088)),half=viewport_width()/2+margin();
    const int64_t z=int64_t(row)*256+int32_t(rd(0x1F80008C))+512;
    const auto view=[&](unsigned axis,int x,int64_t y){
        int64_t sum=int64_t(int32_t(c->gte_ctrl[5+axis]))*4096;
        const int64_t v[3]={int64_t(x)*256+int32_t(rd(0x1F800084))+512,y,z};
        for(unsigned i=0;i<3;++i){const auto n=axis*3+i;sum+=int16_t(c->gte_ctrl[n/2]>>(16*(n&1)))*v[i];}
        return sum>>12;
    };
    int from=last,to=last;
    for(int x=first;x<last;x+=4){
        const int64_t y=int16_t(terrain_height(uint32_t(x),uint32_t(row))+base_y),depth=view(2,x,y),side=view(0,x,y);
        // Allow one cell, which is 1024 wide.
        if(depth>=OriginalReach*256 || (side<0?-side:side)>std::max<int64_t>(depth,0)*half/256+1024)continue;
        if(from==last)from=x;
        to=std::min(last,x+4);
    }
    c->gpr[4]=uint32_t(from);c->gpr[5]=uint32_t(to);
}
// The ground the game draws itself, by row. Written by the probe and used by
// the free pass right after it.
struct Row{int first=0,last=0;};
Row game_rows[512];
bool row_split=false,cell_refused=false;
void note_row(const CPUState* c){game_rows[c->gpr[6]>>2]={int32_t(c->gpr[4]),int32_t(c->gpr[5])};}
// Draws the cells of a row that show: those the game leaves out, and those it
// draws plain that are to be detailed.
void draw_row_rest(CPUState* c){
    const int first=int32_t(c->gpr[4]),last=int32_t(c->gpr[5]);const auto row=c->gpr[6];auto game=game_rows[row>>2];
    if(game.first>=game.last)game={first,first};
    const auto step=c->gpr[7];int from=0,to=0;
    cell_refused=false;row_split=true;
    const auto draw=[&]{if(to>from)psx_mod_call_guest(c,0x8001BE68,c->gpr[31],uint32_t(from),uint32_t(to),row,step);};
    for(int x=std::min(first,game.first);x<std::max(last,game.last);x+=4){
        const bool own=x>=game.first && x<game.last;
        if(uint32_t(x)>=2044 || !(own?detailed(c,uint32_t(x),row):in_sight(cell_view(c,uint32_t(x),row))))continue;
        if(own)TALLY("v82.dd.cells_detailed",1);
        if(x!=to){draw();from=x;}
        to=x+4;
    }
    draw();row_split=false;
    if(!cell_refused){const auto at=scene+DetailRows+(row>>7)*4;wr(at,rd(at)|1u<<(row>>2&31));}
    psx_mod_finish_function(c);
}
void draw_far_ground(CPUState* c){
    std::fill(std::begin(game_rows),std::end(game_rows),Row{});
    for(unsigned i=0;i<64;i+=4)wr(scene+DetailRows+i,0);
    draw_beyond(c,0x8001C134,Pass::Probe);
    wr(scene+FarGround,arena_cursor());
    draw_beyond(c,0x8001C134,Pass::Far);
    wr(scene+FarObjects,rd(scene+FarCursor));
}
// Whether a list holds an object the free pass may draw. The depth is never
// more than the distance; one cell to spare for rounding.
bool any_far_object(uint32_t list){
    if(!list || !ram(list))return false;
    auto node=rd(list);if(!node || !ram(node))return false;
    for(auto next=rd(node);next && ram(next);next=rd(next)){
        const auto object=rd(node+8);node=next;
        if(!object || !ram(object) || rd(object+4)&2)continue;
        const auto full=int32_t(rd(object+0x6C));
        const int64_t from=((full>0 && !rd(object+0x68)?std::min(full,OriginalObjects<<16):OriginalObjects<<16)>>8)-256;
        int64_t sum=0;
        for(unsigned i=0;i<12;i+=4){const int64_t d=(int64_t(int32_t(rd(object+0x34+i)))-int32_t(rd(GP+0xF3C+i)))>>8;sum+=d*d;}
        if(from<=0 || sum>=from*from)return true;
    }
    return false;
}
int64_t magnitude(uint32_t v){const int64_t n=int32_t(v);return n<0?-n:n;}
void fit_model(CPUState* c){
    // A model carries its own scale: the game shifts its position right by
    // 16-scale and sorts by depth shifted right by scale-7. Take one more step
    // from both, and half the rotation, until the far model fits.
    const auto at=c->gpr[5];
    const int64_t z=int32_t(rd(at+0x1C)),side=std::max(magnitude(rd(at+0x14)),magnitude(rd(at+0x18)));
    if(z<0x180000)return; // Nearer, nothing this far aside is in any view.
    const int64_t radius=int32_t(rd(c->gpr[16]+0x18));
    const bool sorted=c->gpr[20]!=16;
    for(;;){
        const auto shift=c->gpr[11];
        if(shift>=15 || (sorted && !c->gpr[20]))return;
        if(((side+radius)>>shift)<=0x7FFF && ((z+radius)>>shift)<=0xFFFF)return;
        halve_rotation(c);++c->gpr[11];if(sorted)--c->gpr[20];
        TALLY("v82.dd.model_halved",1);
    }
}
// A road type keeps its packets ready made in two rings: one per piece of a
// strip, and four per piece for a strip near enough to be split. A far strip
// gets copies in the arena, so the rings stay as the game left them.
struct RoadStrip{uint32_t type=0,ring[6]={},plain=0,stride=0;int64_t nearest=0;bool halved=false;GteView view;} strip;
void copy_words(uint32_t to,uint32_t from,uint32_t bytes){for(uint32_t i=0;i<bytes;i+=4)wr(to+i,rd(from+i));}
uint32_t strip_bytes(uint32_t road){return rd(road+0x1C)*0x34*5;}
void take_strip(CPUState* c){
    const auto road=c->gpr[4],type=rd(road+8),pieces=rd(road+0x1C);
    strip.type=type;strip.stride=psx_mod_read_half(type+0x2C)&2?0x34:0x28;
    for(unsigned i=0;i<6;++i)strip.ring[i]=rd(type+0xC+4*i); // plain, split, plain size, plain used, split size, split used
    auto to=rd(GP+0x610);
    if(strip.nearest<psx_mod_read_half(type+0x2E) && strip.ring[4]){
        const auto group=4*strip.stride,start=to;
        for(uint32_t i=0;i<pieces;++i,to+=group)copy_words(to,strip.ring[1]+(strip.ring[5]+i)%strip.ring[4]*group,group);
        wr(type+0x10,start);wr(type+0x1C,pieces+1);wr(type+0x20,0);
    }
    const auto used=int32_t(strip.ring[2])<int32_t(strip.ring[3]+pieces)?0:strip.ring[3];
    copy_words(to,strip.ring[0]+used*strip.stride,pieces*strip.stride);
    strip.plain=to;wr(type+0xC,to);wr(type+0x14,0x7FFFFFFF);wr(type+0x18,0);
}
void fit_road(CPUState* c){
    strip.nearest=int64_t(int32_t(c->gpr[2]))-(int32_t(rd(c->gpr[17]+0x18))>>8);
    const int64_t side=std::max(magnitude(c->gpr[4]),magnitude(c->gpr[3]))+(int32_t(rd(c->gpr[17]+0x18))>>8);
    if(side<=32767)return;
    strip.view=gte_view(c);strip.halved=true;halve_view(c);
    for(unsigned i=2;i<=4;++i)c->gpr[i]=uint32_t(int32_t(c->gpr[i])>>1);
    TALLY("v82.dd.road_halved",1);
}
void finish_road(CPUState* c){
    if(strip.type){
        wr(GP+0x610,strip.plain+rd(strip.type+0x18)*strip.stride);
        for(unsigned i=0;i<6;++i)wr(strip.type+0xC+4*i,strip.ring[i]);
        TALLY("v82.dd.roads_free",1);
    }
    if(strip.halved)set_gte_view(c,strip.view);
    strip.type=0;strip.halved=false;
}
// Everything ends with the terrain, and before the sorting table does.
bool within(int32_t z,uint32_t radius){
    return z<std::min(int64_t(reach)<<16,(int64_t(SortEnd)<<16)-int32_t(radius)) && room(rd(GP+0x610));
}
// Set for a comparison that skips what is farther than register 2, or not.
void decide(CPUState* c,bool draw){c->gpr[2]=draw?0x7FFFFFFFu:0x80000000u;}
bool near_object=false;
void draw_distance(CPUState* c,uint32_t pc){
    if(pc==0x80014BBC){wr(scene+FarCursor,arena_start());return;}
    if(!longer())return;
    if(pass==Pass::Game){
        // The fog moves back; the game's own ground still ends where it did.
        if(pc==0x8001C838)for(unsigned i=0;i<2;++i)c->gte_ctrl[27+i]=rd(scene+Fog+4*i);
        else if(pc==0x8001BEA4 && rd(scene+Detailed)){wr(scene+Detailed,0);blank_cell(rd(GP+0x610),c->gpr[2]);}
        return;
    }
    if(pass!=Pass::Far)return;
    const int32_t z=int32_t(c->gpr[3]);
    if(pc==0x8001C190)c->gpr[2]=uint32_t(reach);
    else if(pc==0x8001C198)c->gpr[2]=uint32_t(reach/2);
    else if(pc==0x8001C838)for(unsigned i=0;i<2;++i)wr(scene+Fog+4*i,c->gte_ctrl[27+i]);
    else if(pc==0x8002DA40){
        // Nearer than the original distance only what the game leaves out: an
        // object past its full-model distance that has no simpler model.
        const auto object=c->gpr[17];const int32_t full=int32_t(rd(object+0x6C));
        near_object=z<OriginalObjects<<16;
        decide(c,(!near_object || (full && z>full && !rd(object+0x68))) && within(z,rd(object+0x58)));
        if(!near_object)TALLY("v82.dd.object_far",1);
    }else if(pc==0x8002DBB8){
        // Past this distance the game draws a simple model, or nothing at all
        // where the object has none. Keep the full model in that case.
        if(c->gpr[2] && !rd(c->gpr[17]+0x68)){c->gpr[2]=0;TALLY("v82.dd.object_kept",1);}
    }else if(pc==0x8002DD34){if(near_object)c->gpr[3]&=~8u;} // The game draws that shadow itself.
    else if(pc==0x80022634){if(line_count<std::size(lines))lines[line_count++]=c->gpr[6];}
    else if(pc==0x80050B98){
        const int32_t depth=int32_t(c->gpr[2]);const auto road=c->gpr[17];
        const bool draw=depth>=OriginalRoads<<16 && strip_bytes(road)<=Reserve && within(depth,rd(road+0x18));
        c->gpr[2]=draw?0:0x7FFFFFFF;
    }
    else if(pc==0x80050BC8)fit_road(c);
    else if(pc==0x80050BDC)finish_road(c);
    else if(pc==0x80050824)decide(c,z>=OriginalRoads<<16 && within(z,rd(rd(c->gpr[16]+0x18)+0x18)));
}
// The ground outline is worked out in 32 bits, which a wide or long view
// overflows: whole rows of ground then go missing. Repeat those steps in 64
// bits. Returns true when the address is one of them.
bool exact_outline(CPUState* c,uint32_t pc){
    const auto divide=[&](int64_t a,int64_t b,int64_t by,unsigned number,unsigned divisor){
        if(!by || !outside_s32(a*b))return;
        c->gpr[number]=uint32_t(a*b/by);c->gpr[divisor]=1;TALLY("v82.ws.outline_corrected",1);
    };
    const auto at=[&](uint32_t p){return int64_t(int32_t(rd(p)));};
    if(pc==0x8001C414 || pc==0x8001C450 || pc==0x8001C4C8 || pc==0x8001C504){
        const auto from=c->gpr[7],to=c->gpr[6],part=pc==0x8001C414 || pc==0x8001C4C8?0u:8u;
        const int64_t height=int32_t(c->gpr[pc<0x8001C4C8?12:11]);
        divide(at(to+part)-at(from+part),height-at(from+4),at(to+4)-at(from+4),3,2);return true;
    }
    if(pc==0x8001C050){
        divide(at(c->gpr[7]+8*c->gpr[18])-int32_t(c->gpr[20]),int32_t(c->gpr[3]),int32_t(c->gpr[4]),2,4);return true;
    }
    if(pc==0x8001C078){
        divide(at(c->gpr[19])-int32_t(c->gpr[21]),int64_t(int32_t(c->gpr[17]))-int32_t(c->gpr[9]),int32_t(c->gpr[2]),3,2);return true;
    }
    if(pc==0x8001C620){
        const int64_t a=int64_t(int32_t(c->gpr[3]))*(int64_t(int32_t(c->gpr[10]))-int32_t(c->gpr[19]));
        const int64_t b=int64_t(int32_t(c->gpr[2]))*int32_t(c->gpr[8]),turn=a-b;
        if(outside_s32(turn) || outside_s32(a) || outside_s32(b)){ // Only its sign is used.
            c->gpr[4]=turn<0?uint32_t(-1):turn>0;c->gpr[16]=0;TALLY("v82.ws.outline_corrected",1);
        }
        return true;
    }
    if(pc==0x8001C76C){
        const int count=int32_t(c->gpr[7]);
        if(count>=1 && count<16){
            const auto last=c->gpr[9]+count*8,prev=last-8;
            const int64_t a=(at(last)-at(prev))*(int64_t(int32_t(c->gpr[11]))-at(last+4));
            const int64_t b=(at(last+4)-at(prev+4))*(int64_t(int32_t(c->gpr[10]))-at(last));
            if(outside_s32(a) || outside_s32(b)){
                c->gpr[4]=a<b?0u:1u;c->gpr[3]=a<b;TALLY("v82.ws.outline_corrected",1);
            }
        }
        return true;
    }
    return false;
}
void instruction(CPUState* c,uint32_t pc){
    if(c->gpr[28]!=GP || (pc==0x8001BEA4 && pass!=Pass::Game))return;
    if(extended() && scene)draw_distance(c,pc);
    if(!renderer_enabled() && pass==Pass::Game)return;
    if(world()){
        if(pc==0x80022124){fit_model(c);return;}
        if(exact_outline(c,pc))return;
    }
    const auto m=margin();
    const bool roads=pc==0x8004FC80 || pc==0x800503DC;
    if(roads && strip.halved)c->gpr[9]*=2; // Sum of four depths; sets only the sorting slot.
    if(pc==0x80014B60){
        const auto b=rd(GP+0x20)&1,base=Pool+b*PoolBytes,cur=c->gpr[3];
        if(cur>=base&&cur<=base+PoolBytes)c->gpr[3]=0x80074A68+(b<<17)+(cur-base);
    }else if(pc==0x80014BBC){if(big_arena())c->gpr[2]=Pool+(rd(GP+0x20)&1)*PoolBytes;}
    else if(pc==0x80014BD8){if(big_arena())c->gpr[3]=Pool+((rd(GP+0x20)&1)+1)*PoolBytes;}
    else if(pc==0x8001CE14){if(m)tag_chain(sky_slot,sky_head,true);sky_slot=0;}
    else if(pc==0x8002E2E0){
        // The native test wraps positions more than 128 cells away.
        const auto exact=scene?rd(scene+ObjectSeen):0;
        if(!exact)return;
        wr(scene+ObjectSeen,0);const bool seen=exact==2;
        if((c->gpr[3]!=0)!=seen){c->gpr[3]=seen;TALLY("v82.ws.object_plane_corrected",1);}
    }
    else if(m && battle_view()){
        if(widen_subdivision(c,pc,m))return;
        // Both copies die at the test: a0 holds the strip's left end, v1 its right.
        if(roads){
            if(int32_t(c->gpr[4])>=320 && int32_t(c->gpr[4])<320+m)TALLY("v82.ws.road_reveal_right",1);
            c->gpr[4]-=m;return;
        }
        if(pc==0x8004FC98 || pc==0x800503F4){
            if(int32_t(c->gpr[3])<0 && int32_t(c->gpr[3])>=-m)TALLY("v82.ws.road_reveal_left",1);
            c->gpr[3]+=m;return;
        }
        if(pc==0x80015FB0 && world() && int(c->gpr[13])==viewport_width()){
            water_base_start=c->gpr[8];water_base_margin=m;c->gpr[13]+=2*m;
            TALLY("v82.ws.water_base_widened",1);return;
        }
        if(pc==0x8001665C){finish_water_base(c->gpr[8]);return;}
        if(pc==0x800166BC && world() && int(c->gpr[23])==viewport_width()){
            c->gpr[23]+=2*m;TALLY("v82.ws.water_surface_widened",1);return;
        }
        if(pc==0x80016DD8 && world()){
            const int64_t dx=int64_t(int32_t(rd(c->gpr[29]+0x68)))-int32_t(c->gpr[14]);
            const int64_t dz=int64_t(int32_t(rd(c->gpr[29]+0x6C)))-int32_t(rd(c->gpr[29]+0xA0));
            TALLY("v82.ws.water_grid_samples",1);
            if(dx>=32 || dz>=32)TALLY("v82.ws.water_grid_needs_split",1);
            plan_water_grid(c);
            return;
        }
        if(pc==0x80016FE8 && world()){c->gpr[5]+=m;return;}
        if(pc==0x80016FF4 && world()){c->gpr[2]=int32_t(c->gpr[5])<=viewport_width()+2*m;return;}

        if(pc==0x8001C250 && c->gpr[2]==uint32_t(viewport_width())){c->gpr[2]+=2*m;TALLY("v82.ws.terrain_widened",1);}
        else if(pc==0x8001C304){
            // The native corner at sp+D0 stores S4/S3 as signed halfwords.
            // At 32:9, range 80 and focal 256, X is 34160: truncation turns
            // the right ray negative and reverses the traversal polygon.
            // Preserve the native transform/side effects, then correct its
            // three 32-bit output coordinates using the untruncated corner.
            const int32_t x=int32_t(c->gpr[20]),y=int32_t(c->gpr[19]);
            TALLY("v82.ws.ray_samples",1);
            TALLY("v82.ws.ray_half_x_total",uint32_t(x));
            if(x>32767 || y>32767){
                const unsigned corner=c->gpr[17]-1;
                // The terrain wrapper moves SP into the 1KiB scratchpad.
                const auto output=c->gpr[5]&0x1FFFFFFF;
                if(corner>=4 || (output&3) || !((output<=0x7FFFF4) ||
                    (output>=0x1F800000 && output<=0x1F8003F4))){
                    TALLY("v82.ws.ray_output_rejected",1);return;
                }
                const int32_t v[3]={(corner&1)?x:-x,(corner&2)?y:-y,
                    int16_t(psx_mod_read_half(GP+0xDB4))*256};
                for(unsigned row=0;row<3;++row){
                    int64_t sum=int64_t(int32_t(c->gte_ctrl[5+row]))*4096;
                    for(unsigned col=0;col<3;++col){
                        unsigned i=row*3+col;
                        sum+=int64_t(int16_t(c->gte_ctrl[i/2]>>(16*(i&1))))*v[col];
                    }
                    wr(c->gpr[5]+row*4,uint32_t(sum>>12));
                }
                TALLY("v82.ws.ray_overflow_corrected",1);
            }
        }
        else if(pc==0x8002E024 && c->gpr[3]==uint32_t(viewport_width())){c->gpr[3]+=2*m;TALLY("v82.ws.objects_widened",1);}
        else if(pc==0x80029320){for(unsigned i=8;i<=10;++i)c->gpr[i]+=m;}
        else if(pc==0x80029338){c->gpr[11]+=m;}
        else if(pc==0x80029344){
            const unsigned offsets[]={8,0x28,0xA8,0xC8};
            for(unsigned i=0;i<4;++i)c->gpr[8+i]=int16_t(psx_mod_read_half(c->gpr[7]+offsets[i]))+m;
            c->gpr[1]+=2*m;
        }
    }
}
constexpr Site functions[]={
    {0x80016664,0x27BDFF38},
    {0x8001C134,0x3C011F80,Both},{0x8001BE68,0x27BDFFF0,Both},{0x800288E0,0x23BDFFF0,Both},
    {0x8002E22C,0x00A03021,Both},
    {0x80030B24,0x27BDFFF8,Far},{0x80050B38,0x27BDFFD8,Far},{0x8004F804,0x3C011F80,Far}, // object list, roads, road strip
    {0x8001D414,0x3C02800C,Far}, // lamp of a model, about to get a glow
    {0x8001C910,0x27BDFFA8},{0x80037A00,0x27BDFFB8},{0x8003827C,0x27BDFFE8,Both},
};
void entry(CPUState* c,uint32_t pc){
    if(!(renderer_enabled() || extended())||c->gpr[28]!=GP)return;
    const auto guard=std::find_if(std::begin(functions),std::end(functions),[=](auto s){return s.pc==pc;});
    if(guard==std::end(functions)||rd(pc)!=guard->word)return;
    const bool game=pass==Pass::Game,cell=pc==0x800288E0; // wide is of no matter to a cell of a free pass
    const bool wide=(game || !cell) && margin() && battle_view();
    if(pc==0x8001C134 && game && scene)wr(scene+Drawn,rd(scene+Clock)+1);
    if(pc==0x8001C134 || pc==0x80030B24 || pc==0x80050B38){
        if(!game)return;
        if(longer()){
            if(pc==0x8001C134)draw_far_ground(c);
            else if(pc==0x80050B38 || any_far_object(c->gpr[4]))draw_beyond(c,pc,Pass::Far);
        }
    }
    // The player's instruments, after the whole scene.
    if(pc==0x8003827C && game && longer() && rd(scene+FarObjects)){sort_far_packets();join_packets();}
    if(pc==0x8001D414){
        // The game looks in the next frame which lamps can be seen, and draws
        // their glow. That takes its time, so far lamps do without one.
        if(pass==Pass::Far)psx_mod_finish_function(c);
        return;
    }
    if(pc==0x8004F804){if(pass==Pass::Far)take_strip(c);return;}
    if(moving_cell || (row_split && pc==0x8001BE68))return;
    if(cell && game && longer() && c->gpr[4]<2044 && c->gpr[5]<2044){
        const auto row=c->gpr[5];
        if(rd(scene+DetailRows+(row>>7)*4)>>(row>>2&31)&1 && detailed(c,c->gpr[4],row))wr(scene+Detailed,1);
    }
    if(!wide && game)return;
    if(pc==0x80016664){if(world())render_water_grids(c);return;}
    if(pc==0x8002E22C){
        const auto p=c->gpr[4];
        if(!scene)return;
        wr(scene+ObjectSeen,0);
        if(!ram(p) || (p&0x1FFFFFFF)>0x7FFFF4)return;
        const int64_t v[]={
            (int64_t(int32_t(rd(p)))-int32_t(rd(GP+0xF3C)))>>8,
            (int64_t(int32_t(rd(p+4)))-int32_t(rd(GP+0xF40)))>>8,
            (int64_t(int32_t(rd(p+8)))-int32_t(rd(GP+0xF44)))>>8};
        bool seen=true;
        for(unsigned row=0;row<3;++row){
            int64_t sum=0;
            for(unsigned col=0;col<3;++col)sum+=int16_t(psx_mod_read_half(GP+0xFD8+(row*3+col)*2))*v[col];
            seen=seen && (sum>>12)<(int32_t(c->gpr[5])>>8);
        }
        if(v[0]<-32768 || v[0]>32767 || v[1]<-32768 || v[1]>32767 || v[2]<-32768 || v[2]>32767)
            TALLY("v82.ws.object_input_wrap",1);
        wr(scene+ObjectSeen,seen?2:1);
    }else if(pc==0x8001C134){
        // The first gameplay frame follows a native menu/loading frame. Move
        // only subsequent allocations; any already-linked native packets stay
        // valid until submission. Movies and selectors also use 320px modes,
        // so display width alone is not a sufficient lifetime gate.
        const auto b=rd(GP+0x20)&1,native=0x80074A68+(b<<17),cur=rd(GP+0x610);
        if(big_arena() && cur>=native && cur<native+0x20000){
            wr(GP+0x610,Pool+b*PoolBytes+(cur-native));
            wr(GP+0xCDC,Pool+(b+1)*PoolBytes);
        }
    }else if(pc==0x8001BE68){
        // Preserve the native grid's four-sample step and all four cell corners.
        const int first=int32_t(c->gpr[4]),last=int32_t(c->gpr[5]),row=int32_t(c->gpr[6]);
        const bool ground=last>first && row>=0 && row<2044;
        if(game){
            TALLY("v82.ws.terrain_rows",1);
            if(last<=first)TALLY("v82.ws.terrain_empty_rows",1);
        }
        if(ground && wide){
            c->gpr[4]=uint32_t(std::max(0,first-16));c->gpr[5]=uint32_t(std::min(2044,last+16));
            if(pass!=Pass::Far && longer())trim_row(c);
        }
        if(game)return;
        if(ground && pass==Pass::Far){draw_row_rest(c);return;}
        if(ground)note_row(c);
        psx_mod_finish_function(c);
    }else if(cell){
        TALLY("v82.ws.terrain_cells",1);
        const int64_t cell_x=int64_t(c->gpr[4])*256+int32_t(rd(0x1F800084));
        const int64_t cell_z=int64_t(c->gpr[5])*256+int32_t(rd(0x1F80008C));
        // A single4x4 terrain cell can subdivide into bounded native packets.
        // Keep an8KiB reserve before the next cell; count any capacity shortfall.
        const auto base=!game?arena_start():big_arena()?Pool+(rd(GP+0x20)&1)*PoolBytes:0x80074A68+((rd(GP+0x20)&1)<<17),cur=c->gpr[6];
        if(c->gpr[4]>=2044 || c->gpr[5]>=2044 || cur<base || cur>base+(!game?ArenaBytes:big_arena()?PoolBytes:0x20000)-8192){
            c->gpr[2]=cur;psx_mod_finish_function(c);TALLY("v82.ws.terrain_budget_reject",1);cell_refused=true;
        }else if(draw_far_cell(c,cell_x,cell_z))return;
    }else if(pc==0x8001C910){sky_slot=rd(GP+0xCE0)+0x3FFC;sky_head=rd(sky_slot)&0xFFFFFF;}
    else if(pc==0x80037A00){hud_slot=c->gpr[6];hud_head=rd(hud_slot)&0xFFFFFF;hud_mode=c->gpr[5];}
    else if(pc==0x8003827C){
        if(hud_slot==c->gpr[6]){
            // 37A00 selects its 48-byte HUD layout with A1: modes 0/1 are
            // the full-width gameplay layouts. Keep every emitted piece at
            // the left with its authored offsets, rather than anchoring each
            // backing panel separately. Other players/layouts retain their
            // existing policy; compact vertical-split modes 4/5 stay together.
            const bool full_hud=!psx_netplay_active() && viewport_width()==320 &&
                hud_mode<=1 && world();
            tag_chain(hud_slot,hud_head,false,full_hud || hud_mode==4 || hud_mode==5);
        }
        hud_slot=0;
    }
}
// Runs before every plan, also one without these mods, so nothing of an
// earlier session reaches a match in which the other player never had them.
void reset(){
    enabled=false;reach=OriginalReach;cull_margin=0;scene=0;
    sky_slot=hud_slot=hud_mode=0;water_base_start=0;water_base_margin=0;water_grid={};
    pass=Pass::Game;arena=0;line_count=0;moving_cell=row_split=near_object=false;strip={};
}
bool start_memory(){
    if(!scene && !(scene=psx_mod_alloc_guest_memory(SceneBytes,4)))return false;
    psx_mod_set_world_scene_predicate(world);return true;
}
bool start_scene(){return psx_mod_set_main_ram_8mb(1) && start_memory();}
void activate_wide(){
    if(!start_scene())return;
    char view[16]="Fit";
    if(!psx_mod_option_value("v82.enhancement.widescreen","widescreen","aspect",view,sizeof(view)))std::strcpy(view,"Fit");
    const unsigned n=!std::strcmp(view,"32:9")?32:!std::strcmp(view,"21:9")?21:16;
    cull_margin=!std::strcmp(view,"Fit")?267:(240*n/9-320+1)/2;
    psx_mod_set_fixed_display_aspect(n,9);
    if(!std::strcmp(view,"Fit"))psx_mod_set_adaptive_display_aspect(32,9);
    enabled=true;
}
void activate_far(){
    if(start_memory() && (arena=psx_mod_alloc_gpu_dma_memory(2*ArenaBytes,16)))reach=FarReach;
}
// The mod that runs the hooks both need, and keeps the scene clock.
bool wide_leads(){return enabled;}
bool far_leads(){return !enabled && extended();}
bool net_leads(){return !enabled && !extended() && psx_netplay_active();}
template<bool (*Runs)()> void run_instruction(CPUState* c,uint32_t pc){if(Runs())instruction(c,pc);}
template<bool (*Runs)()> void run_entry(CPUState* c,uint32_t pc){if(Runs())entry(c,pc);}
template<bool (*Runs)()> void run_vblank(){if(Runs())vblank();}
template<bool (*Runs)()> void register_hooks(const char* plugin,Use use){
    for(const auto& s:instructions)if(s.use==use)psx_mod_register_instruction_plugin(plugin,s.pc,s.word,run_instruction<Runs>);
    for(const auto& s:functions)if(s.use==use)psx_mod_register_function_entry_plugin(plugin,s.pc,run_entry<Runs>);
}
bool net_wide(){return !enabled && psx_netplay_active();}
PSX_MOD_CONSTRUCTOR(register_widescreen){
    psx_mod_register_session_reset_plugin(Widescreen,reset);
    psx_mod_register_activation_plugin(Widescreen,activate_wide);
    psx_mod_register_vblank_plugin(Widescreen,run_vblank<wide_leads>);
    register_hooks<wide_leads>(Widescreen,Wide);
    register_hooks<wide_leads>(Widescreen,Both);

    psx_mod_register_activation_plugin(Distance,activate_far);
    psx_mod_register_vblank_plugin(Distance,run_vblank<far_leads>);
    register_hooks<extended>(Distance,Far);
    register_hooks<far_leads>(Distance,Both);

    // The fixed netplay renderer must also work when offline widescreen is off.
    psx_mod_register_activation_plugin(NetView,[]{start_scene();});
    psx_mod_register_vblank_plugin(NetView,run_vblank<net_leads>);
    register_hooks<net_wide>(NetView,Wide);
    register_hooks<net_leads>(NetView,Both);
}
}
