#pragma once
#include "displays.h"
#include "reports.h"
#include "buffer.h"

namespace nm::screen {
// The host never returns its cursor position. Windows travel selects the
// correct physical seam, but only completed HID travel can arm a return.
class Motion {
    Travel seen{};
    ReturnBuffer threshold{};
    std::optional<POINT> estimate;
    Edge pushing{};
    ULONGLONG since=0, last=0;
    LONG distance=0;
    bool exiting=false;
    bool reached(const RECT& r,int side) const {
        if(!estimate) return false;
        switch(side) {
        case 0:return estimate->x==r.left;
        case 1:return estimate->x==r.right-1;
        case 3:return estimate->y==r.top;
        case 4:return estimate->y==r.bottom-1;
        default:return false;
        }
    }
    static LONG rebase(LONG x,LONG lo,LONG hi) {
        LONG pad=(hi-lo)/8;
        return x<lo+pad || x>=hi-pad ? lo+(hi-lo)/2 : x;
    }
    static LONG beyond(const Edge& edge,POINT p) {
        auto r=edge.monitor;
        if(p.y>=r.top && p.y<r.bottom) {
            if(edge.side==0) return r.right-p.x;
            if(edge.side==1) return p.x-r.left+1;
        }
        if(p.x>=r.left && p.x<r.right) {
            if(edge.side==3) return r.bottom-p.y;
            if(edge.side==4) return p.y-r.top+1;
        }
        return 0;
    }
public:
    struct Delta { LONG dx,dy; bool exit; };
    void buffer(int level) {threshold.level=std::clamp(level,0,100);}
    POINT anchor{},logical{};
    void begin(POINT p) {
        *this=Motion{};
        anchor=logical=p;
    }
    // Esc parks the host cursor toward the physical seam. Start at that
    // seam, without charging a synthetic half-screen for each new capture.
    void observe(const State& s,Travel total) {
        const auto& r=s.rect;
        if(!estimate) estimate=logical;
        estimate->x=LONG(std::clamp<std::int64_t>(estimate->x+(total.x-seen.x),r.left,r.right-1));
        estimate->y=LONG(std::clamp<std::int64_t>(estimate->y+(total.y-seen.y),r.top,r.bottom-1));
        seen=total;
    }
    POINT destination(const State& s) const {
        return exiting ? State::backAlong(logical,pushing) : s.back(logical);
    }
    Delta sample(const State& s,POINT p,bool inhibited,ULONGLONG now) {
        LONG dx=p.x-anchor.x, dy=p.y-anchor.y;
        auto r=s.rect;
        anchor={rebase(p.x,r.left,r.right),rebase(p.y,r.top,r.bottom)};
        POINT next{logical.x+dx,logical.y+dy};
        logical={std::clamp(next.x,r.left,r.right-1),std::clamp(next.y,r.top,r.bottom-1)};
        if (inhibited || now-last>140) distance=0;
        // A reposition can produce a zero-delta WM_MOUSEMOVE. It neither
        // advances the gesture nor interrupts a deliberate outward push.
        if (inhibited || (!dx && !dy)) return {dx,dy,false};
        Edge candidate{};
        LONG extra=0;
        for (auto& edge:s.edges) {
            // At a corner clamp the position along the edge, but measure
            // actual overflow in the perpendicular direction.
            const LONG n=beyond(edge,edge.side<2 ? POINT{next.x,logical.y} : POINT{logical.x,next.y});
            if (n>extra) { extra=n; candidate=edge; }
        }
        if (!extra) {
            // One-pixel lateral jitter between two upward samples must not
            // restart the timer. It also must not extend the gesture.
            const bool sideways=pushing.side<2 ? dx==0 && std::abs(dy)<=3 : dy==0 && std::abs(dx)<=3;
            if(!sideways) distance=0;
            return {dx,dy,false};
        }
        if (!distance || !(pushing==candidate)) {
            since=now;
            distance=0;
            pushing=candidate;
        }
        last=now;
        // Fast swipes to the status bar and slow targeting at the edge must
        // both stay on the device. Require sustained, deliberate overtravel.
        distance=std::min<LONG>(threshold.pixels(),distance+extra);
        // Accumulate the user's push immediately. Do not start the timer
        // again when a delayed BLE completion reaches the same edge.
        exiting=now-since>=ULONGLONG(threshold.ms()) && distance>=threshold.pixels() &&
                reached(r,pushing.side);
        return {dx,dy,exiting};
    }
};
}
