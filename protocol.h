#pragma once
#include "reports.h"
#include "minimal.h"
#include <span>
#include <string_view>

namespace nm::hid {
enum class Format { Basic, Wide, Narrow, Wheel, Combo };
enum class Channel { None, Multiple, Report, Boot };

// Combo uses one Report characteristic per Report ID. Only the map and
// the two Report References carry the IDs. Neither notification is prefixed.
inline constexpr std::array<uint8_t,2> keyboardReference{2,1};
inline constexpr auto keyboardMap=std::to_array<uint8_t>({
    0x05,0x01, 0x09,0x06, 0xA1,0x01, 0x85,keyboardReference[0],
    0x05,0x07, 0x19,0xE0, 0x29,0xE7, 0x15,0x00, 0x25,0x01,
    0x75,0x01, 0x95,0x08, 0x81,0x02, // Left and right modifiers
    0x75,0x08, 0x95,0x01, 0x81,0x01, // Reserved
    0x19,0x00, 0x29,0x65, 0x15,0x00, 0x25,0x65,
    0x75,0x08, 0x95,0x06, 0x81,0x00, // Six simultaneous key usages
    0xC0
});
inline constexpr auto comboMap=[] {
    std::array<uint8_t,reportMap.size()+keyboardMap.size()> result{};
    auto next=std::copy(reportMap.begin(),reportMap.end(),result.begin());
    std::copy(keyboardMap.begin(),keyboardMap.end(),next);
    return result;
}();

// Treat two subscriptions by the same phone as a single device. An explicit
// protocol write wins over subscription order. Never duplicate an input.
inline Channel route(std::wstring_view report, std::wstring_view boot,
                     std::optional<uint8_t> mode) {
    if (!report.empty() && !boot.empty() && report!=boot) return Channel::Multiple;
    if (mode) {
        if (*mode==0) return boot.empty() ? Channel::None : Channel::Boot;
        if (*mode==1) return report.empty() ? Channel::None : Channel::Report;
        return Channel::None;
    }
    if (!report.empty()) return Channel::Report;
    return boot.empty() ? Channel::None : Channel::Boot;
}
inline std::span<const uint8_t> payload(Report const& r, bool boot) {
    // No report ID prefix on either characteristic. Boot has no scroll wheel.
    return {r.data(),boot ? 3u : 4u};
}
inline std::array<uint8_t,2> reference(Format format) {
    if (format==Format::Basic || format==Format::Wheel) return minimalReference;
    return {uint8_t(format==Format::Wide?2:1),1};
}
inline unsigned wireSize(Format format,bool boot) {
    return boot || format==Format::Basic ? 3u : (format==Format::Wide ? 6u:4u);
}
// The second Windows API is used only for a fixed buttonless Y test.
inline bool allowProbe(Report const& r,unsigned subscribers,bool same,bool unchanged) {
    return subscribers==1 && same && unchanged &&
           (r==Report{0,0,28,0} || r==Report{0,0,228,0});
}
struct MapProgress {
    size_t contiguous=0;
    unsigned reads=0;
    void responded(size_t offset,size_t count,size_t total) {
        if (!offset) contiguous=0;
        if (!total || !count || offset>contiguous || offset>=total || count>total-offset) return;
        if (contiguous<total && (contiguous=std::max(contiguous,offset+count))==total) ++reads;
    }
};
inline std::span<const uint8_t> descriptor(Format format) {
    if (format==Format::Combo) return comboMap;
    if (format==Format::Basic) return minimalMap;
    if (format==Format::Wheel) return wheelMap;
    if (format==Format::Wide) return wideMap;
    return reportMap;
}
inline std::array<uint8_t,6> widePayload(Report const& r) {
    auto high=[](uint8_t v){return uint8_t(v&0x80 ? 0xff : 0);};
    return {r[0], r[1], high(r[1]), r[2], high(r[2]), r[3]};
}
inline std::optional<std::span<const uint8_t>> part(std::span<const uint8_t> value,
                                                    size_t offset, size_t length) {
    if (offset>value.size()) return {};
    auto rest=value.subspan(offset);
    return length && length<rest.size() ? rest.first(length) : rest;
}
}
