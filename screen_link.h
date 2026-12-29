#pragma once
#include "ipc.h"
#include <optional>

namespace nm::screen {
// Filter only the requested monitor lifetime. The input handlers always see
// the original stage and session, including the very first suspended tick.
class LinkGate {
    static constexpr ULONGLONG attachMs=550, lossMs=10000;
    std::optional<ULONGLONG> readySince, lostSince;
    int requested=2;
public:
    void reset() {
        readySince.reset();
        lostSince.reset();
        requested=2;
    }
    int update(Stage stage,int preference,ULONGLONG now) {
        if(preference!=0 && preference!=1) {
            reset();
        } else if(stage==Stage::Ready || stage==Stage::Captured) {
            lostSince.reset();
            if(!readySince) readySince=now;
            if(requested!=2 || now-*readySince>=attachMs) requested=preference;
        } else if(stage==Stage::Suspended) {
            // HID Suspend retains its subscription. Preserve the existing
            // request without creating or repositioning a monitor.
            readySince.reset();
            lostSince.reset();
        } else if(requested!=2 && (stage==Stage::Pairing || stage==Stage::Starting)) {
            readySince.reset();
            if(!lostSince) lostSince=now;
            if(now-*lostSince>=lossMs) reset();
        } else {
            reset();
        }
        return requested;
    }
};
}
