#pragma once
#include <algorithm>

namespace nm {
// A single scale for both gates. The midpoint of the comfortable range
// keeps 260 ms / 160 px, the firm end matches 0.9.8's original resistance.
struct ReturnBuffer {
    int level=40;
    constexpr int ms() const {return level<=40?100+4*level:260+260*(level-40)/60;}
    constexpr int pixels() const {return level<=40?40+3*level:160+200*(level-40)/60;}
};
}
