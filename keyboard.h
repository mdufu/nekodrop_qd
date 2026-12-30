#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>

namespace nm {
// HID keyboard input: modifier bits, reserved byte and six concurrent usages.
// The BLE Report Reference identifies this report outside the payload.
using KeyReport = std::array<std::uint8_t,8>;

class KeyboardState {
    KeyReport keys{};
    static constexpr unsigned ctrlMask=0x11, space=0x2c;
    bool mapCtrl=true, switchingInput=false;
    void updateInputSwitch() {
        // iOS keeps the keyboard picker open while Control is held, including
        // between Space taps. Do not release it until the last Ctrl goes up.
        if(!(keys[0]&ctrlMask)) switchingInput=false;
        else if(mapCtrl && !(keys[0]&~ctrlMask) &&
                std::find(keys.begin()+2,keys.end(),space)!=keys.end())
            switchingInput=true;
    }
    // A key rejected at rollover stays ignored until its own release. A later
    // typematic repeat must not insert it after a slot becomes free.
    std::bitset<0x66> overflow;

    // USB usage page 7 to Windows set-1 make codes, in usage order. Physical
    // positions let the receiving device apply its own layout and input method.
    // https://learn.microsoft.com/windows/win32/inputdev/about-keyboard-input#scan-codes
    struct Key { unsigned scan, vk; };
    static constexpr Key ordinary[]={
        /* 04 */ {0x1e,'A'}, {0x30,'B'}, {0x2e,'C'}, {0x20,'D'},
        /* 08 */ {0x12,'E'}, {0x21,'F'}, {0x22,'G'}, {0x23,'H'},
        /* 0c */ {0x17,'I'}, {0x24,'J'}, {0x25,'K'}, {0x26,'L'},
        /* 10 */ {0x32,'M'}, {0x31,'N'}, {0x18,'O'}, {0x19,'P'},
        /* 14 */ {0x10,'Q'}, {0x13,'R'}, {0x1f,'S'}, {0x14,'T'},
        /* 18 */ {0x16,'U'}, {0x2f,'V'}, {0x11,'W'}, {0x2d,'X'},
        /* 1c */ {0x15,'Y'}, {0x2c,'Z'}, {0x02,'1'}, {0x03,'2'},
        /* 20 */ {0x04,'3'}, {0x05,'4'}, {0x06,'5'}, {0x07,'6'},
        /* 24 */ {0x08,'7'}, {0x09,'8'}, {0x0a,'9'}, {0x0b,'0'},
        /* 28 */ {0x1c,VK_RETURN}, {}, {0x0e,VK_BACK}, {0x0f,VK_TAB},
        /* 2c */ {0x39,VK_SPACE}, {0x0c,VK_OEM_MINUS}, {0x0d,VK_OEM_PLUS}, {0x1a,VK_OEM_4},
        /* 30 */ {0x1b,VK_OEM_6}, {0x2b,VK_OEM_5}, {}, {0x27,VK_OEM_1},
        /* 34 */ {0x28,VK_OEM_7}, {0x29,VK_OEM_3}, {0x33,VK_OEM_COMMA}, {0x34,VK_OEM_PERIOD},
        /* 38 */ {0x35,VK_OEM_2}, {0x3a,VK_CAPITAL}, {0x3b,VK_F1}, {0x3c,VK_F2},
        /* 3c */ {0x3d,VK_F3}, {0x3e,VK_F4}, {0x3f,VK_F5}, {0x40,VK_F6},
        /* 40 */ {0x41,VK_F7}, {0x42,VK_F8}, {0x43,VK_F9}, {0x44,VK_F10},
        /* 44 */ {0x57,VK_F11}, {0x58,VK_F12}, {0xe037,VK_SNAPSHOT}, {0x46,VK_SCROLL},
        /* 48 */ {0xe046,VK_PAUSE}, {0xe052,VK_INSERT}, {0xe047,VK_HOME}, {0xe049,VK_PRIOR},
        /* 4c */ {0xe053,VK_DELETE}, {0xe04f,VK_END}, {0xe051,VK_NEXT}, {0xe04d,VK_RIGHT},
        /* 50 */ {0xe04b,VK_LEFT}, {0xe050,VK_DOWN}, {0xe048,VK_UP}, {0x45,VK_NUMLOCK},
        /* 54 */ {0xe035,VK_DIVIDE}, {0x37,VK_MULTIPLY}, {0x4a,VK_SUBTRACT}, {0x4e,VK_ADD},
        /* 58 */ {0xe01c,VK_RETURN}, {0x4f,VK_NUMPAD1}, {0x50,VK_NUMPAD2}, {0x51,VK_NUMPAD3},
        /* 5c */ {0x4b,VK_NUMPAD4}, {0x4c,VK_NUMPAD5}, {0x4d,VK_NUMPAD6}, {0x47,VK_NUMPAD7},
        /* 60 */ {0x48,VK_NUMPAD8}, {0x49,VK_NUMPAD9}, {0x52,VK_NUMPAD0}, {0x53,VK_DECIMAL},
        /* 64 */ {0x56,VK_OEM_102}, {0xe05d,VK_APPS}
    };
    static_assert(std::size(ordinary)==0x66-4);

