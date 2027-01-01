#include "enhancement_runtime.h"
#include "../src/mods/v82_widescreen_plugin.cpp"
#include <cmath>
#include <cstdlib>
static std::vector<std::pair<uint32_t,int>> hud_tags;
static std::vector<uint32_t> sky_tags;
extern "C" {
uint32_t psx_mod_alloc_guest_memory(uint32_t size,uint32_t){for(unsigned i=0;i<size;++i)psx_mod_write_byte(0x80700000+i,0);return 0x80700000;}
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
    c.gte_ctrl[5]=c.gte_ctrl[6]=c.gte_ctrl[7]=0;c.gte_ctrl[27]=uint32_t(-30720);c.gte_ctrl[29]=0x155;c.gte_ctrl[30]=0x100;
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
        c.gpr[2]=80;run(0x8001C190);check(c.gpr[2]==(far_view?120u:80u),"only the distance mod moves the end of the terrain");
        c.gpr[2]=320;run(0x8001C250);check((c.gpr[2]!=320)==wide,"only Widescreen widens the picture");
    }
    reset();netplay_active=0;option="Fit";
}
static void test_distance(){
    display_width=320;
    CPUState c{};c.gpr[28]=GP;c.gpr[31]=0x80010000;
    const auto start=[&](const char* view,bool far_view){ // no view: Widescreen off
        reset();if(view){option=view;activate_wide();}if(far_view)activate_far();wr(GP+0xEDC,320);entry(&c,0x8001C134);
    };
    const auto at=[&](uint32_t pc,unsigned number,uint32_t value){c.gpr[number]=value;instruction(&c,pc);return c.gpr[number];};
    start("21:9",false);vblank();
    check(at(0x8001C190,2,80)==80 && at(0x8001C198,2,40)==40,"Widescreen alone keeps terrain and fog");
    c.gpr[17]=0x80050000;wr(0x80050058,0x8000);wr(0x80050068,0);c.gpr[3]=70<<16;
    check(at(0x8002DA40,2,0x3FFFFF)==0x3FFFFF && at(0x8002DBB8,2,1)==1,"Widescreen alone keeps object distances");
    start(nullptr,true);vblank();
    check(at(0x8001C190,2,80)==FarReach && at(0x8001C250,2,320)==320 && at(0x8002E024,3,320)==320,"4:3 sees farther, not wider");
    for(unsigned parity=0;parity<2;++parity){
        wr(GP+0x20,parity);wr(GP+0x610,0x80074A68+(parity<<17)+64);entry(&c,0x8001C134);
        check(rd(GP+0x610)==Pool+parity*PoolBytes+64 && at(0x80014BBC,2,0)==Pool+parity*PoolBytes &&
            at(0x80014BD8,3,0)==Pool+(parity+1)*PoolBytes,"4:3 with the long view has the large packet arenas");
    }
    sky_tags.clear();hud_tags.clear();entry(&c,0x8001C910);instruction(&c,0x8001CE14);entry(&c,0x80037A00);entry(&c,0x8003827C);
    check(sky_tags.empty() && hud_tags.empty(),"4:3 leaves sky and HUD alone");
    start("21:9",true);vblank();
    check(at(0x8001C190,2,80)==FarReach && at(0x8001C198,2,40)==FarReach/2,"terrain and fog end farther away");
    wr(GP+0xDB4,FarReach);
    for(int cells:{10,64,70,119}){c.gpr[3]=cells<<16;check(int32_t(at(0x8002DA40,2,0x3FFFFF))>=(cells<<16),"object drawn up to the end of the terrain");}
    c.gpr[3]=121<<16;check(int32_t(at(0x8002DA40,2,0x3FFFFF))<(121<<16),"nothing stands past the end of the terrain");
    wr(0x80050058,20<<16);check(int32_t(at(0x8002DA40,2,0x3FFFFF))+(20<<16)<=SortEnd<<16,"a large object stays inside the sorting table");
    check(at(0x8002DBB8,2,1)==0,"an object with no simple model keeps its full one");
    wr(0x80050068,0x80060000);check(at(0x8002DBB8,2,1)==1,"a simple model is still used where there is one");
    wr(0x80050018,1<<16);
    check(at(0x80050B98,2,100<<16)==0 && at(0x80050B98,2,121<<16)==121<<16,"roads end with the terrain");
    c.gpr[16]=0x80050100;wr(0x80050118,0x80050200);wr(0x80050218,1<<16);
    check(at(0x80050824,2,0x1FFFFF)==(FarReach<<16)-1,"road junctions end with the terrain");
    for(int i=0;i<13;++i)vblank();
    check(at(0x8001C190,2,80)==80,"menus keep their view");
    // Everything that decides what is drawn comes back with guest memory.
    entry(&c,0x8001C134);vblank();static auto saved=memory;
    for(int i=0;i<40;++i)vblank();
    check(!world(),"scene ends");memory=saved;
    for(int i=0;i<11;++i){vblank();check(world(),"a restored battle repeats the same frames");}
    vblank();vblank();check(!world(),"and ends on the same frame");

    // Terrain: every cell the widest view can ask for, all around the camera.
    start("32:9",true);wr(GP+0xDB4,FarReach);wr(GP+0x20,0);wr(0x1F800088,0);wr(0x1F800098,0x01000080);
    for(unsigned i=0;i<1024;++i)wr(0x800B93F0+0x80+4*i,0x80600000); // flat ground at height 0
    dispatched=check_cell;unsigned asked=0,kept=0;
    for(int degrees=0;degrees<360;degrees+=15){
        turn_camera(c,degrees);outside_cell=c;
        for(int cx=-240;cx<240;cx+=12)for(int cz=-240;cz<240;cz+=12){
            corner_x=cx*256+77;corner_z=cz*256-33;
            const Seen middle=project(c,{corner_x+512,0,corner_z+512});
            if(middle.depth<1024 || std::abs(middle.x)>427)continue;
            ++asked;c.gpr[4]=uint32_t(1000+cx);c.gpr[5]=uint32_t(1000+cz);c.gpr[6]=Pool;c.gpr[2]=0;c.pc=0;
            wr(0x1F800084,uint32_t(77-1000*256));wr(0x1F80008C,uint32_t(-33-1000*256));
            const auto before=c;const auto drawn=cells_drawn;entry(&c,0x800288E0);
            check(!std::memcmp(before.gte_ctrl,c.gte_ctrl,sizeof(c.gte_ctrl)) && rd(0x1F800098)==0x01000080 &&
                rd(0x1F800084)==uint32_t(77-1000*256),"camera restored after a far cell");
            if(cells_drawn!=drawn){++kept;continue;}
            if(c.pc){check(c.gpr[2]==Pool && middle.depth>(FarReach-4)*256,"only cells past the fog are dropped");continue;}
            for(unsigned i=0;i<4;++i)check(project(c,{corner_x+(i&1?1024:0),0,corner_z+(i&2?1024:0)}).fits,"a cell left to the game fits the GTE");
        }
    }
    check(asked>5000 && kept>1000 && cells_halved>500,"wide and long views were exercised");

    // Rows: every cell is drawn once, and what the original showed is left to the game.
    static bool seen[512];static unsigned twice;twice=0;
    dispatched=[](CPUState* r,uint32_t pc){
        check(pc==0x8001BE68 && r->gpr[6]>=880,"free part of a ground row");
        for(auto x=r->gpr[4];x<r->gpr[5];x+=4){auto& s=seen[x/4];twice+=s;s=true;}
    };
    unsigned charged=0,all=0;
    for(const char* wide:{static_cast<const char*>(nullptr),"16:9","32:9"})for(int degrees=0;degrees<360;degrees+=15){
        start(wide,true);wr(GP+0xDB4,FarReach);turn_camera(c,degrees);
        for(int cz=-120;cz<=120;cz+=12){
            std::fill(std::begin(seen),std::end(seen),false);const int left=900,right=1100;
            c.gpr[4]=left;c.gpr[5]=right;c.gpr[6]=uint32_t(1000+cz);entry(&c,0x8001BE68);
            all+=(right-left)/4+8;charged+=(c.gpr[5]-c.gpr[4])/4;
            for(auto x=c.gpr[4];x<c.gpr[5];x+=4){auto& s=seen[x/4];twice+=s;s=true;}
            for(int x=left-16;x<right+16;x+=4){
                check(seen[x/4],"no gap in a ground row");
                const Seen m=project(c,{int64_t(x-1000)*256+77+512,0,int64_t(cz)*256-33+512});
                if(m.depth>0 && m.depth<79*256 && std::abs(m.x)<=160+cull_margin)check(unsigned(x)>=c.gpr[4] && unsigned(x)<c.gpr[5],"the original distance keeps its game time");
            }
        }
    }
    check(!twice && charged*2<all,"no ground cell is drawn twice, and most far ones are free");
    start("21:9",false);free_calls=0;c.gpr[4]=900;c.gpr[5]=1100;c.gpr[6]=1000;entry(&c,0x8001BE68);
    check(!free_calls && c.gpr[4]==884 && c.gpr[5]==1116,"Widescreen alone leaves the rows to the game");
    start("32:9",true);wr(GP+0xDB4,FarReach);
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
    // Models and roads past the original distances take no game time.
    static unsigned drawn;drawn=0;dispatched=[](CPUState*,uint32_t){++drawn;};free_calls=0;c.gpr[29]=0x801F0000;
    wr(0x8005031C,63<<16);c.gpr[5]=0x80050300;entry(&c,0x80021F70);check(!free_calls && !drawn,"a model in the original range is left to the game");
    wr(0x8005031C,65<<16);c.pc=0;entry(&c,0x80021F70);check(free_calls==1 && drawn==1 && c.pc==c.gpr[31],"a far model is drawn once, free");
    c.gpr[17]=0x80050500;wr(0x80050518,4<<16);c.gpr[4]=c.gpr[3]=0;
    c.gpr[2]=31*256;instruction(&c,0x80050BC8);entry(&c,0x8004F804);check(free_calls==1,"a near road is left to the game");instruction(&c,0x80050BDC);
    c.gpr[2]=33*256;instruction(&c,0x80050BC8);entry(&c,0x8004F804);check(free_calls==2 && drawn==2,"a far road is drawn once, free");instruction(&c,0x80050BDC);
    dispatched=nullptr;
    // A road far aside is halved for its own strip only.
    turn_camera(c,0);c.gpr[17]=0x80050500;wr(0x80050518,4<<16);
    const auto camera=c;c.gpr[4]=40000;c.gpr[3]=uint32_t(-200);c.gpr[2]=100*256;instruction(&c,0x80050BC8);
    check(c.gpr[4]==20000 && int32_t(c.gpr[3])==-100 && c.gpr[2]==50*256 && c.gte_ctrl[30]==0x200,"far road fits the GTE");
    check(at(0x8004FC80,9,1000)==2000,"far road keeps its sorting slot");
    instruction(&c,0x80050BDC);
    check(!std::memcmp(camera.gte_ctrl,c.gte_ctrl,sizeof(c.gte_ctrl)) && at(0x8004FC80,9,1000)==1000,"next road starts from the camera again");
    c.gpr[4]=3000;c.gpr[3]=0;instruction(&c,0x80050BC8);check(c.gpr[4]==3000 && !rd(scene+RoadHalved),"near road stays as it is");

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
