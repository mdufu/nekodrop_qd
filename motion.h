#pragma once
#include "displays.h"

namespace nm::screen {
// The iPhone accepts relative reports and never returns its position. Keep
// Windows travel (logical) separate from the hidden cursor (anchor), so the
// phone can keep receiving motion even after Windows reaches a screen edge.
class Motion {
    Edge pushing{};
    ULONGLONG since=0, last=0;
    LONG distance=0;
    bool exiting=false;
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
    POINT anchor{},logical{};
    void begin(POINT p) { *this=Motion{}; anchor=logical=p; }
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
        distance+=extra;
        exiting=now-since>=240 && distance>=150;
        return {dx,dy,exiting};
    }
};
}
