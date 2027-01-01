#include <vector>
#include "enhancement_runtime.h"
#include "../src/mods/v82_widescreen_plugin.cpp"
#include <cmath>
#include <cstdlib>
static std::vector<std::pair<uint32_t,int>> hud_tags;
static std::vector<uint32_t> sky_tags;
extern "C" {
uint32_t psx_mod_alloc_guest_memory(uint32_t size,uint32_t){for(unsigned i=0;i<size;++i)psx_mod_write_byte(0x80700000+i,0);return 0x80700000;}
uint32_t g_psx_icache_tv[1024];
static uint32_t host_start[2]={},host_bytes[2]={};
uint32_t psx_mod_alloc_gpu_dma_memory(uint32_t size,uint32_t){check(size==2*ArenaBytes,"arena size");return 0x80300000;}
int psx_mod_set_host_gpu_draw_range(unsigned slot,uint32_t start,uint32_t bytes){host_start[slot]=start;host_bytes[slot]=bytes;return 1;}
static void (*dispatched)(CPUState*,uint32_t)=nullptr;
static unsigned free_calls=0;
struct Registers{ // as the engine does around a guest call
    uint32_t* at;uint32_t kept[32];
    explicit Registers(uint32_t* r):at(r){std::copy_n(r,32,kept);}
    ~Registers(){std::copy_n(kept,32,at);}
};
uint32_t psx_mod_call_guest(CPUState* c,uint32_t pc,uint32_t,uint32_t a0,uint32_t a1,uint32_t a2,uint32_t a3){
    const Registers saved(c->gpr);c->gpr[4]=a0;c->gpr[5]=a1;c->gpr[6]=a2;c->gpr[7]=a3;
    check(dispatched!=nullptr,"unexpected guest call");dispatched(c,pc);return 0x1234;
}
uint32_t psx_mod_call_guest_uncharged(CPUState* c,uint32_t pc,uint32_t,uint32_t a0,uint32_t a1,uint32_t a2,uint32_t a3,uint32_t,int*){
    const Registers saved(c->gpr);c->gpr[4]=a0;c->gpr[5]=a1;c->gpr[6]=a2;c->gpr[7]=a3;
    ++free_calls;entry(c,pc);check(dispatched!=nullptr,"unexpected free guest call");dispatched(c,pc);return 0x1234;
}
void psx_dispatch_call(CPUState* c,uint32_t pc,uint32_t){check(dispatched!=nullptr,"unexpected guest call in widescreen unit test");dispatched(c,pc);}
void gpu_ws_tag_hud_prim(uint32_t p,int edge){hud_tags.emplace_back(p,edge);}
void gpu_ws_tag_background_prim(uint32_t p){sky_tags.push_back(p);}
}
// What the GTE makes of a point: sideways place on screen, and depth.
struct Seen{double x,y;int64_t depth;bool fits;};
static Seen project(const CPUState& c,const int64_t (&v)[3]){
    int64_t p[3];
    for(unsigned row=0;row<3;++row){
        p[row]=int64_t(int32_t(c.gte_ctrl[5+row]))*4096;
        for(unsigned col=0;col<3;++col){const auto n=row*3+col;p[row]+=int16_t(c.gte_ctrl[n/2]>>(16*(n&1)))*v[col];}
        p[row]>>=12;
    }
    const auto fits=[](int64_t n){return n>=-32768 && n<=32767;};
    return {256.0*p[0]/p[2],256.0*p[1]/p[2],p[2],fits(p[0]) && fits(p[1]) && p[2]>0 && p[2]<=65535};
}
static void turn_camera(CPUState& c,double degrees){
    const double a=degrees*3.14159265358979/180;
    const auto s=uint16_t(int16_t(std::lround(4096*std::sin(a)))),k=uint16_t(int16_t(std::lround(4096*std::cos(a))));
    c.gte_ctrl[0]=k;c.gte_ctrl[1]=uint32_t(uint16_t(-int16_t(s)));c.gte_ctrl[2]=4096;c.gte_ctrl[3]=s;c.gte_ctrl[4]=k;
    c.gte_ctrl[5]=c.gte_ctrl[6]=c.gte_ctrl[7]=0;c.gte_ctrl[27]=uint32_t(-30720);c.gte_ctrl[26]=0x100;c.gte_ctrl[29]=0x155;c.gte_ctrl[30]=0x100;
}
static unsigned cells_drawn=0,cells_halved=0;
static int64_t corner_x=0,corner_z=0;
static CPUState outside_cell;
static void check_cell(CPUState* c,uint32_t pc){
    check(pc==0x800288E0,"far cell runs the game's own drawer");++cells_drawn;
    const int64_t half=c->gte_ctrl[30]==0x200?2:1;cells_halved+=half==2;
    for(unsigned i=0;i<4;++i){
        const int64_t right=int64_t(c->gpr[4])*256+int32_t(rd(0x1F800084))+(i&1?1024:0);
        const int64_t ahead=int64_t(c->gpr[5])*256+int32_t(rd(0x1F80008C))+(i&2?1024:0);
        check(right>=-32768 && right<=32767 && ahead>=-32768 && ahead<=32767,"far cell vertices fit 16 bits");
        const Seen now=project(*c,{right,0,ahead});
        const Seen want=project(outside_cell,{corner_x+(i&1?1024:0),0,corner_z+(i&2?1024:0)});
        check(now.fits,"far cell stays inside the GTE's range");
        check(std::abs(now.x-want.x)<0.25,"far cell keeps its place on screen");
        check(std::abs(now.depth*half-want.depth)<=8,"far cell keeps its depth");
    }
    check(rd(0x1F800098)==(half==2?0x00800040u:0x01000080u),"detail depths follow the scale");
    check(int32_t(c->gte_ctrl[27])==(half==2?-15360:-30720),"fog follows the scale");
}
// Every combination of the two mods and a match: each hook runs once if a mod
// that needs it is on, and not at all otherwise.
static void test_owners(){
    CPUState c{};c.gpr[28]=GP;c.gpr[31]=0x80010000;
    display_width=320;wr(GP+0xEDC,320);
    const auto runs=[](PSXModFunctionEntryCallback f){
        if(f==run_instruction<wide_leads> || f==run_entry<wide_leads>)return wide_leads();
        if(f==run_instruction<far_leads> || f==run_entry<far_leads>)return far_leads();
        if(f==run_instruction<net_leads> || f==run_entry<net_leads>)return net_leads();
        if(f==run_instruction<net_wide> || f==run_entry<net_wide>)return net_wide();
        check(f==run_instruction<extended> || f==run_entry<extended>,"every hook has a known owner");return extended();
    };
    dispatched=[](CPUState*,uint32_t){};
    for(unsigned on=0;on<16;++on){
        const bool wide=on&1,far_view=on&2,match=on&4,far_first=on&8;
        reset();netplay_active=match;option="21:9";aspect_n=0;
        start_scene();if(far_first && far_view)activate_far();if(wide)activate_wide();if(!far_first && far_view)activate_far();
        check(enabled==wide && extended()==far_view && reach==(far_view?120:80),"each mod sets only its own part");
        check((aspect_n!=0)==wide && (margin()!=0)==wide,"the distance alone keeps the 4:3 view");
        const auto active=[&](const std::string& plugin){return plugin==NetView || (plugin==Widescreen && wide) || (plugin==Distance && far_view);};
        const auto count=[&](uint32_t pc,uint32_t word){
            unsigned n=0;for(const auto& h:hooks())n+=h.pc==pc && h.word==word && active(h.plugin) && runs(h.run);return n;
        };
        const auto wanted=[&](Use use){return unsigned(use==Wide?wide || match:use==Far?far_view:wide || far_view || match);};
        for(const auto& s:instructions)check(count(s.pc,s.word)==wanted(s.use),"an instruction hook runs once where it is needed");
        for(const auto& s:functions)check(count(s.pc,0)==wanted(s.use),"a function hook runs once where it is needed");
        const auto before=rd(scene+Clock);for(const auto& h:vblank_hooks())if(active(h.plugin))h.run();
        check(rd(scene+Clock)-before==wanted(Both),"the scene clock counts each VBlank once");
        // Through the registered hooks, as the engine runs them.
        const auto run=[&](uint32_t pc){for(const auto& h:hooks())if(h.pc==pc && active(h.plugin))h.run(&c,pc);};
        run(0x8001C134);check(world()==int(wanted(Both)),"any of them finds the battle");
        c.gpr[2]=80;run(0x8001C190);check(c.gpr[2]==80,"the game's own ground ends where it did");
        pass=Pass::Far;run(0x8001C190);pass=Pass::Game;check(c.gpr[2]==(far_view?120u:80u),"only the distance mod draws farther");
        c.gpr[2]=320;run(0x8001C250);check((c.gpr[2]!=320)==wide,"only Widescreen widens the picture");
    }
    reset();netplay_active=0;option="Fit";dispatched=nullptr;
}
static void test_distance(){
    display_width=320;
    CPUState c{};c.gpr[28]=GP;c.gpr[31]=0x80010000;
    const auto start=[&](const char* view,bool far_view){ // no view: Widescreen off
        const auto was=dispatched;dispatched=[](CPUState*,uint32_t){};
        reset();if(view){option=view;activate_wide();}if(far_view)activate_far();wr(GP+0xEDC,320);entry(&c,0x8001C134);dispatched=was;
    };
    const auto at=[&](uint32_t pc,unsigned number,uint32_t value){c.gpr[number]=value;instruction(&c,pc);return c.gpr[number];};
    const auto far_at=[&](uint32_t pc,unsigned number,uint32_t value){pass=Pass::Far;at(pc,number,value);pass=Pass::Game;return c.gpr[number];};
    start("21:9",false);vblank();
    check(at(0x8001C190,2,80)==80 && at(0x8001C198,2,40)==40,"Widescreen alone keeps terrain and fog");
    c.gpr[17]=0x80050000;wr(0x80050058,0x8000);wr(0x80050068,0);c.gpr[3]=70<<16;
    check(at(0x8002DA40,2,0x3FFFFF)==0x3FFFFF && at(0x8002DBB8,2,1)==1,"Widescreen alone keeps object distances");
    start(nullptr,true);vblank();
    check(far_at(0x8001C190,2,80)==FarReach && at(0x8001C250,2,320)==320 && at(0x8002E024,3,320)==320,"4:3 sees farther, not wider");
    for(unsigned parity=0;parity<2;++parity){
        wr(GP+0x20,parity);wr(GP+0x610,0x80074A68+(parity<<17)+64);
        check(at(0x80014BBC,2,7)==7 && at(0x80014BD8,3,7)==7 && at(0x80014B60,3,Pool)==Pool,"4:3 keeps the game's packet memory");
        check(rd(scene+FarCursor)==arena+parity*ArenaBytes,"the far packets start over with each picture");
        dispatched=[](CPUState* r,uint32_t pc){
            if(pass!=Pass::Far)return;
            check(pc==0x8001C134 && rd(GP+0x610)==arena_start(),"far packets have memory of their own");
            wr(GP+0x610,rd(GP+0x610)+400);wr(0x1F800084,1);wr(0x1F8003F0,2);
            r->gte_ctrl[5]=3;r->gte_data[9]=4;g_psx_icache_tv[7]=5;
        };
        wr(0x1F800084,77);wr(0x1F8003F0,78);g_psx_icache_tv[7]=79;c.gte_ctrl[5]=80;c.gte_data[9]=81;
        free_calls=0;entry(&c,0x8001C134);
        check(free_calls==2 && rd(GP+0x610)==0x80074A68+(parity<<17)+64 && rd(scene+FarCursor)==arena_start()+400,"the game's packets follow their own course");
        check(rd(0x1F800084)==77 && rd(0x1F8003F0)==78 && g_psx_icache_tv[7]==79 && c.gte_ctrl[5]==80 && c.gte_data[9]==81,"a free pass leaves no trace");
        check(host_start[parity]==arena_start() && host_bytes[parity]==ArenaBytes,"reading far packets takes no time");
        dispatched=nullptr;
    }
    // The game's own passes at 4:3: no hook changes what it decides.
    for(const auto& site:instructions)if(site.pc!=0x8001C838){
        for(unsigned i=0;i<32;++i)c.gpr[i]=0x80050000+i*0x100;
        c.gpr[28]=GP;const auto before=c;instruction(&c,site.pc);
        check(!std::memcmp(before.gpr,c.gpr,sizeof(c.gpr)) && !std::memcmp(before.gte_ctrl,c.gte_ctrl,sizeof(c.gte_ctrl)),"4:3 leaves the game's own drawing alone");
    }
    wr(GP+0x31,(rd(GP+0x31)&~0xFFu)|6);free_calls=0;entry(&c,0x8001C134);check(!free_calls && far_at(0x8001C190,2,80)==80,"more than two views keep their distances");
    wr(GP+0x31,rd(GP+0x31)&~0xFFu);c.gpr[31]=0x80010000;
    sky_tags.clear();hud_tags.clear();entry(&c,0x8001C910);instruction(&c,0x8001CE14);entry(&c,0x80037A00);entry(&c,0x8003827C);
    check(sky_tags.empty() && hud_tags.empty(),"4:3 leaves sky and HUD alone");
    start("21:9",true);vblank();
    check(far_at(0x8001C190,2,80)==FarReach && far_at(0x8001C198,2,40)==FarReach/2,"terrain and fog end farther away");
    c.gte_ctrl[27]=111;c.gte_ctrl[28]=222;far_at(0x8001C838,2,0);c.gte_ctrl[27]=c.gte_ctrl[28]=0;
    at(0x8001C838,2,0);check(c.gte_ctrl[27]==111 && c.gte_ctrl[28]==222,"near ground fades with the longer view's fog");
    // Each test compares register 2 with a distance: does it skip what lies there?
    wr(GP+0x20,0);wr(GP+0x610,arena);c.gpr[17]=0x80050000;c.gpr[16]=0x80050100;wr(0x80050118,0x80050200);wr(0x80050218,1<<16);
    const auto object=[&](int cells){c.gpr[3]=uint32_t(cells<<16);return !(int32_t(far_at(0x8002DA40,2,0x3FFFFF))<(cells<<16));};
    const auto junction=[&](int cells){c.gpr[3]=uint32_t(cells<<16);return !(int32_t(far_at(0x80050824,2,0x1FFFFF))<(cells<<16));};
    const auto road=[&](int cells){return !(0x1FFFFF<int32_t(far_at(0x80050B98,2,uint32_t(cells<<16))));};
    wr(0x80050058,0x8000);wr(0x8005006C,0);wr(0x80050068,0);
    for(int cells:{1,40,63,121})check(!object(cells),"the free pass leaves near objects to the game, and draws none past the terrain");
    for(int cells:{64,70,119})check(object(cells) && at(0x8002DBB8,2,0)==0,"object drawn up to the end of the terrain");
    far_at(0x8002DD34,3,8);check(c.gpr[3]==8,"a far object has its shadow");
    wr(0x80050058,20<<16);check(object(105) && !object(107),"a large object stays inside the sorting table");wr(0x80050058,0x8000);
    wr(0x8005006C,30<<16);
    check(object(40) && far_at(0x8002DBB8,2,1)==0,"an object with no simple model keeps its full one");
    check(far_at(0x8002DD34,3,0x1008)==0x1000,"and only one shadow");
    check(!object(29),"where the game draws it, it is not drawn again");
    wr(0x80050068,0x80060000);check(!object(40) && object(70) && far_at(0x8002DBB8,2,1)==1,"a simple model is still used where there is one");
    wr(0x80050018,1<<16);wr(0x8005001C,8);
    for(int cells:{10,31,121})check(!road(cells) && !junction(cells),"near roads are left to the game, and far ones end with the terrain");
    for(int cells:{32,60,118})check(road(cells) && junction(cells),"roads drawn up to the end of the terrain");
    wr(GP+0x610,arena+ArenaBytes-Reserve+4);check(!object(70) && !road(60) && !junction(60),"far drawing stops before its memory is full");
    for(int i=0;i<13;++i)vblank();
    check(far_at(0x8001C190,2,80)==80,"menus keep their view");
    // Everything that decides what is drawn comes back with guest memory.
    dispatched=[](CPUState*,uint32_t){};entry(&c,0x8001C134);dispatched=nullptr;vblank();static auto saved=memory;
    for(int i=0;i<40;++i)vblank();
    check(!world(),"scene ends");memory=saved;
    for(int i=0;i<11;++i){vblank();check(world(),"a restored battle repeats the same frames");}
    vblank();vblank();check(!world(),"and ends on the same frame");

    // Terrain: every cell the widest view can ask for, all around the camera.
    start("32:9",true);pass=Pass::Far;wr(GP+0x20,0);wr(0x1F800088,0);wr(0x1F800098,0x01000080);
    for(unsigned i=0;i<1024;++i)wr(0x800B93F0+0x80+4*i,0x80600000); // flat ground at height 0
    dispatched=check_cell;unsigned asked=0,kept=0;
    for(int degrees=0;degrees<360;degrees+=15){
        turn_camera(c,degrees);outside_cell=c;
        for(int cx=-240;cx<240;cx+=12)for(int cz=-240;cz<240;cz+=12){
            corner_x=cx*256+77;corner_z=cz*256-33;
            const Seen middle=project(c,{corner_x+512,0,corner_z+512});
            if(middle.depth<1024 || std::abs(middle.x)>427)continue;
            ++asked;c.gpr[4]=uint32_t(1000+cx);c.gpr[5]=uint32_t(1000+cz);c.gpr[6]=arena;c.gpr[2]=0;c.pc=0;
            wr(0x1F800084,uint32_t(77-1000*256));wr(0x1F80008C,uint32_t(-33-1000*256));
            if(!in_sight(cell_view(&c,c.gpr[4],c.gpr[5]))){check(middle.depth>(FarReach-4)*256,"only cells past the fog are dropped");continue;}
            const auto before=c;const auto drawn=cells_drawn;entry(&c,0x800288E0);
            check(!std::memcmp(before.gte_ctrl,c.gte_ctrl,sizeof(c.gte_ctrl)) && rd(0x1F800098)==0x01000080 &&
                rd(0x1F800084)==uint32_t(77-1000*256),"camera restored after a far cell");
            if(cells_drawn!=drawn){++kept;continue;}
            for(unsigned i=0;i<4;++i)check(project(c,{corner_x+(i&1?1024:0),0,corner_z+(i&2?1024:0)}).fits,"a cell left to the game fits the GTE");
        }
    }
    check(asked>5000 && kept>1000 && cells_halved>500,"wide and long views were exercised");

    // Cells wholly beside the picture or behind the camera are not drawn.
    unsigned dropped=0;turn_camera(c,0);outside_cell=c;
    for(int cx=-400;cx<400;cx+=12)for(int cz=-40;cz<112;cz+=12){
        corner_x=cx*256;corner_z=cz*256;bool left=true,right=true,behind=true;
        for(unsigned i=0;i<4;++i){
            const double x=corner_x+(i&1?1024:0),z=corner_z+(i&2?1024:0);left=left && 256*x<-431*z;right=right && 256*x>431*z;behind=behind && z<=0;
        }
        wr(0x1F800084,uint32_t(-1000*256));wr(0x1F80008C,uint32_t(-1000*256));
        const bool shows=in_sight(cell_view(&c,uint32_t(1000+cx),uint32_t(1000+cz)));
        if(left || right || behind){check(!shows,"a cell beside the picture or behind the camera is skipped");++dropped;}
        else check(shows,"a cell in the picture is not");
    }
    check(dropped>20,"skipped cells were exercised");
    // Ground below the picture with a hill in the middle of each cell.
    for(unsigned i=0;i<8192;i+=4)wr(0x80600000+i,0x06000600);
    const auto skipped=[&](int cz){return !in_sight(cell_view(&c,1000,uint32_t(1000+cz)));};
    check(skipped(50) && skipped(70),"ground below the picture is skipped");
    for(const int cz:{50,70})wr(0x80600000+2*(((1000+2)&63)*64+((1000+cz+2)&63)),0x06000000);
    check(!skipped(50) && skipped(70),"but not a hill that shows, which a plain cell leaves out");
    for(unsigned i=0;i<8192;i+=4)wr(0x80600000+i,0);
    pass=Pass::Game;

    // Rows: every cell is drawn once, and the game's own walk is as it was.
    static bool seen[512];static unsigned twice,rows;twice=0;
    static int row_first[2],row_last[2],row_at;
    static const auto draw=[](CPUState* r){for(auto x=r->gpr[4];x<r->gpr[5];x+=4){auto& s=seen[x/4];twice+=s;s=true;}};
    dispatched=[](CPUState* r,uint32_t pc){
        if(pc==0x8001BE68){ // part of a far row; detailed cells in the game's own, see below
            const auto game=game_rows[row_at>>2];const int from=int(r->gpr[4]),to=int(r->gpr[5]);
            for(int x=from;x<to;x+=4)if(x<game.first || x>=game.last){r->gpr[4]=uint32_t(x);r->gpr[5]=uint32_t(x+4);draw(r);}
            return;
        }
        check(pc==0x8001C134,"the far ground is the game's own ground drawer");
        const int far_row=pass==Pass::Far;r->pc=0;++rows;
        r->gpr[4]=uint32_t(row_first[far_row]);r->gpr[5]=uint32_t(row_last[far_row]);r->gpr[6]=uint32_t(row_at);
        entry(r,0x8001BE68);if(!r->pc)draw(r);
        check(far_row || r->pc==r->gpr[31],"the probe draws nothing");
    };
    unsigned charged=0,all=0;
    for(const char* wide:{static_cast<const char*>(nullptr),"16:9","32:9"})for(int degrees=0;degrees<360;degrees+=15)for(int shape=0;shape<4;++shape){
        start(wide,true);turn_camera(c,degrees);
        for(int cz=-120;cz<=120;cz+=12){
            std::fill(std::begin(seen),std::end(seen),false);const int left=900,right=1100;
            row_first[1]=left;row_last[1]=right;row_at=1000+cz; // and the game's row inside it, at its edge, or empty
            row_first[0]=shape==1?left:960;row_last[0]=shape==2?right:shape==3?960:1040;
            free_calls=0;rows=0;entry(&c,0x8001C134);check(free_calls==2 && rows==2,"one probe and one far pass");
            turn_camera(c,degrees);
            c.gpr[4]=uint32_t(row_first[0]);c.gpr[5]=uint32_t(row_last[0]);c.gpr[6]=uint32_t(row_at);entry(&c,0x8001BE68);
            if(!wide)check(int(c.gpr[4])==row_first[0] && int(c.gpr[5])==row_last[0],"4:3 rows are the game's own");
            all+=(row_last[0]-row_first[0])/4+8;charged+=(c.gpr[5]-c.gpr[4])/4;draw(&c);
            for(int x=left;x<right;x+=4)check(seen[x/4] || !in_sight(cell_view(&c,uint32_t(x),uint32_t(row_at))),"no gap in a ground row");
        }
    }
    check(!twice && charged<all,"no ground cell is drawn twice, and the padding outside the picture is free");
    start("21:9",false);free_calls=0;c.gpr[4]=900;c.gpr[5]=1100;c.gpr[6]=1000;entry(&c,0x8001BE68);
    check(!free_calls && c.gpr[4]==884 && c.gpr[5]==1116,"Widescreen alone leaves the rows to the game");

    // Sorting: far ground goes first and far objects last in each cell of depth,
    // on their own side of what the game blends.
    for(const bool water:{false,true}){
        start("16:9",true);const uint32_t table=0x80070664,own=0x80092000,objects=arena+0x1000;wr(GP+0xCE0,table);wr(GP+0x20,0);
        for(unsigned i=0;i<4096;++i)wr(table+4*i,i?(table+4*i-4)&0xFFFFFF:0xFFFFFF);
        unsigned n=0;const auto add=[&](uint32_t memory,unsigned depth,uint32_t words,uint32_t op){
            const auto p=memory+64*n++,slot=table+4*depth;wr(p,words<<24|(rd(slot)&0xFFFFFF));wr(p+4,op<<24);wr(slot,p&0xFFFFFF);return p&0xFFFFFF;
        };
        const auto far_object=add(objects,2100,9,0x34),o1=add(objects,2075,9,0x34),g1=add(arena,2070,6,0x30),p1=add(own,2065,9,0x34);
        const auto strip=water?add(own,2062,6,0xE1):0;
        const auto o2=add(objects,2060,6,0x28),none=add(objects,2060,0,0x40),g2=add(arena,2055,6,0x30),p2=add(own,2050,6,0x30),g3=add(arena,2049,6,0x30);
        const auto near_object=add(objects,1000,9,0x34),near_ground=add(arena,999,6,0x30);(void)none;
        wr(scene+FarGround,arena);wr(scene+FarObjects,objects);wr(scene+FarCursor,objects+64*n);
        c.pc=0;entry(&c,0x8003827C);check(!rd(scene+FarObjects),"far packets are sorted once, after the scene");
        std::vector<uint32_t> order;unsigned slots=0;
        for(auto p=(table+0x3FFC)&0xFFFFFF;p!=0xFFFFFF && slots<9999;++slots){const auto w=rd(0x80000000|p);if(w>>24)order.push_back(p);p=w&0xFFFFFF;}
        const auto want=water?std::vector<uint32_t>{far_object,g1,p1,o1,strip,g2,g3,p2,o2,near_object,near_ground}
                             :std::vector<uint32_t>{far_object,g1,g2,g3,p1,p2,o1,o2,near_object,near_ground};
        check(order==want && slots==4096+want.size(),"far packets keep their order, and the table stays whole");
        check(rd(0x80000000|o1)>>24==9 && rd(0x80000000|p1)>>24==9 && rd(0x80000000|g2)>>24==6,"and their length");
        entry(&c,0x8003827C);
    }

    // Joining: fewer changes of kind, and every pixel as before. Paint a list of
    // small polygons, strips and packets of other kinds before and after.
    for(unsigned seed=1;seed<=20;++seed){
        start("16:9",true);const uint32_t table=0x80070664,own=0x80092000;wr(GP+0xCE0,table);wr(GP+0x20,0);
        for(unsigned i=0;i<4096;++i)wr(table+4*i,i?(table+4*i-4)&0xFFFFFF:0xFFFFFF);
        uint32_t state=seed*7919;const auto random=[&](int n){state=state*1103515245+12345;return int((state>>16)%unsigned(n));};
        for(unsigned n=0;n<900;++n){
            const auto p=own+64*n,slot=table+4*unsigned(seed<4?4094-n:300+random(3700));const int what=random(40);
            const int w=what<8?320:1+random(what==9?200:12),h=what<8?1:1+random(what==9?100:12),x=what<8?0:random(430)-60,y=random(240);
            std::vector<uint32_t> words;
            const auto corner=[&](int i){return uint32_t(y+(i&2?h:0))<<16|uint16_t(what==10 && i==1?1023:x+(i&1?w:0));};
            if(what<8){words={0xE1000600u,0x2A000000u|n};for(int i=0;i<4;++i)words.push_back(corner(i));}
            else if(what==8)words={random(2)?0xE1000400u:0x60000000u|n,corner(0),corner(3)};
            else if(what<25){words={0x28000000u|n};for(int i=0;i<4;++i)words.push_back(corner(i));}
            else{words={(what<30?0x2E000000u:0x2C000000u)|n};for(int i=0;i<4;++i){words.push_back(corner(i));words.push_back(n);}}
            wr(p,uint32_t(words.size())<<24|(rd(slot)&0xFFFFFF));wr(slot,p&0xFFFFFF);
            for(unsigned i=0;i<words.size();++i)wr(p+4+4*i,words[i]);
        }
        struct Painted{std::vector<uint32_t> pixels;std::vector<uint32_t> packets;unsigned changes=0,nodes=0;};
        const auto paint=[&]{
            Painted out;out.pixels.assign(460*256,0);int last=-1;
            for(auto p=(table+0x3FFC)&0xFFFFFF;p!=0xFFFFFF && out.nodes<9999;++out.nodes){
                const auto a=0x80000000|p,w=rd(a);p=w&0xFFFFFF;if(!(w>>24))continue;
                out.packets.push_back(a);const auto first=rd(a+4),command=first>>24==0xE1 && w>>24>3?rd(a+8):first,op=command>>24;
                const int kind=op&4?2:op&2?1:0;out.changes+=kind!=last;last=kind;if(op<0x20 || op>0x3F)continue;
                const unsigned at=a+8+(first!=command?4:0),step=op&4?8:4;
                const int x0=int16_t(rd(at)),y0=int16_t(rd(at)>>16),x1=std::min<int>(int16_t(rd(at+step)),399),y1=int16_t(rd(at+3*step)>>16);
                for(int y=std::max(y0,0);y<std::min(y1,256);++y)for(int x=x0;x<x1;++x){auto& v=out.pixels[y*460+x+60];v=op&2?v*31+command:command;}
            }
            return out;
        };
        const auto before=paint();
        wr(scene+FarGround,arena);wr(scene+FarObjects,arena);wr(scene+FarCursor,arena);c.pc=0;entry(&c,0x8003827C);
        auto after=paint();auto a=before.packets,b=after.packets;std::sort(a.begin(),a.end());std::sort(b.begin(),b.end());
        check(before.pixels==after.pixels,"joined packets paint the same picture");
        check(a==b && before.nodes==after.nodes,"none is lost, and the list keeps its length");
        check(after.changes<before.changes,"with fewer changes of kind");
    }

    // Detail: plain cells the longer view shows in detail get a second, free picture.
    static unsigned in_detail;static int detail_row;
    for(const char* wide:{static_cast<const char*>(nullptr),"21:9"})for(const bool longer_view:{false,true})for(const bool full:{false,true}){
        start(wide,longer_view);wr(GP+0x20,0);wr(0x1F800088,0);wr(0x1F800084,uint32_t(-1000*256));wr(0x1F80008C,uint32_t(-1000*256));
        static bool no_room;no_room=full;
        dispatched=[](CPUState* r,uint32_t pc){
            if(pc==0x8001BE68){
                check(pass==Pass::Far && rd(0x1F800098)==0x14003C00,"detailed cell");
                for(auto x=r->gpr[4],end=r->gpr[5];x<end;x+=4){
                    r->gpr[4]=x;r->gpr[5]=uint32_t(detail_row);r->gpr[6]=rd(GP+0x610);r->pc=0;entry(r,0x800288E0);in_detail+=!r->pc && x==1000;
                }
                return;
            }
            if(pc!=0x8001C134)return;
            if(pass==Pass::Far){wr(0x1F800098,0x14003C00);if(no_room)wr(GP+0x610,arena+ArenaBytes-8192+4);}
            r->pc=0;r->gpr[4]=1000;r->gpr[5]=1004;r->gpr[6]=uint32_t(detail_row);entry(r,0x8001BE68);
        };
        for(int cells:{20,34,38,50,58,62,75}){
            turn_camera(c,0);wr(0x1F800098,0x14002800);detail_row=1000+cells;in_detail=0;free_calls=0;wr(GP+0x610,wide?Pool:0x80090000);
            entry(&c,0x8001C134);check(free_calls==(longer_view?2u:0u),"detail needs no pass of its own");
            c.gpr[4]=1000;c.gpr[5]=uint32_t(detail_row);c.gpr[6]=rd(GP+0x610);c.pc=0;entry(&c,0x800288E0);
            const bool detailed=longer_view && !full && cells>=38 && cells<60;
            check(in_detail==unsigned(detailed) && !c.pc && rd(0x1F800098)==0x14002800,"only cells whose detail changes, and the game still draws its own");
            const auto p=rd(GP+0x610);wr(p,0x06123456);wr(p+4,0x30112233);for(unsigned i=0;i<5;++i)wr(p+8+4*i,0x00100010*(i+1));
            wr(p+28,0x09123456);wr(p+32,0x34112233);for(unsigned i=0;i<8;++i)wr(p+36+4*i,0x00100010*(i+1));
            at(0x8001BEA4,2,p+68);
            bool blank=true,whole=true;
            for(unsigned i=1;i<17;++i)if(i!=7){blank=blank && !rd(p+4*i);whole=whole && rd(p+4*i);}
            check(detailed?blank:whole,"its plain picture is blanked, but only then");
            check(rd(p)==0x06123456 && rd(p+28)==0x09123456,"and stays as long as it was");
        }
    }
    start("32:9",true);
    dispatched=nullptr;

    // Models of every scale the game uses, out to the corner of the widest view.
    turn_camera(c,0);c.gpr[5]=0x80050300;c.gpr[16]=0x80050400;wr(0x80050418,0x10000);
    for(int scale:{7,8,9,10,12})for(int cells:{20,40,64,90,119})for(int x:{-420,-130,0,130,420}){
        turn_camera(c,0);const auto before=c;
        const int64_t z=int64_t(cells)<<16,side=z*x/256;
        wr(0x80050314,uint32_t(side));wr(0x80050318,0);wr(0x8005031C,uint32_t(z));
        c.gpr[11]=16-scale;c.gpr[20]=scale-7;instruction(&c,0x80022124);
        const int steps=int(c.gpr[11])-(16-scale);
        check(int(c.gpr[20])==scale-7-steps && int32_t(c.gpr[20])>=0,"sorting depth follows the scale");
        check(int16_t(c.gte_ctrl[0])==4096>>steps && int16_t(c.gte_ctrl[4])==4096>>steps,"rotation follows the scale");
        if(cells<24)check(steps==0 && !std::memcmp(before.gte_ctrl,c.gte_ctrl,sizeof(c.gte_ctrl)),"near models stay as they are");
        else if(scale>7 || std::abs(x)<420)check((std::abs(side)>>c.gpr[11])<=32767 && (z>>c.gpr[11])<=65535,"far model fits the GTE");
    }
    // Object lists and roads: one free pass each before the game's own.
    static unsigned drawn;drawn=0;dispatched=[](CPUState*,uint32_t pc){drawn+=pass==Pass::Far && (pc==0x80030B24 || pc==0x80050B38);};
    wr(GP+0x610,Pool+64);
    const uint32_t list=0x80056000,thing=0x80056100; // list, first node, next node, one object
    wr(list,list+0x10);wr(list+0x10,list+0x20);wr(list+0x18,thing);wr(list+0x20,0);wr(thing+4,0);wr(thing+0x68,0);wr(thing+0x6C,0);
    for(unsigned i=0;i<12;i+=4){wr(GP+0xF3C+i,(100<<16)+i);wr(thing+0x34+i,100<<16);}
    const auto passes=[&](int cells){wr(thing+0x3C,uint32_t((100+cells)<<16));free_calls=0;c.pc=0;c.gpr[4]=list;entry(&c,0x80030B24);return free_calls;};
    check(!passes(10) && !passes(62) && passes(64)==1 && passes(-90)==1,"no free pass for a list without far objects");
    wr(thing+0x6C,30<<16);check(!passes(28) && passes(31)==1,"one for an object the game leaves out");
    wr(thing+0x68,thing);check(!passes(31),"not if it has a simple model");
    wr(thing+4,2);check(!passes(80),"or is hidden");wr(thing+4,0);passes(80);
    for(const uint32_t pc:{0x80030B24u,0x80050B38u}){free_calls=0;drawn=0;c.pc=0;entry(&c,pc);check(free_calls==1 && drawn==1 && !c.pc && rd(GP+0x610)==Pool+64,"one free pass, then the game's own");}
    start("32:9",false);free_calls=0;entry(&c,0x80030B24);entry(&c,0x80050B38);check(!free_calls,"Widescreen alone draws them once");
    dispatched=nullptr;start("32:9",true);

    // Far lines become polygons, which the GPU takes for free, in the same place of the list.
    wr(GP+0x20,0);
    for(const bool steep:{false,true}){
        static uint32_t line;line=arena_start()+0x100;static uint32_t end;end=steep?0x00500012u:0x00120050u; // y, x
        dispatched=[](CPUState* r,uint32_t){
            wr(line+4,0x42112233);wr(line+8,0x00100010);wr(line+12,end);const auto was=r->gpr[6];
            r->gpr[6]=line;instruction(r,0x80022634);r->gpr[6]=was;wr(line,0x03ABCDEC);wr(GP+0x610,line+16);
        };
        entry(&c,0x80030B24);
        const auto quad=line+16;
        check(rd(line)==(quad&0xFFFFFF) && rd(quad)==0x05ABCDEC && rd(quad+4)==0x2A112233,"a far line is a polygon in its place");
        check(rd(quad+8)==0x00100010 && rd(quad+12)==end && rd(quad+16)==(steep?0x00100011u:0x00110010u) && rd(quad+20)==(steep?end+1:end+0x10000),"one pixel thick");
        check(rd(scene+FarCursor)==quad+24 && !line_count,"and the next packet follows it");
    }
    c.gpr[6]=0;instruction(&c,0x80022634);check(!line_count,"the game's own lines stay lines");
    // A far lamp gets no glow: the game would pay for it in the next frame.
    c.pc=0;entry(&c,0x8001D414);check(!c.pc,"near lamps glow");
    pass=Pass::Far;entry(&c,0x8001D414);pass=Pass::Game;check(c.pc==c.gpr[31],"far lamps do not");
    dispatched=nullptr;

    // A road type's ready made packets: far strips use copies, the rings stay.
    const uint32_t strip_at=0x80050500,type=0x80051000,plain=0x80052000,split=0x80054000;
    for(const bool textured:{true,false})for(int cells:{33,100})for(uint32_t used:{2u,9u}){
        const uint32_t stride=textured?0x34:0x28,pieces=4;
        for(uint32_t i=0;i<0x3000;i+=4)wr(plain+i,plain+i);
        wr(strip_at+8,type);wr(strip_at+0x18,4<<16);wr(strip_at+0x1C,pieces);
        wr(type+0xC,plain);wr(type+0x10,split);wr(type+0x14,10);wr(type+0x18,used);wr(type+0x1C,5);wr(type+0x20,3);wr(type+0x2C,(30u*256)<<16|(textured?2:0));
        uint32_t before[13];for(unsigned i=0;i<13;++i)before[i]=rd(type+4*i);
        turn_camera(c,0);c.gpr[17]=c.gpr[4]=strip_at;c.gpr[3]=0;c.gpr[2]=uint32_t(cells*256);
        pass=Pass::Far;wr(GP+0x610,arena+64);const auto road_at=c.gpr[4];c.gpr[4]=0;instruction(&c,0x80050BC8);c.gpr[4]=road_at;entry(&c,0x8004F804);
        const auto copy=rd(type+0xC);const bool near_end=cells==33;const auto from=used==9?0u:used;
        check(copy==arena+64+(near_end?4*pieces*stride:0) && rd(type+0x18)==0 && int32_t(rd(type+0x14))>=int32_t(pieces),"far strips write to the arena");
        for(uint32_t i=0;i<pieces*stride;i+=4)check(rd(copy+i)==plain+from*stride+i,"with the same ready made words");
        if(near_end)for(uint32_t i=0;i<pieces*4*stride;i+=4)check(rd(rd(type+0x10)+i)==split+((3+i/(4*stride))%5)*4*stride+i%(4*stride),"also for a strip near enough to be split");
        wr(type+0x18,3);instruction(&c,0x80050BDC); // three of four pieces were in the picture
        check(rd(GP+0x610)==copy+3*stride,"the next one follows");
        for(unsigned i=0;i<13;++i)check(rd(type+4*i)==before[i],"the rings are as the game left them");
        pass=Pass::Game;c.gpr[4]=road_at;entry(&c,0x8004F804);check(rd(type+0xC)==plain,"the game's own strips use its rings");
    }
    // A road far aside is halved for its own strip only.
    turn_camera(c,0);c.gpr[17]=strip_at;pass=Pass::Far;
    const auto camera=c;c.gpr[4]=40000;c.gpr[3]=uint32_t(-200);c.gpr[2]=100*256;instruction(&c,0x80050BC8);
    check(c.gpr[4]==20000 && int32_t(c.gpr[3])==-100 && c.gpr[2]==50*256 && c.gte_ctrl[30]==0x200,"far road fits the GTE");
    check(at(0x8004FC80,9,1000)==2000,"far road keeps its sorting slot");
    instruction(&c,0x80050BDC);
    check(!std::memcmp(camera.gte_ctrl,c.gte_ctrl,sizeof(c.gte_ctrl)) && at(0x8004FC80,9,1000)==1000,"next road starts from the camera again");
    c.gpr[4]=3000;c.gpr[3]=0;instruction(&c,0x80050BC8);check(c.gpr[4]==3000 && !strip.halved,"near road stays as it is");instruction(&c,0x80050BDC);
    pass=Pass::Game;

    // Ground outline: corners 68,000 units apart overflow the original 32 bits.
    c.gpr[7]=0x80050600;c.gpr[6]=0x80050610;c.gpr[12]=uint32_t(-8);c.gpr[11]=0x2FF8;
    wr(0x80050600,uint32_t(-34000));wr(0x80050604,uint32_t(-40000));wr(0x80050608,0);
    wr(0x80050610,34000);wr(0x80050614,40000);wr(0x80050618,60000);
    for(const auto pc:{0x8001C414u,0x8001C450u,0x8001C4C8u,0x8001C504u}){
        const int64_t by=80000,span=pc==0x8001C414||pc==0x8001C4C8?68000:60000,up=(pc<0x8001C4C8?-8:0x2FF8)+40000;
        c.gpr[3]=uint32_t(span*up);c.gpr[2]=uint32_t(by);instruction(&c,pc);
        check(int32_t(c.gpr[3])/int32_t(c.gpr[2])==span*up/by,"outline edge cut in 64 bits");
    }
    c.gpr[18]=1;wr(0x80050608,60000);c.gpr[20]=uint32_t(-8000);c.gpr[3]=50000;c.gpr[4]=61000;c.gpr[2]=uint32_t(68000ll*50000);
    instruction(&c,0x8001C050);check(int32_t(c.gpr[2])/int32_t(c.gpr[4])==68000ll*50000/61000,"left row end in 64 bits");
    c.gpr[19]=0x80050608;c.gpr[21]=uint32_t(-8000);c.gpr[17]=50000;c.gpr[9]=0;c.gpr[2]=61000;c.gpr[3]=uint32_t(68000ll*50000);
    instruction(&c,0x8001C078);check(int32_t(c.gpr[3])/int32_t(c.gpr[2])==68000ll*50000/61000,"right row end in 64 bits");
    c.gpr[3]=68000;c.gpr[10]=50000;c.gpr[19]=0;c.gpr[2]=10;c.gpr[8]=10;c.gpr[4]=uint32_t(68000ll*50000);c.gpr[16]=100;
    instruction(&c,0x8001C620);check(int32_t(c.gpr[4]-c.gpr[16])>0,"corner order in 64 bits");
    c.gpr[3]=5;c.gpr[10]=7;c.gpr[19]=0;c.gpr[2]=1;c.gpr[8]=1;c.gpr[4]=35;c.gpr[16]=1;
    instruction(&c,0x8001C620);check(c.gpr[4]==35 && c.gpr[16]==1,"small outlines keep the original arithmetic");

    // Objects more than 128 cells away along one axis wrapped in the plane test.
    for(unsigned i=0;i<12;i+=4)wr(GP+0xF3C+i,0);
    for(unsigned i=0;i<20;i+=4)wr(GP+0xFD8+i,0);
    wr(GP+0xFD8,uint16_t(-4096)); // one plane: everything to the right is inside
    c.gpr[4]=0x80050700;wr(0x80050700,200<<16);wr(0x80050704,0);wr(0x80050708,0);c.gpr[5]=1<<16;
    entry(&c,0x8002E22C);check(at(0x8002E2E0,3,0)==1,"far object inside the view is drawn");
    wr(0x80050700,uint32_t(-200*65536));c.gpr[4]=0x80050700;c.gpr[5]=1<<16;
    entry(&c,0x8002E22C);check(at(0x8002E2E0,3,1)==0,"far object outside the view is not");

    // A match without these mods must not inherit this player's last choice.
    reset();check(!enabled && reach==OriginalReach && !cull_margin && !scene,"session reset forgets view and distance");
    check(start_scene() && !extended(),"such a match has the original distances");
    option="Fit";
}
int main(){
    activate_wide();check(aspect_n==16&&adaptive_n==32,"Fit is capped at 32:9");
    for(auto s:functions)wr(s.pc,s.word);
    wr(GP+0xEDC,320);
    CPUState c{};c.gpr[28]=GP;c.gpr[31]=0x80010000;
    check(!world_callback(),"menus start in 4:3");entry(&c,0x8001C134);
    check(world_callback(),"terrain identifies world");for(int i=0;i<13;++i)vblank();
    check(!world_callback(),"leaving gameplay releases wide classification");
    for(int reveal:{0,54,120,267}){
        live_margin=reveal;c.gpr[2]=320;instruction(&c,0x8001C250);
        check(c.gpr[2]==854,"Fit guest frustum is independent of local window");
        c.gpr[3]=320;instruction(&c,0x8002E024);check(c.gpr[3]==854,"objects match terrain frustum");
    }
    // Exercise the actual instruction callbacks at every subdivision seam.
    // These cover large near faces, and the smaller triangles they subdivide
    // into; all three vertices can be outside 4:3 while visible in the reveal.
    entry(&c,0x8001C134);
    for(int m:{53,120,267}){
        cull_margin=m;
        for(auto right:subdivision_right_sites){
            struct Case{int x[3];bool right,inside;};
            const Case cases[]={
                {{-m,-m,-m},true,true}, {{-m-1,-m-1,-m-1},true,false},
                {{-m-20,-10,-5},true,true}, {{320,321,322},true,true},
                {{320+m,321+m,322+m},false,false}, {{700,400,319+m},true,true},
                {{-900,10,900},true,true}, {{-1200,-1100,-1000},true,false},
            };
            for(const auto& sample:cases){
                const auto& xs=sample.x;
                c.gpr[2]=320;c.gpr[1]=0;
                for(unsigned i=0;i<3;++i)c.gpr[8+i]=uint32_t(xs[i]);
                instruction(&c,right);
                // Execute the native branch chain, including its unmodified
                // second and third comparisons if the first branch falls through.
                const bool right_pass=c.gpr[1]!=0 || int32_t(c.gpr[9])<320 || int32_t(c.gpr[10])<320;
                check(right_pass==sample.right,"subdivision right bound includes reveal and rejects beyond it");
                bool inside=false;
                if(right_pass){
                    instruction(&c,right+24);
                    inside=int32_t(c.gpr[8])>=0 || int32_t(c.gpr[9])>=0 || int32_t(c.gpr[10])>=0;
                    check(int32_t(c.gpr[8]-c.gpr[9])==xs[0]-xs[1] &&
                          int32_t(c.gpr[9]-c.gpr[10])==xs[1]-xs[2],
                          "subdivision edge lengths remain unchanged");
                }
                check(inside==sample.inside,"native branch chains retain exactly the widened horizontal interval");
                check(c.gpr[2]==320,"native width remains unchanged");
            }
            c.gpr[2]=160;c.gpr[1]=123;c.gpr[8]=uint32_t(-25);
            instruction(&c,right);instruction(&c,right+24);
            check(c.gpr[1]==123 && int32_t(c.gpr[8])==-25,"other subdivision viewport widths remain native");
        }
    }
    cull_margin=267;
    c.gpr[2]=320;c.gpr[1]=123;c.gpr[8]=uint32_t(-25);
    for(int i=0;i<13;++i)vblank();
    instruction(&c,subdivision_right_sites[0]);instruction(&c,subdivision_right_sites[0]+24);
    check(c.gpr[1]==123 && int32_t(c.gpr[8])==-25,"subdivision correction requires a current world scene");
    entry(&c,0x8001C134);
    // Identity camera: an ultrawide right ray must stay right of the camera.
    c.gte_ctrl[0]=4096;c.gte_ctrl[2]=4096;c.gte_ctrl[4]=4096;
    c.gte_ctrl[5]=100;c.gte_ctrl[6]=200;c.gte_ctrl[7]=300;
    c.gpr[20]=34160;c.gpr[19]=9600;c.gpr[5]=0x1F8002F0;wr(GP+0xDB4,80);
    for(unsigned corner=0;corner<4;++corner){
        c.gpr[17]=corner+1;instruction(&c,0x8001C304);
        check(int32_t(rd(c.gpr[5]))==100+((corner&1)?34160:-34160),"wide ray does not wrap signed halfword");
        check(int32_t(rd(c.gpr[5]+4))==200+((corner&2)?9600:-9600),"corner height preserved");
        check(rd(c.gpr[5]+8)==20780,"far reach preserved");
    }
    c.gpr[20]=17040;wr(c.gpr[5],123);instruction(&c,0x8001C304);
    check(rd(c.gpr[5])==123,"representable native rays unchanged");
    c.gpr[8]=uint32_t(-200);c.gpr[9]=uint32_t(-300);c.gpr[10]=uint32_t(-280);c.gpr[11]=123;
    instruction(&c,0x80029320);
    check(int32_t(c.gpr[8])>0&&int32_t(c.gpr[9])<0&&c.gpr[11]==123,"left reveal preserves pending fourth load");
    c.gpr[11]=uint32_t(-230);instruction(&c,0x80029338);check(c.gpr[11]==37,"fourth vertex after load retirement");
    c.gpr[7]=0x80010000;const unsigned offsets[]={8,0x28,0xA8,0xC8};
    for(auto offset:offsets)wr(c.gpr[7]+offset,500);c.gpr[1]=320;
    instruction(&c,0x80029344);check(c.gpr[1]==854&&c.gpr[8]==767,"right reveal admits geometry beyond native edge");
    c.gpr[4]=4;c.gpr[5]=2040;c.gpr[6]=200;entry(&c,0x8001BE68);
    check(c.gpr[4]==0&&c.gpr[5]==2044,"row padding keeps every cell corner inside grid");
    wr(GP+0x20,0);wr(GP+0x610,0x80074A68+64);entry(&c,0x8001C134);
    check(rd(GP+0x610)==Pool+64,"first world draw transitions from native arena");
    for(unsigned parity=0;parity<2;++parity){
        wr(GP+0x20,parity);instruction(&c,0x80014BBC);check(c.gpr[2]==Pool+parity*PoolBytes,"packet arena parity");
        instruction(&c,0x80014BD8);check(c.gpr[3]==Pool+(parity+1)*PoolBytes,"packet arena limit");
        c.gpr[3]=Pool+parity*PoolBytes+1234;instruction(&c,0x80014B60);
        check(c.gpr[3]==0x80074A68+(parity<<17)+1234,"high-water accounting remains native");
        c.pc=0;c.gpr[4]=0;c.gpr[5]=0;c.gpr[6]=Pool+(parity+1)*PoolBytes-4096;
        entry(&c,0x800288E0);check(c.pc==c.gpr[31]&&c.gpr[2]==c.gpr[6],"full arena rejects before emission");
    }
    // Native four-word monochrome triangle, followed by an existing OT tail.
    wr(0x80020000,0x020100);wr(0x80020100,0x04FFFFFF);wr(0x80020104,0x20000000);
    wr(0x80020108,10);wr(0x8002010C,20);wr(0x80020110,30);
    tag_chain(0x80020000,0xFFFFFF,false);
    check(hud_tags.size()==1&&hud_tags[0].second==-1,"HUD chain anchors left");
    tag_chain(0x80020000,0xFFFFFF,true);check(sky_tags.size()==1,"sky provenance tags polygon");
    wr(0x80020100,0x04FFFFFF);wr(0x80020104,0xA0000000);
    tag_chain(0x80020000,0xFFFFFF,true);check(sky_tags.size()==1,"malformed packet never tagged");
    enabled=false;c.gpr[2]=320;instruction(&c,0x8001C250);check(c.gpr[2]==320,"disabled renderer is inert");
    // Both native cameras retain their 160px projection. The enhanced
    // compositor's fixed target determines the matching culling window.
    netplay_active=1;wr(GP+0xEDC,160);entry(&c,0x8001C134);
    for(int width:{426,560}){
        netplay_wide_width=width;
        // Retail vertical-split HUD modes use a compact group spanning the
        // full 160px half. Its weapon sprite and ammo text straddle the old
        // 320px left/center cutoff, but must keep their authored spacing.
        for(int mode:{4,5}){
            const uint32_t slot=0x80020000,weapon=0x80020100,ammo=0x80020200;
            for(int digits:{1,2,3}){
                hud_tags.clear();wr(slot,0xFFFFFF);
                c.gpr[5]=mode;c.gpr[6]=slot;entry(&c,0x80037A00);
                wr(slot,weapon&0xFFFFFF);wr(weapon,0x04000000|(ammo&0xFFFFFF));
                wr(weapon+4,0x64000000);wr(weapon+8,mode==4?98:90);
                wr(weapon+12,0);wr(weapon+16,12|(12<<16));
                for(int digit=0;digit<digits;++digit){
                    const auto p=ammo+32*digit;
                    wr(p,0x04000000|(digit+1==digits?0xFFFFFF:((p+32)&0xFFFFFF)));
                    wr(p+4,0x64000000);wr(p+8,(mode==4?113:105)+8*digit);
                    wr(p+12,0);wr(p+16,8|(12<<16));
                }
                entry(&c,0x8003827C);
                check(hud_tags.size()==unsigned(1+digits),"every weapon and ammo packet is tagged");
                const int offset=(width-160)/2;
                const int weapon_x=(mode==4?98:90)+offset+hud_tags[0].second*offset;
                for(int digit=0;digit<digits;++digit){
                    const int ammo_x=(mode==4?113:105)+8*digit+offset+hud_tags[1+digit].second*offset;
                    check(ammo_x-weapon_x==15+8*digit,"weapon and ammo retain native spacing in both enhanced views");
                }
                check(hud_tags[0].second==-1,"compact HUD remains attached to the local view's left edge");
            }
        }
        c.gpr[2]=160;instruction(&c,0x8001C250);check(c.gpr[2]==uint32_t(width),"netplay terrain matches enhanced target with offline widescreen disabled");
        c.gpr[3]=160;instruction(&c,0x8002E024);check(c.gpr[3]==uint32_t(width),"netplay object frustum matches terrain");
        c.gpr[2]=160;c.gpr[8]=200;c.gpr[9]=201;c.gpr[10]=202;c.gpr[1]=0;
        instruction(&c,subdivision_right_sites[0]);check(c.gpr[1]==1,"netplay reveal triangles survive subdivision");
        c.gpr[2]=320;instruction(&c,0x8001C250);check(c.gpr[2]==320,"full-screen widths are not widened inside a split camera");
    }
    netplay_wide_width=0;c.gpr[2]=160;instruction(&c,0x8001C250);check(c.gpr[2]==160,"non-wide split has native culling");
    netplay_active=0;wr(GP+0xEDC,320);
    enabled=true;
    {
        // Mode 0/1 native HUD layout: radar x16, two-slot backing x80-164,
        // target car x76 and weapon x122. Additional ammo/ability glyph states
        // exercise the same producer interval, including changing bar lengths.
        // The actual entry hooks choose the group anchor; display X includes
        // the native-wide origin and anchor*live-margin, as in the renderer.
        struct R{uint8_t op;int x,y,w,h;};
        const uint32_t slot=0x80020000,packet=0x80020100,tail=0x80021000;
        auto emit=[&](int mode,int green,int digits){
            std::vector<R> rects={
                {0x64,16,16,64,55},{0x60,42,40,2,2}, // radar and enemy blip
                {0x64,80,20,84,34},{0x64,76,22,40,16}, // backing and target car
                {0x60,80,40,green,2},{0x60,80+green,40,32-green,2},
                {0x64,122,25,12,12},{0x64,154,25,8,12}, // weapon and ability
            };
            for(int digit=0;digit<digits;++digit)
                rects.push_back({0x64,138+8*digit,42,8,12});
            uint32_t words=0;for(const auto& r:rects)words+=(r.op&4)?4:3;
            hud_tags.clear();wr(slot,tail&0xFFFFFF);
            c.gpr[5]=mode;c.gpr[6]=slot;entry(&c,0x80037A00);
            wr(slot,packet&0xFFFFFF);wr(packet,(words<<24)|(tail&0xFFFFFF));
            // This previously linked packet is deliberately not part of HUD.
            wr(tail,0x04FFFFFF);wr(tail+4,0x64000000);wr(tail+8,260);
            wr(tail+12,0);wr(tail+16,12|(12<<16));
            uint32_t p=packet+4;std::vector<uint32_t> cmds;
            for(const auto& r:rects){
                cmds.push_back(p);wr(p,uint32_t(r.op)<<24);
                wr(p+4,uint32_t(r.x)|(uint32_t(r.y)<<16));p+=8;
                if(r.op&4){wr(p,0);p+=4;}
                wr(p,uint32_t(r.w)|(uint32_t(r.h)<<16));p+=4;
            }
            std::vector<uint32_t> original;
            for(uint32_t a=packet;a<p;a+=4)original.push_back(rd(a));
            std::array<uint32_t,5> original_tail;
            for(unsigned i=0;i<original_tail.size();++i)original_tail[i]=rd(tail+4*i);
            entry(&c,0x8003827C);
            check(hud_tags.size()==rects.size(),"complete HUD interval tagged without its old OT tail");
            for(unsigned i=0;i<rects.size();++i)
                check(hud_tags[i].first==cmds[i]-4,"HUD tags preserve native emission order");
            for(unsigned i=0;i<original.size();++i)
                check(rd(packet+4*i)==original[i],"HUD anchoring never edits guest packet words");
            for(unsigned i=0;i<original_tail.size();++i)
                check(rd(tail+4*i)==original_tail[i],"existing non-HUD OT tail stays native");
            check(rd(slot)==(packet&0xFFFFFF),"OT links stay native");
            check(c.gpr[5]==unsigned(mode) && c.gpr[6]==slot,"HUD call arguments stay native");
            return rects;
        };
        const int saved_live_margin=live_margin;
        for(int mode:{0,1})for(int green:{1,16,31})for(int digits:{1,2,3})for(int m:{0,53,120,267}){
            live_margin=m;
            entry(&c,0x8001C134);
            const auto rects=emit(mode,green,digits);
            const int radar=rects[0].x+m+hud_tags[0].second*m;
            for(unsigned i=0;i<rects.size();++i){
                const int x=rects[i].x+m+hud_tags[i].second*m;
                check(x-radar==rects[i].x-rects[0].x,
                      "radar, backing, target, both health colours, weapon/ammo/ability keep authored spacing");
                check(x==rects[i].x,"complete HUD stays at native left offsets at every wide aspect, including 4:3");
            }
        }
        live_margin=saved_live_margin;
        // Horizontal-split/other layouts and a netplay full-width camera keep
        // their existing container policy; only the offline 0/1 group changes.
        for(int mode:{2,3}){
            emit(mode,16,2);
            check(hud_tags[0].second==-1 && hud_tags[2].second==0,
                  "other native HUD layouts retain their existing anchors");
        }
        netplay_active=1;
        for(int mode:{0,1}){
            emit(mode,16,2);
            check(hud_tags[0].second==-1 && hud_tags[2].second==0,
                  "offline group override does not change netplay cameras");
        }
        netplay_active=0;
        for(int i=0;i<13;++i)vblank();
        emit(0,16,2);
        check(hud_tags[2].second==0,"expired world scene cannot force a menu HUD left");
        entry(&c,0x8001C134);
        // The existing display and instruction guards still fail closed.
        auto rejected_interval=[&](uint32_t next_slot){
            hud_tags.clear();wr(slot,tail&0xFFFFFF);c.gpr[5]=0;c.gpr[6]=slot;
            entry(&c,0x80037A00);
            wr(slot,packet&0xFFFFFF); // Valid emitted HUD makes every guard check nonvacuous.
            c.gpr[6]=next_slot;entry(&c,0x8003827C);
        };
        display_width=640;rejected_interval(slot);
        check(hud_tags.empty(),"full-screen high-resolution menus are not retagged");display_width=320;
        const auto producer_word=rd(0x80037A00);
        wr(0x80037A00,0);rejected_interval(slot);
        check(hud_tags.empty(),"unexpected HUD producer instruction is not trusted");wr(0x80037A00,producer_word);
        rejected_interval(slot+4);
        check(hud_tags.empty(),"a different next OT slot cannot consume the saved HUD interval");
        c.gpr[6]=slot;
    }
    // Every cell belongs to exactly one bounded native batch. Adjacent batches
    // share their edge vertices, with no transparent-water overlap or holes.
    const auto saved_sp=c.gpr[29];c.gpr[29]=0x80030000;
    for(int dx:{16,31,32,41,48,64,93})for(int dz:{12,31,32,47,63}){
        water_grid={};water_grid.active=true;
        c.gpr[14]=850;wr(c.gpr[29]+0xA0,1250);
        wr(c.gpr[29]+0x68,850+dx);wr(c.gpr[29]+0x6C,1250+dz);
        std::vector<unsigned> seen(dx*dz);
        for(;water_grid.tile<water_grid.count;++water_grid.tile){
            plan_water_grid(&c);
            const int x=int(c.gpr[14])-850,z=int(rd(c.gpr[29]+0xA0))-1250;
            const int xe=int(rd(c.gpr[29]+0x68))-850,ze=int(rd(c.gpr[29]+0x6C))-1250;
            check(x>=0 && z>=0 && xe<=dx && ze<=dz && xe>x && ze>z,"water batch stays inside requested grid");
            check(xe-x<=31 && ze-z<=31 && ze-z<=xe-x,"water batch fits native buffers and row setup");
            for(int zz=z;zz<ze;++zz)for(int xx=x;xx<xe;++xx)++seen[zz*dx+xx];
        }
        for(auto count:seen)check(count==1,"water grid has no omitted or duplicated cells");
    }
    water_grid={};c.gpr[29]=saved_sp;
    // Both water layers cover the same reveal interval without moving the
    // native camera centre or changing Y/depth/colour. Exercise flat and rolled
    // strip shapes, and the horizontal outcodes used by textured water.
    for(int width:{320,160})for(int m:{53,120,267}){
        wr(GP+0xEDC,width);netplay_active=width==160;netplay_wide_width=width+2*m;
        cull_margin=m;const auto p=Pool+0x400;
        c.gpr[13]=width;c.gpr[8]=p;instruction(&c,0x80015FB0);
        check(c.gpr[13]==uint32_t(width+2*m) && rd(GP+0xEDC)==uint32_t(width),"water widens its local viewport only");
        for(unsigned j=0;j<2;++j){
            const auto a=p+j*28;wr(a,0x06000000|(j?0xFFFFFF:((p+28)&0xFFFFFF)));
            wr(a+4,0xE1000600);wr(a+8,0x2A405060);
            for(unsigned i=0;i<4;++i){const int x=j?int(i)*20-40:(i&1?width+2*m:0);wr(a+12+4*i,uint16_t(x)|((70+i)<<16));}
        }
        wr(p+56,0x12345678);c.gpr[8]=p+56;instruction(&c,0x8001665C);
        check(int16_t(rd(p+12))==-m && int16_t(rd(p+16))==width+m,"water base reaches both reveal edges");
        check(int16_t(rd(p+40))==-40-m,"rolled water uses the same origin shift");
        check(rd(p+12)>>16==70 && rd(p+8)==0x2A405060 && rd(p+56)==0x12345678,"water changes only its four X fields");
        c.gpr[23]=width;instruction(&c,0x800166BC);check(c.gpr[23]==uint32_t(width+2*m),"wave traversal matches base coverage");
        for(int x:{-m-1,-m,width+m,width+m+1}){
            c.gpr[5]=uint32_t(x);instruction(&c,0x80016FE8);
            check((int32_t(c.gpr[5])<0)==(x<-m),"wave left outcode includes reveal boundary");
            c.gpr[2]=0;instruction(&c,0x80016FF4);
            check((c.gpr[2]!=0)==(x<=width+m),"wave right outcode uses actual local viewport");
        }
        c.gpr[13]=width;c.gpr[8]=p;instruction(&c,0x80015FB0);
        wr(p+28+8,0);const auto before=rd(p+12);c.gpr[8]=p+56;instruction(&c,0x8001665C);
        check(rd(p+12)==before,"malformed water interval is rejected before any coordinate edits");
    }
    netplay_active=0;netplay_wide_width=0;wr(GP+0xEDC,320);
    enabled=true;display_width=640;c.gpr[2]=0x80074A68;c.gpr[3]=0x80094A68;
    instruction(&c,0x80014BBC);instruction(&c,0x80014BD8);
    check(c.gpr[2]==0x80074A68&&c.gpr[3]==0x80094A68,"menus retain native packet arenas");
    test_distance();
    test_owners();
}
