#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <optional>

namespace nm {

// Queue packets use signed 8-bit deltas. Widen only at the BLE boundary.
using Report = std::array<std::uint8_t, 4>;
// In-memory totals for this capture only. Count completed HID movement
// after scaling, coalescing and compression. Never expose it through IPC.
struct Travel {
    std::int64_t x=0,y=0;
    void add(const Report& packet) {
        x+=std::int8_t(packet[1]);
        y+=std::int8_t(packet[2]);
    }
    bool operator==(const Travel&) const = default;
};
inline constexpr auto reportMap = std::to_array<std::uint8_t>({
    0x05,0x01, 0x09,0x02, 0xA1,0x01, 0x85,0x01, // Mouse application, ID 1
    0x09,0x01, 0xA1,0x00,                       // Pointer, physical collection
    0x05,0x09, 0x19,0x01, 0x29,0x03,             // Buttons 1..3
    0x15,0x00, 0x25,0x01, 0x95,0x03, 0x75,0x01, 0x81,0x02,
    0x95,0x01, 0x75,0x05, 0x81,0x01,             // Five padding bits
    0x05,0x01, 0x09,0x30, 0x09,0x31, 0x09,0x38, // X, Y, wheel
    0x15,0x81, 0x25,0x7F, 0x75,0x08, 0x95,0x03, 0x81,0x06,
    0xC0, 0xC0
});

// Mouse only. Give X/Y a separate relative field from the 8-bit wheel.
inline constexpr auto wideMap = std::to_array<std::uint8_t>({
    0x05,0x01, 0x09,0x02, 0xA1,0x01, 0x85,0x02,
    0x09,0x01, 0xA1,0x00,
    0x05,0x09, 0x19,0x01, 0x29,0x03, 0x15,0x00, 0x25,0x01,
    0x75,0x01, 0x95,0x03, 0x81,0x02,
    0x75,0x05, 0x95,0x01, 0x81,0x01,
    0x05,0x01, 0x09,0x30, 0x09,0x31,
    0x16,0x01,0x80, 0x26,0xFF,0x7F, 0x75,0x10, 0x95,0x02, 0x81,0x06,
    0x09,0x38, 0x15,0x81, 0x25,0x7F, 0x75,0x08, 0x95,0x01, 0x81,0x06,
    0xC0,0xC0
});

class Reports {
    static constexpr int capacity = 16;
    static constexpr int motionLimit = 8 * 127;
    struct Segment {
        unsigned buttons{};
        int x{}, y{}, wheel{};
        std::optional<std::array<std::uint8_t,8>> keys{};
        // Button transitions always occupy their own zero-motion report.
        bool edge() const { return !(x || y || wheel); }
        int cost() const {
            int peak = (std::max)({std::abs(x), std::abs(y), std::abs(wheel)});
            return edge() ? 1 : (peak + 126) / 127;
        }
    };
    std::array<Segment, capacity> segments{};
    int count = 0;
    unsigned lastSent = 0;
    int remainderX = 0, remainderY = 0, partialWheel = 0;

