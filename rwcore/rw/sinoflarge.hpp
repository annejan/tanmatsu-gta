#ifndef _LIBRW_SINOFLARGE_HPP_
#define _LIBRW_SINOFLARGE_HPP_

#include <cmath>

namespace rw {

/// x brought within -pi to pi, for sin and cos of an x that grows with the
/// game time. newlib's sinf and cosf take a slow path (__kernel_rem_pio2f)
/// above about 201, 2^7 times pi / 2, which a game time in seconds passes
/// within minutes. 2 pi in two parts and one rounding each: off by about
/// 1e-7 for any x below 2^24.
inline float wrapAngle(float x) {
    constexpr float kTurn = 6.28318548f;         // 2 pi rounded to float
    constexpr float kTurnLow = -1.74845553e-7f;  // 2 pi - kTurn
    const float turns = x * 0.159154943f;
    const float n = float(static_cast<int>(turns + (turns >= 0.f ? 0.5f : -0.5f)));
    return std::fma(-n, kTurnLow, std::fma(-n, kTurn, x));
}

inline float sinOfLarge(float x) {
    return std::sin(wrapAngle(x));
}

}  // namespace rw

#endif
