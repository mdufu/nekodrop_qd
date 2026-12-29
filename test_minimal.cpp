#include "protocol.h"
#include <cstdio>

#define CHECK(...) do { if (!(__VA_ARGS__)) { std::fprintf(stderr,"Fail at line %d\n",__LINE__); return 1; } } while(false)

static int verify(nm::hid::Format format, bool wheel) {
    using namespace nm::hid;
    auto map=descriptor(format);
    CHECK(reference(format) == std::array<std::uint8_t,2>{0,1});
    unsigned page=0, usage=0, rangeLo=0, rangeHi=0, count=0, width=0, depth=0, bits=0;
    int low=0, high=0;
    for (std::size_t i=0; i<map.size();) {
        const auto item=map[i++];
        if (item==0xc0) { CHECK(depth>0); --depth; continue; }
        CHECK(item!=0x85 && (item&3)==1 && i<map.size());
        const auto value=map[i++];
        switch (item) {
        case 0x05: page=value; break;
        case 0x09: usage=(usage<<8)|value; break;
        case 0x19: rangeLo=value; break;
        case 0x29: rangeHi=value; break;
        case 0x15: low=value>127 ? value-256 : value; break;
        case 0x25: high=value; break;
        case 0x75: width=value; break;
        case 0x95: count=value; break;
        case 0xa1:
            CHECK(page==1 && depth<2 && usage==2-depth && value==1-depth);
            ++depth; usage=0; break;
        case 0x81:
            CHECK(depth==2);
            if (bits==0) {
                CHECK(page==9 && rangeLo==1 && rangeHi==3 && low==0 && high==1);
                CHECK(width==1 && count==3 && value==2);
            } else if (bits==3) {
                CHECK(width*count==5 && (value&1));
            } else {
                CHECK(bits==8 && page==1 && low==-127 && high==127);
                CHECK(usage==(wheel ? 0x303138u : 0x3031u));
                CHECK(width==8 && count==(wheel ? 3u : 2u) && value==6);
            }
            bits+=width*count; usage=rangeLo=rangeHi=0; break;
        default: CHECK(false);
        }
    }
    CHECK(bits==(wheel ? 32u : 24u) && !depth);
    CHECK(bits==wireSize(format,false)*8 && wireSize(format,true)==3);
    std::printf("PASS %zu-byte descriptor, no ID, 00 01 reference, 3 buttons, 5 padding bits, relative signed XY%s\n",map.size(),wheel?" + wheel":"");
    return 0;
}

int main() {
    CHECK(verify(nm::hid::Format::Basic,false)==0);
    CHECK(verify(nm::hid::Format::Wheel,true)==0);
}