    static unsigned usage(unsigned vk,unsigned scan,bool extended) {
        if((scan>>8)==0xe0) { extended=true; scan&=0xff; }
        if(!vk || vk>=0xff || scan==0x01 || scan==0x5b || scan==0x5c) return 0;
        switch(vk) {
        case VK_ESCAPE: case VK_LWIN: case VK_RWIN:
        case VK_PACKET: case VK_PROCESSKEY: return 0;
        case VK_LCONTROL: return 0xe0;
        case VK_RCONTROL: return 0xe4;
        case VK_CONTROL: return extended ? 0xe4 : 0xe0;
        case VK_LSHIFT: return 0xe1;
        case VK_RSHIFT: return 0xe5;
        case VK_SHIFT: return scan==0x36 ? 0xe5 : 0xe1;
        case VK_LMENU: return 0xe2;
        case VK_RMENU: return 0xe6;
        case VK_MENU: return extended ? 0xe6 : 0xe2;
        // These keys have alternate make codes or share a scan code.
        case VK_SNAPSHOT: return 0x46;
        case VK_PAUSE: case VK_CANCEL: return 0x48;
        case VK_NUMLOCK: return 0x53;
        case VK_CLEAR: return 0x5d;
        case VK_RETURN: return extended ? 0x58 : 0x28;
        }
        if(scan>0xff) return 0;
        const unsigned physical=scan && extended ? 0xe000|scan : scan;
        unsigned byScan=0,byVk=0;
        for(unsigned i=0;i<std::size(ordinary);++i) {
            if(physical && ordinary[i].scan==physical) byScan=i+4;
            if(ordinary[i].vk==vk) byVk=i+4;
        }
        // Whitelist actual keyboard keys. Unrelated messages such as media
        // controls may reuse the low byte of a printable key's make code.
        if(!byVk) return 0;
        return byScan ? byScan : byVk;
    }
public:
    static bool supports(unsigned vk,unsigned scan,bool extended) {
        return usage(vk,scan,extended)!=0;
    }
    bool change(unsigned vk,unsigned scan,bool extended,bool down) {
        const unsigned id=usage(vk,scan,extended);
        if(!id) return false;
        if(id>=0xe0) {
            const unsigned bit=1u<<(id-0xe0);
            if(((keys[0]&bit)!=0)==down) return false;
            keys[0]^=static_cast<std::uint8_t>(bit);
            updateInputSwitch();
            return true;
        }
        if(overflow[id]) {
            if(!down) overflow.reset(id);
            return false;
        }
        for(std::size_t i=2;i<keys.size();++i) {
            if(keys[i]==id) {
                if(down) return false;
                for(;i+1<keys.size();++i) keys[i]=keys[i+1];
                keys.back()=0;
                return true;
            }
            if(!keys[i]) {
                if(!down) return false;
                keys[i]=static_cast<std::uint8_t>(id);
                if(id==space) updateInputSwitch();
                return true;
            }
        }
        if(down) overflow.set(id);
        return false;
    }
    KeyReport report() const {
        // Keep the physical state intact for repeats and either release order.
        // Left/right HID GUI (Command) are three bits above left/right Ctrl.
        const unsigned ctrl=keys[0]&ctrlMask;
        if(!mapCtrl || switchingInput || !ctrl) return keys;
        auto out=keys;
        out[0]=static_cast<std::uint8_t>((keys[0]&~ctrlMask) | (ctrl<<3));
        return out;
    }
    void reset(bool mapToCommand=true) {
        keys={}; overflow.reset();
        mapCtrl=mapToCommand;
        switchingInput=false;
    }
};

enum class KeyAction { Local, Forward, Consume, Exit };
// Only for the lifetime of an explicitly enabled live mouse capture.
inline KeyAction routePhysicalKey(KeyboardState& keys,bool controlling,
                                  unsigned vk,unsigned scan,unsigned flags) {
    if(!controlling || (flags&(LLKHF_INJECTED|LLKHF_LOWER_IL_INJECTED)))
        return KeyAction::Local;
    const bool down=!(flags&LLKHF_UP), extended=(flags&LLKHF_EXTENDED)!=0;
    if(vk==VK_ESCAPE || vk==VK_LWIN || vk==VK_RWIN ||
       ((vk==VK_TAB || vk==VK_F4) && ((flags&LLKHF_ALTDOWN) || (keys.report()[0]&0x44))))
        return down?KeyAction::Exit:KeyAction::Local;
    if(!KeyboardState::supports(vk,scan,extended)) return KeyAction::Local;
    if(keys.change(vk,scan,extended,down)) return KeyAction::Forward;
    // Let a key held before entry be released on the computer.
    return down?KeyAction::Consume:KeyAction::Local;
}
}
