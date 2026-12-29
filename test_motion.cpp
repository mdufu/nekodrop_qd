// Synthetic screen coordinates. Never move or restrict the real cursor.
#include "motion.h"
#include <cstdio>
#include <cstdlib>
using namespace nm::screen;
#define CHECK(...) do { if(!(__VA_ARGS__)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#__VA_ARGS__); std::exit(1); } } while(false)

static State panel(int side) {
    State s;
    s.mode=Mode::On;
    s.rect={0,1080,1920,2280};
    s.side=side;
    switch(side) {
    case 0:s.neighbor={-1920,1080,0,2280};break;
    case 1:s.neighbor={1920,1080,3840,2280};break;
    case 3:s.neighbor={0,0,1920,1080};break;
    case 4:s.neighbor={0,2280,1920,3360};break;
    }
    s.edges.push_back({side,s.neighbor});
    return s;
}
static void direction(int side,LONG x,LONG y,LONG dx,LONG dy) {
    auto s=panel(side);
    Motion m;
    m.begin(s.entry({x,y}).previous);
    auto first=m.sample(s,{x,y},false,1);
    CHECK(first.dx==-dx*3 && first.dy==-dy*3 && !first.exit);
    auto step=[&](LONG n,bool pressed,ULONGLONG time){
        POINT p{m.anchor.x+dx*n,m.anchor.y+dy*n};
        CHECK(PtInRect(&s.rect,p));
        auto d=m.sample(s,p,pressed,time);
        CHECK(d.dx==dx*n && d.dy==dy*n);
        return d.exit;
    };
    // One fast flick, the synthetic rebase and an immediate click stay on the phone.
    CHECK(!step(360,false,30));
    CHECK(!step(0,false,350));
    CHECK(!step(0,true,360));
    for(int i=0;i<12;++i) CHECK(!step(26,true,400+40*i));
    CHECK(!step(0,true,900)); // button up
    CHECK(!step(230,false,930));
    CHECK(!step(50,false,1020));
    CHECK(!step(45,false,1110));
    CHECK(!step(30,false,1530)); // pause
    CHECK(!step(70,false,1620));
    CHECK(!step(-2,false,1670)); // reverse
    CHECK(!step(30,false,1750));
    CHECK(!step(65,false,1830));
    CHECK(!step(65,false,1910));
    CHECK(step(65,false,2000));
    CHECK(PtInRect(&s.neighbor,s.back(m.logical)));
}
int main(){
    direction(0,3,1720,-1,0);
    direction(1,1916,1720,1,0);
    direction(3,930,1083,0,-1);
    direction(4,930,2276,0,1);
    auto s=panel(3);
    Motion m;
    m.begin({620,1080});
    auto d=m.sample(s,{620,1080},false,20);
    CHECK(!d.exit && m.anchor.y>1400 && m.logical.y==1080);
    // Tiny corrections and horizontal aiming cannot accumulate an exit.
    for(int i=0;i<30;++i) {
        CHECK(!m.sample(s,{m.anchor.x+5,m.anchor.y-1},false,40+i*55).exit);
    }
    CHECK(s.back(m.logical).x==770);
    // A tiny sideways jitter between outward events is normal with real mice.
    m.begin({930,1080});
    CHECK(!m.sample(s,{930,1080},false,1).exit);
    for(int i=0;i<3;++i){
        CHECK(!m.sample(s,{m.anchor.x,m.anchor.y-50},false,100+i*90).exit);
        CHECK(!m.sample(s,{m.anchor.x+1,m.anchor.y},false,130+i*90).exit);
    }
    CHECK(m.sample(s,{m.anchor.x,m.anchor.y-50},false,370).exit);
    // Continuous diagonal travel beyond a corner still reaches the display above.
    m.begin({1919,1080});
    CHECK(!m.sample(s,{1919,1080},false,1).exit);
    for(int i=0;i<3;++i)
        CHECK(!m.sample(s,{m.anchor.x+10,m.anchor.y-50},false,100+i*90).exit);
    CHECK(m.sample(s,{m.anchor.x+10,m.anchor.y-50},false,370).exit);
    CHECK(m.destination(s).x==1919 && m.destination(s).y==1056);
    // No real display exists over the right half of this edge.
    s.neighbor.right=960; s.edges[0].monitor=s.neighbor;
    m.begin({1530,1080});
    for(int i=0;i<12;++i)
        CHECK(!m.sample(s,{m.anchor.x,std::max(1080L,m.anchor.y-65)},false,50*i).exit);
    // At a corner use the monitor being pushed towards, even if equally close.
    s.edges.push_back({0,{-1920,1080,0,2280}});
    m.begin({0,1080});
    CHECK(!m.sample(s,{0,1080},false,1).exit);
    for(int i=0;i<3;++i)
        CHECK(!m.sample(s,{m.anchor.x-55,m.anchor.y},false,100+80*i).exit);
    CHECK(m.sample(s,{m.anchor.x-55,m.anchor.y},false,360).exit);
    CHECK(m.destination(s).x==-24);
    std::puts("PASS four return directions, quick flick, click, drag, pause, aim, seams and rebase");
}
