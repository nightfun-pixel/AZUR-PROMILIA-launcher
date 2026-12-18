#pragma once
// BLUEWARD 0.2.0 palette, aligned with live https://blueward.tech/ (cover.css?v=4):
// dark neutral charcoal surfaces, 1px hairline borders, crisp blue primary CTA, white 4-point star,
// and dedicated red error callout tokens.

#include <d2d1.h>

namespace blueward::theme {

inline const D2D1_COLOR_F kRail = D2D1::ColorF(0x101113);
inline const D2D1_COLOR_F kBg = D2D1::ColorF(0x191A1D);
inline const D2D1_COLOR_F kPanel = D2D1::ColorF(0x232428);
inline const D2D1_COLOR_F kPanelRaised = D2D1::ColorF(0x2C2E33);
inline const D2D1_COLOR_F kBorder = D2D1::ColorF(0x37383C);
inline const D2D1_COLOR_F kAccent = D2D1::ColorF(0x8FB0FF);
inline const D2D1_COLOR_F kGold = D2D1::ColorF(0xE5A93B);
inline const D2D1_COLOR_F kWarnBg = D2D1::ColorF(0x282114);
inline const D2D1_COLOR_F kWarnBorder = D2D1::ColorF(0x664F24);
inline const D2D1_COLOR_F kText = D2D1::ColorF(0xFAFAF8);
inline const D2D1_COLOR_F kMuted = D2D1::ColorF(0xB4B5BA);
inline const D2D1_COLOR_F kMutedDim = D2D1::ColorF(0x7E8088);
inline const D2D1_COLOR_F kButton = D2D1::ColorF(0x2458D3);
inline const D2D1_COLOR_F kButtonHover = D2D1::ColorF(0x2F66E6);
inline const D2D1_COLOR_F kDanger = D2D1::ColorF(0xFF9A97);
inline const D2D1_COLOR_F kDangerBg = D2D1::ColorF(0x2A181A);
inline const D2D1_COLOR_F kDangerBorder = D2D1::ColorF(0x6E3236);
inline const D2D1_COLOR_F kDangerHover = D2D1::ColorF(0xB8323A);
inline const D2D1_COLOR_F kLink = D2D1::ColorF(0x8FB0FF);
inline const D2D1_COLOR_F kOk = D2D1::ColorF(0x34C77B);

inline constexpr float kSidebarWidth = 208.0f;
inline constexpr float kHeaderHeight = 44.0f;
inline constexpr float kMinWidth = 760.0f;
inline constexpr float kMinHeight = 660.0f;
inline constexpr float kDefaultWidth = 940.0f;
inline constexpr float kDefaultHeight = 660.0f;
inline constexpr float kCardWidth = 540.0f;
inline constexpr float kCardRadius = 8.0f;
inline constexpr float kButtonRadius = 4.0f;

inline D2D1_COLOR_F Alpha(D2D1_COLOR_F color, float alpha) { return D2D1::ColorF(color.r, color.g, color.b, alpha); }

}  // namespace blueward::theme

