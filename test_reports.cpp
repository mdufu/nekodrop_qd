#include "reports.h"
#include <climits>
#include <cstdio>
#include <random>
#include <span>
#include <vector>

using namespace nm;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); std::exit(1); } } while (0)

static void checkMap(std::span<const std::uint8_t> descriptor, int expectedId) {
    // Decode HID short items independently of either notification encoder.
    const bool wide=expectedId==2;
    int id = 0, page = 0, size = 0, count = 0, bits = 0, min = 0, max = 0, depth = 0;
    int firstButton=0, lastButton=0;
    std::vector<int> usages;
    for (std::size_t i = 0; i < descriptor.size();) {
        int item = descriptor[i++];
        if (item == 0xC0) { CHECK(--depth >= 0); continue; }
        int bytes=item & 3;
        CHECK((bytes==1 || bytes==2) && i+bytes<=descriptor.size());
        int val = descriptor[i++];
        if (bytes==2) val |= descriptor[i++]<<8;
        switch (item) {
            case 0x05: page = val; break;
            case 0x09: usages.push_back(val); break;
            case 0xA1:
                ++depth;
                CHECK(usages.size()==1 && usages[0]==3-depth && page==1 && val==2-depth);
                usages.clear();
                break;
            case 0x85: CHECK(!id && val==expectedId); id = val; break;
            case 0x19: firstButton=val; break;
            case 0x29: lastButton=val; break;
            case 0x15: min = val >= 128 ? val-256 : val; break;
            case 0x16: min = val >= 32768 ? val-65536 : val; break;
            case 0x25: case 0x26: max = val; break;
            case 0x75: size = val; break;
            case 0x95: count = val; break;
            case 0x81:
                CHECK(id == expectedId && depth == 2);
                if (bits==0) {
                    CHECK(page==9 && size==1 && count==3 && min==0 && max==1 && val==2);
                    CHECK(firstButton==1 && lastButton==3);
                }
                else if (bits==3) CHECK(size*count==5 && (val & 1));
                else if (!wide) {
                    CHECK(bits==8 && page==1 && size==8 && count==3 && min==-127 && max==127 && val==6);
                    CHECK((usages == std::vector<int>{0x30,0x31,0x38}));
                } else if (bits==8) {
                    CHECK(page==1 && size==16 && count==2 && min==-32767 && max==32767 && val==6);
                    CHECK((usages == std::vector<int>{0x30,0x31}));
                } else {
                    CHECK(bits==40 && page==1 && size==8 && count==1 && min==-127 && max==127 && val==6);
                    CHECK((usages == std::vector<int>{0x38}));
                }
                bits += size * count;
                usages.clear();
                break;
            default: CHECK(false);
        }
    }
    CHECK(depth==0 && bits==(wide?48:32) && sizeof(Report)==4);
}

static void expect(Reports& q, unsigned buttons, int dx=0, int dy=0, int wheel=0) {
    Report want{std::uint8_t(buttons),std::uint8_t(dx),std::uint8_t(dy),std::uint8_t(wheel)};
    CHECK(q.pop() == want && q.held() == buttons);
}

static void checkDrag() {
    Reports q;
    CHECK(q.empty() && !q.pop() && !q.held());
    CHECK(q.input(3,4,0,0,2,false));
    CHECK(q.input(2,-3,0,1,2,false));
    CHECK(q.input(4,0,120,1,2,false));
    CHECK(q.input(1,0,0,0,2,false));
    CHECK(q.input(-3,-4,0,0,2,false));
    CHECK(!q.held());
    expect(q,0,3,4);
    expect(q,1);
    expect(q,1,7,-3,1);
    expect(q,0);
    expect(q,0,-3,-4);
    CHECK(q.empty());
    for (unsigned mask : {1u,0u,1u,0u,2u,4u,7u,0u}) CHECK(q.input(0,0,0,mask,1,false));
    for (unsigned mask : {1u,0u,1u,0u,2u,4u,7u,0u}) expect(q,mask);
    CHECK(q.empty());
    CHECK(q.input(0,0,0,1,1,false));
    expect(q,1);
    CHECK(q.input(1,1,60,1,0,false));
    CHECK(q.empty() && q.held()==1);
    q.reset();
    CHECK(q.input(1,1,60,0,0,false));
    CHECK(q.empty() && !q.held());
    CHECK(q.input(2,-1,60,0,0,false));
    expect(q,0,1,0,1);
    q.reset(); // The next drag starts a new capture at 1:1.
    CHECK(q.input(-1,1,30,0,2,true));
    expect(q,0,-1,1);
    CHECK(q.input(-1,1,90,0,2,true));
    expect(q,0,-1,1,-1);
    CHECK(q.input(-10,0,0,0,1,false));
    CHECK(q.input(10,0,0,0,1,false));
    CHECK(q.empty());
}

