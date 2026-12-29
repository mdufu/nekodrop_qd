// Synthetic make/break sequences only. No window, keyboard or Bluetooth needed.
#include "keyboard.h"
#include <cstdio>
#include <cstdlib>

using nm::KeyboardState;
using nm::KeyReport;
static_assert(sizeof(KeyReport)==8);
#define CHECK(...) do { if(!(__VA_ARGS__)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#__VA_ARGS__); std::exit(1); } } while(false)

static void single(unsigned vk,unsigned scan,bool extended,unsigned usage) {
    KeyboardState state;
    CHECK(!state.change(vk,scan,extended,false));
    CHECK(state.change(vk,scan,extended,true));
    CHECK(state.report()==KeyReport{0,0,static_cast<std::uint8_t>(usage)});
    CHECK(!state.change(vk,scan,extended,true));
    CHECK(state.change(vk,scan,extended,false));
    CHECK(state.report()==KeyReport{});
    CHECK(!state.change(vk,scan,extended,false));
}

static void mapping() {
    for(unsigned i=0;i<26;++i) single('A'+i,0,false,4+i);
    for(unsigned i=0;i<10;++i) {
        single('0'+i,0,false,i ? 0x1d+i:0x27);
        single(VK_NUMPAD0+i,0,false,i ? 0x58+i:0x62);
    }
    for(unsigned i=0;i<12;++i) single(VK_F1+i,0,false,0x3a+i);
    // Alternate keyboard layout: 'A' in the physical position of Q.
    single('A',0x10,false,0x14);
    single('Z',0x15,false,0x1c);
    single(VK_RETURN,0x1c,false,0x28);
    single(VK_RETURN,0x1c,true,0x58);
    single(VK_BACK,0x0e,false,0x2a);
    single(VK_TAB,0x0f,false,0x2b);
    single(VK_SPACE,0x39,false,0x2c);
    single(VK_CAPITAL,0x3a,false,0x39);
    single(VK_NUMLOCK,0x45,true,0x53);
    single(VK_PAUSE,0x45,false,0x48);
    single(VK_SCROLL,0x46,false,0x47);
    single(VK_SNAPSHOT,0x37,true,0x46);
    single(VK_MULTIPLY,0x37,false,0x55);
    single(VK_DIVIDE,0x35,true,0x54);
    single(VK_OEM_2,0x35,false,0x38);
    single(VK_OEM_102,0x56,false,0x64);
    single(VK_APPS,0x5d,true,0x65);
    constexpr unsigned oem[]={VK_OEM_MINUS,VK_OEM_PLUS,VK_OEM_4,VK_OEM_6,VK_OEM_5,
        VK_OEM_1,VK_OEM_7,VK_OEM_3,VK_OEM_COMMA,VK_OEM_PERIOD,VK_OEM_2};
    for(unsigned i=0;i<std::size(oem);++i) single(oem[i],0,false,0x2d+i+(i>=5));
    // The keypad with Num Lock off and the navigation cluster share VKs.
    constexpr unsigned nav[]={VK_INSERT,VK_HOME,VK_PRIOR,VK_DELETE,VK_END,VK_NEXT,
        VK_RIGHT,VK_LEFT,VK_DOWN,VK_UP};
    constexpr unsigned scans[]={0x52,0x47,0x49,0x53,0x4f,0x51,0x4d,0x4b,0x50,0x48};
    constexpr unsigned pads[]={0x62,0x5f,0x61,0x63,0x59,0x5b,0x5e,0x5c,0x5a,0x60};
    for(unsigned i=0;i<std::size(nav);++i) {
        single(nav[i],scans[i],true,0x49+i);
        single(nav[i],scans[i],false,pads[i]);
        single(nav[i],0xe000|scans[i],false,0x49+i);
    }
}

