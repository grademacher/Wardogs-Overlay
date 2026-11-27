#pragma once
// Fuser-safe colors (2026-11-27). The overlay PC's HDMI output goes through a
// fuser that keys black and near-black pixels out as transparent, so anything
// drawn black or nearly black vanishes over the game (the menu background and
// the default text/line outline did). Calibration from a live fuser check
// (2026-11-27): the old radar fill (12,19,29) at 96% alpha, about (12,18,28) on
// screen, was kept; the old menu fill (11,15,22) was keyed out. So the cutoff
// lies between a brightest channel of 22 and 28. Rules used here, in 0-255
// units measured after compositing onto the black backdrop:
//  - a color is near-black when its brightest channel is below MinChannel;
//    such colors are lifted so every channel reaches MinChannel (a dark grey);
//    brighter colors, saturated ones included (pure red), are left alone;
//  - every dark palette color below is at least as bright, channel by
//    channel, as the proven radar fill, so it survives whatever exact keying
//    rule the fuser uses.
// The pure-black clear color itself is the intended transparent backdrop and
// is not touched.
#include <algorithm>
#include <cmath>
#include "imgui.h"
namespace FuserColors {
inline constexpr int MinChannel=28;
inline constexpr float MinLevel=MinChannel/255.f;
constexpr ImVec4 Rgb(int r,int g,int b,float a=1.f){return {r/255.f,g/255.f,b/255.f,a};}
// Shared dark palette (opaque; each channel >= the proven radar fill).
inline constexpr ImVec4 PanelBg=Rgb(12,19,29);      // menu, radar and squad panel fill: the proven radar color
inline constexpr ImVec4 TitleBg=Rgb(16,28,40);      // menu title bar (inactive / collapsed)
inline constexpr ImVec4 TitleBgActive=Rgb(20,41,56);// menu title bar (focused): the original color
inline constexpr ImVec4 Outline=Rgb(12,19,29);      // default text/line outline slot
inline ImU32 Packed(ImVec4 c){return ImGui::ColorConvertFloat4ToU32(c);}
inline float Brightest(ImVec4 c){return std::max({c.x,c.y,c.z});}
inline ImVec4 Floor(ImVec4 c,float floor){
    c.x=std::max(c.x,floor);c.y=std::max(c.y,floor);c.z=std::max(c.z,floor);return c;
}
// Near-black test ignoring alpha. Use for colors drawn on top of an opaque
// fuser-safe fill (menu widgets over PanelBg), where alpha blends toward the
// fill rather than toward black.
inline ImVec4 Lift(ImVec4 c){
    return Brightest(c)<MinLevel?Floor(c,MinLevel):c;
}
// Near-black test after blending onto the black backdrop (ESP lines, labels,
// outlines): channel*alpha is what reaches the fuser. Very faint colors
// (alpha under MinLevel) cannot reach the floor and are capped at white.
inline ImVec4 OverBlack(ImVec4 c){
    const int alpha=int(std::clamp(c.w,0.f,1.f)*255.f+.5f);
    if(alpha<=0)return c;
    const float floor=std::min(1.f,std::ceil(float(MinChannel)*255.f/float(alpha))/255.f);
    return Brightest(c)<floor?Floor(c,floor):c;
}
// Style setup for the ImGui menu: every color lifted, window-level fills
// (drawn straight onto the backdrop) replaced with the opaque palette.
inline void ApplyMenuStyle(ImGuiStyle& style){
    for(auto& c:style.Colors)c=Lift(c);
    style.Colors[ImGuiCol_WindowBg]=PanelBg;style.Colors[ImGuiCol_PopupBg]=PanelBg;
    style.Colors[ImGuiCol_MenuBarBg]=TitleBg;style.Colors[ImGuiCol_TitleBg]=TitleBg;
    style.Colors[ImGuiCol_TitleBgCollapsed]=TitleBg;style.Colors[ImGuiCol_TitleBgActive]=TitleBgActive;
    style.Colors[ImGuiCol_Border]=OverBlack(style.Colors[ImGuiCol_Border]);
}
}
