#pragma once
#include <array>
#include <cstdint>

namespace nm::hid {
// Single unnumbered input report. HIDS 1.1 section 2.5.3.2, table 2.7.
// Both 0x2A4D layouts have no ID prefix. Only the wheel layout adds a
// fourth signed byte, after the existing [buttons, dx, dy] sequence.
inline constexpr std::array<std::uint8_t,2> minimalReference{0,1};
inline constexpr auto mousePrefix=std::to_array<std::uint8_t>({
    0x05,0x01, 0x09,0x02, 0xA1,0x01,         // Mouse application
    0x09,0x01, 0xA1,0x00,                   // Physical pointer
    0x05,0x09, 0x19,0x01, 0x29,0x03,
    0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x03, 0x81,0x02,
    0x75,0x05, 0x95,0x01, 0x81,0x01,        // Five padding bits
    0x05,0x01, 0x09,0x30, 0x09,0x31         // X and Y
});
template<std::size_t N>
constexpr auto unnumberedMouse(const std::uint8_t (&tail)[N]) {
    std::array<std::uint8_t,mousePrefix.size()+N> map{};
    std::size_t i=0;
    for(auto item:mousePrefix) map[i++]=item;
    for(auto item:tail) map[i++]=item;
    return map;
}
inline constexpr auto minimalMap=unnumberedMouse({
    0x15,0x81, 0x25,0x7F, 0x75,0x08, 0x95,0x02, 0x81,0x06,
    0xC0,0xC0
});
inline constexpr auto wheelMap=unnumberedMouse({
    0x09,0x38,                              // Wheel
    0x15,0x81, 0x25,0x7F, 0x75,0x08, 0x95,0x03, 0x81,0x06,
    0xC0,0xC0
});
}