    static int scaled(int raw, int factor, int unit, int& remainder) {
        auto total = std::int64_t(raw) * factor + remainder;
        remainder = int(total % unit);
        return int(std::clamp<std::int64_t>(total / unit, -2*motionLimit, 2*motionLimit));
    }
    bool edge(unsigned mask) {
        if (count == capacity) return false;
        segments[count++] = Segment{mask};
        return true;
    }
    bool move(unsigned mask, int dx, int dy, int dw) {
        if (!(dx || dy || dw)) return true;
        if (!count || segments[count-1].edge()) {
            if (count == capacity) return false;
            segments[count++] = Segment{mask};
        }
        // Coalesce only within a single button state. Bound accumulated
        // motion when a high-DPI mouse produces data faster than BLE can send.
        auto& s = segments[count-1];
        s.x = std::clamp(s.x + dx, -motionLimit, motionLimit);
        s.y = std::clamp(s.y + dy, -motionLimit, motionLimit);
        s.wheel = std::clamp(s.wheel + dw, -motionLimit, motionLimit);
        if (s.edge()) --count; // equal and opposite motion cancelled
        return true;
    }
public:
    bool empty() const { return count == 0; }
    unsigned held() const { return lastSent; }
    void reset() { *this = Reports{}; }
    // A key transition is also a motion barrier: Ctrl+click and Shift+drag
    // must reach the phone in precisely the order in which they occurred.
    bool key(const std::array<std::uint8_t,8>& keys) {
        int pending=0;
        for(int i=0;i<count;++i) pending+=segments[i].cost();
        if(pending>=capacity || !edge(count ? segments[count-1].buttons:lastSent)) return false;
        segments[count-1].keys=keys;
        return true;
    }
    auto popKey() -> std::optional<std::array<std::uint8_t,8>> {
        if(!count || !segments[0].keys) return {};
        auto result=segments[0].keys;
        discard();
        return result;
    }

    // On overflow the whole sample is rejected. The caller must drop capture,
    // reset and send a neutral report to avoid a stuck button.
    bool input(int rawDx, int rawDy, int wheelDelta, unsigned buttons, int speed, bool reverse) {
        buttons &= 7;
        // Auto handoff already includes the Windows pointer gain. Leave room
        // for the phone's own acceleration, but keep the old 1:1 option.
        constexpr int eighths[]={3,5,8};
        int gain = eighths[std::clamp(speed, 0, 2)];
        Reports next = *this;
        int dx = scaled(rawDx, gain, 8, next.remainderX);
        int dy = scaled(rawDy, gain, 8, next.remainderY);
        int dw = scaled(wheelDelta, reverse ? -1 : 1, 120, next.partialWheel);
        unsigned prior = count ? segments[count-1].buttons : lastSent;
        // RAWMOUSE may carry both a delta and a transition. Keep that
        // delta inside the drag, and a simultaneous button swap atomic.
        bool release = (prior & ~buttons) != 0;
        if (prior != buttons && !release && !next.edge(buttons)) return false;
        if (!next.move(release ? prior : buttons, dx, dy, dw)) return false;
        if (release && !next.edge(buttons)) return false;
        int pending = 0;
        for (int i = 0; i < next.count; ++i) pending += next.segments[i].cost();
        if (pending > capacity) return false;
        *this = next;
        return true;
    }

    std::optional<Report> pop() { return take(false); }
    std::optional<Report> popLive() { return take(true); }
private:
    void discard() {
        --count;
        for(int i=0;i<count;++i) segments[i]=segments[i+1];
        segments[count]={};
    }
    std::optional<Report> take(bool live) {
        if (!count || segments[0].keys) return {};
        auto& s = segments[0];
        // Compress only a free-pointer burst at dequeue time. Opposite samples
        // can still cancel while waiting for BLE. Preserve drag distance,
        // wheel steps and every button transition, even during a stall.
        if (live && !s.buttons) {
            constexpr int limit=2*127;
            const auto peak=(std::max)(std::abs(s.x),std::abs(s.y));
            if (peak>limit) {
                s.x=s.x*limit/peak;
                s.y=s.y*limit/peak;
            }
        }
        int pieces = s.cost();
        const int extent=(std::max)(std::abs(s.x),std::abs(s.y));
        const int motionPieces=live && !s.buttons ? (extent>127 ? 2:1) : pieces;
        // Split long diagonal moves proportionally so the cursor follows
        // the intended line. Keep the exact remainder for subsequent sends.
        auto step = [](int& value,int divisor) {
            int n = value / divisor;
            value -= n;
            return static_cast<std::uint8_t>(n);
        };
        lastSent = s.buttons;
        Report out{static_cast<std::uint8_t>(lastSent), step(s.x,motionPieces),
                   step(s.y,motionPieces), step(s.wheel,pieces)};
        if (pieces == 1) discard();
        return out;
    }
};
} // namespace nm