static void modifiers() {
    KeyboardState state;
    CHECK(state.change(VK_CONTROL,0x1d,false,true));
    CHECK(state.change(VK_CONTROL,0x1d,true,true));
    CHECK(state.change(VK_SHIFT,0x2a,false,true));
    CHECK(state.change(VK_SHIFT,0x36,false,true));
    CHECK(state.change(VK_MENU,0x38,false,true));
    CHECK(state.change(VK_MENU,0x38,true,true));
    CHECK(state.report()==KeyReport{0x77});
    CHECK(!state.change(VK_RCONTROL,0,true,true));
    CHECK(state.change('A',0x1e,false,true));
    CHECK(state.report()==KeyReport{0x77,0,4});
    CHECK(state.change(VK_LCONTROL,0,false,false));
    CHECK(state.change(VK_RMENU,0,false,false));
    CHECK(state.report()==KeyReport{0x36,0,4});
    CHECK(state.change(VK_RSHIFT,0,false,false));
    CHECK(state.change(VK_LSHIFT,0,false,false));
    CHECK(state.change(VK_RCONTROL,0,false,false));
    CHECK(state.change(VK_LMENU,0,false,false));
    CHECK(state.report()==KeyReport{0,0,4});
    CHECK(state.change('A',0x1e,false,false));
    CHECK(state.report()==KeyReport{});
}

static void rollover() {
    KeyboardState state;
    for(unsigned i=0;i<6;++i) CHECK(state.change('A'+i,0,false,true));
    CHECK(!state.change('G',0,false,true));
    CHECK(state.change(VK_CONTROL,0xe01d,false,true));
    CHECK(state.report()==KeyReport{0x10,0,4,5,6,7,8,9});
    CHECK(state.change('C',0,false,false));
    CHECK(!state.change('G',0,false,true));
    CHECK(!state.change('G',0,false,false));
    CHECK(state.report()==KeyReport{0x10,0,4,5,7,8,9,0});
    CHECK(state.change('G',0,false,true));
    CHECK(state.report()==KeyReport{0x10,0,4,5,7,8,9,10});
    CHECK(!state.change('H',0,false,true));
    state.reset();
    CHECK(state.report()==KeyReport{});
    CHECK(!state.change(VK_RCONTROL,0,false,false));
    CHECK(state.change('H',0,false,true));
    state.reset();
    CHECK(state.report()==KeyReport{});
}

int main() {
    mapping();
    modifiers();
    rollover();
    KeyboardState state;
    using nm::KeyAction;
    CHECK(nm::routePhysicalKey(state,false,'A',30,0)==KeyAction::Local);
    CHECK(nm::routePhysicalKey(state,true,'A',30,LLKHF_INJECTED)==KeyAction::Local);
    CHECK(nm::routePhysicalKey(state,true,'A',30,LLKHF_UP)==KeyAction::Local);
    CHECK(nm::routePhysicalKey(state,true,VK_ESCAPE,1,0)==KeyAction::Exit);
    CHECK(nm::routePhysicalKey(state,true,VK_LWIN,0x5b,LLKHF_EXTENDED)==KeyAction::Exit);
    CHECK(nm::routePhysicalKey(state,true,VK_VOLUME_UP,0,0)==KeyAction::Local);
    CHECK(state.report()==KeyReport{});
    CHECK(nm::routePhysicalKey(state,true,'A',30,0)==KeyAction::Forward);
    CHECK(nm::routePhysicalKey(state,true,'A',30,0)==KeyAction::Consume);
    CHECK(nm::routePhysicalKey(state,true,'A',30,LLKHF_UP)==KeyAction::Forward);
    CHECK(nm::routePhysicalKey(state,true,VK_LMENU,0x38,0)==KeyAction::Forward);
    CHECK(nm::routePhysicalKey(state,true,VK_TAB,0x0F,0)==KeyAction::Exit);
    state.reset();
    for(unsigned vk:{0,VK_PACKET,VK_PROCESSKEY,VK_ESCAPE,VK_LWIN,VK_RWIN,
                     VK_VOLUME_UP,VK_F13,VK_LBUTTON,0xff,0x100}) {
        CHECK(!state.change(vk,0x1e,false,true));
        CHECK(!state.change(vk,0x1e,false,false));
    }
    CHECK(!state.change('A',0x01,false,true));
    CHECK(!state.change('A',0x5b,true,true));
    CHECK(state.report()==KeyReport{});
    std::puts("PASS HID keyboard mapping, modifiers, keypad, rollover, repeat, reset and reserved keys");
}