static int signedValue(unsigned byte) { return byte < 128 ? int(byte) : int(byte)-256; }

static void checkLimits() {
    Reports q;
    for (int i=0; i<16; ++i) CHECK(q.input(0,0,0,1-(i%2),1,false));
    CHECK(!q.input(1,1,0,1,1,false));
    for (int i=0; i<16; ++i) expect(q,1-(i%2));
    CHECK(q.empty());
    CHECK(q.input(INT_MAX,INT_MIN,INT_MIN,0,2,true));
    CHECK(!q.input(1016,0,0,1,2,false)); // 8 motion + 1 edge + 8 motion
    for (int i=0; i<8; ++i) expect(q,0,127,-127,127);
    CHECK(q.empty());
    CHECK(q.input(0,0,0,0xFF,1,false));
    expect(q,7);
}

static void checkMotion() {
    std::mt19937 random(42);
    std::uniform_int_distribution<int> delta(-150,150);
    Reports q;
    for (int i=0; i<10000; ++i) {
        q.reset();
        const int factors[3]={3,5,8};
        int speed=i%3, gain=factors[speed], x=0, y=0, w=0;
        bool reverse = (i%2)!=0;
        for (int j=0; j<4; ++j) {
            int dx=delta(random), dy=delta(random), dw=delta(random)*100;
            CHECK(q.input(dx,dy,dw,0,speed,reverse));
            x += dx; y += dy; w += dw;
        }
        int sentX=0, sentY=0, sentW=0, n=0;
        while (auto r=q.pop()) {
            CHECK(++n<=8 && (*r)[0]==0);
            for (auto b:*r) CHECK(b!=128);
            sentX+=signedValue((*r)[1]);
            sentY+=signedValue((*r)[2]);
            sentW+=signedValue((*r)[3]);
        }
        // Truncation carries signed remainders through changes in direction.
        CHECK(std::abs(x*gain - sentX*8)<8 && std::abs(y*gain - sentY*8)<8);
        CHECK(std::abs(w*(reverse?-1:1) - sentW*120)<120);
    }
}

static void smallSteps() {
    Reports q;
    for(int speed=0;speed<3;++speed) {
        q.reset();
        for(int i=0;i<8;++i) CHECK(q.input(1,-1,15,0,speed,false));
        int n=speed==0 ? 3 : speed==1 ? 5 : 8;
        expect(q,0,n,-n,1);
        CHECK(q.empty());
    }
}

static void liveMotion() {
    Reports q;
    // Motion fits exactly, including both signed remainders at standard gain.
    for(int i=0;i<8;++i) CHECK(q.input(1,-1,15,0,1,true));
    CHECK(q.popLive()==(Report{0,5,251,255}));
    CHECK(q.empty());
    CHECK(q.input(254,-71,0,0,2,false));
    CHECK(q.popLive()==(Report{0,127,221,0}));
    CHECK(q.popLive()==(Report{0,127,220,0}));
    // Collapsing a burst must not drop a click, a wheel step or drag precision.
    CHECK(q.input(1000,-500,240,0,2,true));
    CHECK(q.input(400,0,0,1,2,false));
    CHECK(q.input(0,0,0,0,2,false));
    CHECK(q.popLive()==(Report{0,127,193,255}));
    CHECK(q.popLive()==(Report{0,127,192,255}));
    CHECK(q.popLive()==(Report{1,0,0,0}));
    for(int i=0;i<4;++i) CHECK(q.popLive()==(Report{1,100,0,0}));
    CHECK(q.popLive()==Report{} && q.empty());
    // Equal and opposite samples cancel before clipping, including during a stall.
    CHECK(q.input(-900,360,0,0,2,false));
    CHECK(q.input(900,-360,0,0,2,false));
    CHECK(!q.popLive());
    CHECK(q.input(-800,400,120*400,0,2,false));
    int x=0,y=0,w=0,n=0;
    while(auto r=q.popLive()) {
        if(++n>2) CHECK(!(*r)[1] && !(*r)[2]);
        x+=signedValue((*r)[1]); y+=signedValue((*r)[2]); w+=signedValue((*r)[3]);
    }
    CHECK(n==4 && x==-254 && y==127 && w==400);
}

int main() {
    liveMotion();
    checkMap(reportMap,1); checkMap(wideMap,2);
    checkDrag(); checkLimits(); checkMotion(); smallSteps();
    std::puts("PASS HID descriptors (ID 1: 8-bit XY, ID 2: 16-bit XY), button order, drag, scaling, wheel, reset, bounds, 10000 motion batches");
}
