#include "gatt.h"
#include <cstdio>
#include <vector>
using namespace nm;
#define CHECK(...) do { if(!(__VA_ARGS__)) { std::fprintf(stderr,"FAIL at %d: %s\n",__LINE__,#__VA_ARGS__); return 1; } } while(false)
template<class T> constexpr bool hasDiagnostics() {
    return requires(T p) { p.boot; p.dual; p.mapReads; p.keyboard; p.keyboardClient; };
}
// Only the WinRT accessors consumed by the subscription filter are simulated.
using Life=ble::GattSessionStatus;
struct TestLink {
    const wchar_t* id;
    Life life=Life::Active;
    HRESULT lookupError=S_OK;
    explicit operator bool() const { return id!=nullptr; }
    TestLink Session() const {
        if (FAILED(lookupError)) throw winrt::hresult_error(lookupError);
        return *this;
    }
    TestLink DeviceId() const { return *this; }
    winrt::hstring Id() const { return id; }
    Life SessionStatus() const { return life; }
};
struct Clients {
    std::vector<TestLink> list;
    size_t Size() const { return list.size(); }
    TestLink GetAt(uint32_t i) const { return list.at(i); }
};
int reconnect() {
    using namespace ble;
    auto empty=scanSubscribers(Clients{});
    auto old=scanSubscribers(Clients{{{L"old",Life::Closed}}});
    auto fresh=scanSubscribers(Clients{{{L"old",Life::Closed},{L"now"}}});
    auto two=scanSubscribers(Clients{{{L"a"},{L"b"}}});
    auto unknown=scanSubscribers(Clients{{{nullptr}}});
    CHECK(old.empty() && empty.empty());
    CHECK(!fresh.empty() && !fresh.unknown && !fresh.multiple && fresh.id==L"now");
    CHECK(fresh.client.Id()==L"now" && two.multiple && !two.empty());
    CHECK(unknown.unknown && !unknown.empty());
    CHECK(!scanSubscribers(Clients{{{L""}}}).empty());
    CHECK(scanSubscribers(Clients{{{L"old",Life::Closed,RO_E_CLOSED},{L"now"}}}).id==L"now");
    CHECK(scanSubscribers(Clients{{{L"?",Life::Active,E_ACCESSDENIED},{L"now"}}}).unknown);
    CHECK(canRefresh(old,empty,6,6) && !canRefresh(old,empty,6,7));
    CHECK(!canRefresh(empty,fresh,6,6) && !canRefresh(two,empty,6,6));
    CHECK(!canRefresh(unknown,empty,6,6));
    CHECK(canRefresh(old,empty,old,6,6));
    CHECK(!canRefresh(old,empty,fresh,6,6));
    CHECK(!canRefresh(empty,old,unknown,6,6));
    CHECK(!canRefresh(empty,empty,old,6,7));
    auto other=scanSubscribers(Clients{{{L"other"}}});
    using hid::Channel;
    auto both=inputRoute(fresh,empty,fresh,{});
    CHECK(both.mouse==Channel::Report && both.keyboard);
    CHECK(inputRoute(fresh,fresh,fresh,uint8_t(1)).keyboard);
    CHECK(!inputRoute(fresh,fresh,fresh,uint8_t(0)).keyboard);
    CHECK(inputRoute(fresh,fresh,fresh,uint8_t(0)).mouse==Channel::Boot);
    CHECK(!inputRoute(empty,fresh,fresh,{}).keyboard);
    CHECK(inputRoute(fresh,empty,old,{}).mouse==Channel::Report);
    CHECK(!inputRoute(fresh,empty,old,{}).keyboard);
    CHECK(!inputRoute(empty,empty,fresh,{}).keyboard);
    CHECK(inputRoute(empty,empty,fresh,{}).mouse==Channel::None);
    CHECK(inputRoute(fresh,empty,unknown,{}).mouse==Channel::None);
    CHECK(inputRoute(unknown,fresh,fresh,{}).mouse==Channel::None);
    CHECK(inputRoute(fresh,empty,two,{}).mouse==Channel::Multiple);
    CHECK(inputRoute(fresh,empty,other,{}).mouse==Channel::Multiple);
    CHECK(inputRoute(empty,fresh,other,uint8_t(0)).mouse==Channel::Multiple);
    CHECK(inputRoute(fresh,other,fresh,uint8_t(1)).mouse==Channel::Multiple);
    CHECK(!inputRoute(fresh,other,fresh,uint8_t(1)).keyboard);

    DeviceState<TestLink> d;
    CHECK(d.write({L"same"},false,0) && d.suspended);
    CHECK(d.write({L"same"},true,0) && d.suspended && d.mode==0);
    CHECK(!d.expire() && !d.write({L"same"},false,0));
    d.session.life=Life::Closed;
    CHECK(d.write({L"same"},true,1) && !d.suspended && d.mode==1);
    d.session.life=Life::Closed;
    CHECK(d.expire() && !d.suspended && !d.mode && !d.session);
    CHECK(!d.expire());
    using Status=GattCommunicationStatus;
    CHECK(notifyError(Status::Success,false)==S_OK);
    CHECK(notifyError(Status::Unreachable,false)==HRESULT_FROM_WIN32(ERROR_CONNECTION_ABORTED));
    CHECK(notifyError(Status::AccessDenied,false)==E_ACCESSDENIED);
    CHECK(notifyError(Status::ProtocolError,true)==HRESULT_FROM_WIN32(ERROR_INVALID_DATA));
    CHECK(notifyError(Status::Success,true)==HRESULT_FROM_WIN32(ERROR_INVALID_DATA));
    return 0;
}
static int combo() {
    using namespace hid;
    auto map=descriptor(Format::Combo);
    CHECK(reference(Format::Combo)==std::array<uint8_t,2>{1,1});
    CHECK(keyboardReference==std::array<uint8_t,2>{2,1});
    CHECK(map.size()>reportMap.size() && std::equal(reportMap.begin(),reportMap.end(),map.begin()));
    // Parse short HID items independently of the report-byte encoders.
    int page=0,usage=0,depth=0,id=0,bits=0,size=0,count=0,lo=0,hi=0;
    int app=0,inputs=0;
    for (size_t i=0;i<map.size();) {
        auto tag=map[i++];
        if (tag==0xc0) {
            CHECK(depth>0);
            if (--depth==0) CHECK((id==1 && bits==32) || (id==2 && bits==64));
            continue;
        }
        CHECK((tag&3)==1 && i<map.size());
        auto v=map[i++];
        switch (tag) {
        case 0x05: page=v; break;
        case 0x09: usage=v; break;
        case 0xa1:
            if (!depth++) {
                CHECK(v==1 && page==1 && usage==(app ? 6 : 2));
                ++app; id=bits=0;
            }
            break;
        case 0x85: CHECK(!id && v==app); id=v; break;
        case 0x75: size=v; break;
        case 0x95: count=v; break;
        case 0x19: lo=v; break;
        case 0x29: hi=v; break;
        case 0x81:
            CHECK(id==app && id!=0);
            if(id==2) {
                CHECK(page==7);
                if(!inputs) CHECK(v==2 && size==1 && count==8 && lo==0xe0 && hi==0xe7);
                if(inputs==1) CHECK(v==1 && size==8 && count==1);
                if(inputs==2) CHECK(v==0 && size==8 && count==6 && lo==0 && hi==0x65);
                ++inputs;
            }
            bits+=size*count;
            break;
        }
    }
    CHECK(!depth && app==2 && inputs==3);
    MapProgress progress;
    for(size_t start=0;start<map.size();start+=22) {
        auto slice=part(map,start,22);
        CHECK(slice && slice->size()<=22 && slice->data()==map.data()+start);
        progress.responded(start,slice->size(),map.size());
    }
    CHECK(progress.reads==1);
    const KeyReport keys{0x80,0,4,5,6,7,8,0x65};
    auto buffer=ble::bytes(keys);
    CHECK(buffer.Length()==8 && std::equal(keys.begin(),keys.end(),buffer.data()));
    return 0;
}
int main() {
    CHECK(hasDiagnostics<ble::Peer>());

    using namespace hid;
    CHECK(route(L"",L"",{})==Channel::None);
    CHECK(route(L"one",L"",{})==Channel::Report);
    CHECK(route(L"",L"one",{})==Channel::Boot);
    CHECK(route(L"one",L"one",{})==Channel::Report);
    CHECK(route(L"one",L"one",uint8_t(0))==Channel::Boot);
    CHECK(route(L"one",L"one",uint8_t(1))==Channel::Report);
    CHECK(route(L"one",L"two",uint8_t(0))==Channel::Multiple);
    CHECK(route(L"one",L"",uint8_t(0))==Channel::None);
    CHECK(route(L"",L"one",uint8_t(1))==Channel::None);
    Report r{4,255,12,1};
    auto normal=payload(r,false), boot=payload(r,true);
    CHECK(normal.size()==4 && normal[0]==4 && normal[1]==255 && normal[2]==12 && normal[3]==1);
    CHECK(boot.size()==3 && boot[0]==4 && boot[1]==255 && boot[2]==12);
    CHECK(reference(Format::Wide)==std::array<uint8_t,2>{2,1});
    CHECK(reference(Format::Narrow)==std::array<uint8_t,2>{1,1});
    CHECK(reference(Format::Basic)==std::array<uint8_t,2>{0,1});
    CHECK(reference(Format::Wheel)==std::array<uint8_t,2>{0,1});
    CHECK(wireSize(Format::Wheel,false)==4 && wireSize(Format::Wheel,true)==3);
    CHECK(wireSize(Format::Basic,false)==3 && wireSize(Format::Wide,false)==6);
    CHECK(wireSize(Format::Narrow,false)==4 && wireSize(Format::Wide,true)==3);
    CHECK(std::ranges::find(descriptor(Format::Basic),0x85)==descriptor(Format::Basic).end());
    CHECK(allowProbe(Report{0,0,28,0},1,true,true));
    CHECK(allowProbe(Report{0,0,228,0},1,true,true));
    CHECK(!allowProbe(Report{0,0,28,0},2,true,true));
    CHECK(!allowProbe(Report{0,0,28,0},1,false,true));
    CHECK(!allowProbe(Report{0,0,28,0},1,true,false));
    CHECK(!allowProbe(Report{1,0,28,0},1,true,true));
    CHECK(!allowProbe(Report{0,0,28,1},1,true,true));
    CHECK(!allowProbe(Report{0,1,28,0},1,true,true));
    CHECK(!allowProbe(Report{0,0,29,0},1,true,true));
    MapProgress m;
    m.responded(0,22,54); m.responded(44,10,54);
    CHECK(m.reads==0);
    m.responded(22,22,54); m.responded(44,10,54); m.responded(54,0,54);
    CHECK(m.reads==1);
    m.responded(0,54,54);
    CHECK(m.reads==2);
    CHECK(widePayload(r)==std::array<uint8_t,6>{4,255,255,12,0,1});
    CHECK(widePayload(Report{})==std::array<uint8_t,6>{});
    for (int dx=-127;dx<=127;++dx) for (int dy=-127;dy<=127;++dy) {
        const auto value=widePayload(Report{7,uint8_t(dx),uint8_t(dy),0xff});
        CHECK(value[0]==7 && value[5]==0xff);
        CHECK(int16_t(value[1]|value[2]<<8)==dx && int16_t(value[3]|value[4]<<8)==dy);
    }
    winrt::init_apartment();
    CHECK(combo()==0);
    CHECK(reconnect()==0);
    for(int direction : {-127,-1,0,1,127}) {
        const Report input{3,0x81,0x7F,uint8_t(direction)};
        for(auto format : {Format::Basic,Format::Wheel,Format::Narrow,Format::Wide,Format::Combo}) {
            for(bool useBoot : {false,true}) {
                auto buffer=ble::reportBytes(input,format,useBoot);
                CHECK(buffer.Length()==wireSize(format,useBoot));
                if (useBoot || format==Format::Basic) {
                    CHECK(buffer.Length()==3 && std::equal(input.begin(),input.begin()+3,buffer.data()));
                } else if (format==Format::Wide) {
                    auto encoded=widePayload(input);
                    CHECK(buffer.Length()==6 && std::equal(encoded.begin(),encoded.end(),buffer.data()));
                } else {
                    CHECK(buffer.Length()==4 && std::equal(input.begin(),input.end(),buffer.data()));
                }
            }
        }
    }
    auto wire=ble::bytes(normal);
    CHECK(wire.Length()==4 && std::equal(normal.begin(),normal.end(),wire.data()));
    auto w=ble::bytes(boot);
    CHECK(w.Length()==3 && std::equal(boot.begin(),boot.end(),w.data()));
    CHECK(part(reportMap,0,22)->size()==22);
    CHECK(part(reportMap,22,22)->front()==reportMap[22]);
    CHECK(part(reportMap,44,22)->size()==10);
    CHECK(part(reportMap,54,22)->empty());
    CHECK(!part(reportMap,55,22));
    CHECK(part(reportMap,0,0)->size()==54);
    std::puts("PASS combo report map, single-peer routes, stale sessions, refresh guards, notification bytes, read offsets");

}
