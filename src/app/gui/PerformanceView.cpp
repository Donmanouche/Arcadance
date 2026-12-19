#include "gui/PerformanceView.hpp"

#include "midipad/Engine.hpp"
#include "midipad/Labels.hpp"
#include "midipad/Notes.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>

using namespace midipad;
using T = PerformanceView::Theme;

namespace {

constexpr float kPi = 3.14159265358979f;

// PlayStation colors for the face buttons.
constexpr ImU32 kPsCross = IM_COL32(0x7C, 0x9B, 0xFF, 255);
constexpr ImU32 kPsCircle = IM_COL32(0xFF, 0x64, 0x64, 255);
constexpr ImU32 kPsSquare = IM_COL32(0xFF, 0x7A, 0xD0, 255);
constexpr ImU32 kPsTriangle = IM_COL32(0x4A, 0xD9, 0xAE, 255);
constexpr ImU32 kPadGrey = IM_COL32(0xD6, 0xDA, 0xE0, 255);
constexpr ImU32 kTrack = IM_COL32(0x15, 0x17, 0x1A, 255);
constexpr ImU32 kKnob = IM_COL32(0x43, 0x47, 0x4E, 255);
constexpr ImU32 kGraph = IM_COL32(0x20, 0x22, 0x26, 255);
constexpr ImU32 kBadge = IM_COL32(0x45, 0x4A, 0x52, 255);

// Fonts of the current frame (set by draw()).
ImFont* gMedium = nullptr;
ImFont* gBold = nullptr;
ImFont* gCondensed = nullptr;

// PerformanceView::Look: 0 classic, 1 green phosphor, 2 blue phosphor.
int gLook = 0;

ImU32 alpha(ImU32 c, float a) {
    const auto base = static_cast<float>((c >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
    const auto value = static_cast<ImU32>(std::clamp(a * base, 0.0f, 1.0f) * 255.0f);
    return (c & ~IM_COL32_A_MASK) | (value << IM_COL32_A_SHIFT);
}

ImU32 mix(ImU32 a, ImU32 b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    auto channel = [&](int shift) {
        const float x = static_cast<float>((a >> shift) & 0xFF), y = static_cast<float>((b >> shift) & 0xFF);
        return static_cast<ImU32>(x + (y - x) * t) << shift;
    };
    return channel(IM_COL32_R_SHIFT) | channel(IM_COL32_G_SHIFT) | channel(IM_COL32_B_SHIFT) | channel(IM_COL32_A_SHIFT);
}

ImU32 shade(ImU32 c, float factor) { return mix(IM_COL32(0, 0, 0, (c >> IM_COL32_A_SHIFT) & 0xFF), c, factor); }

// Sizes are designed for a 16 px base font; px() follows the UI scale.
float px(float v) { return v * ImGui::GetFontSize() / 16.0f; }

enum class H { Left, Center, Right };
enum class V { Top, Middle };

float textWidth(ImFont* f, float size, const std::string& s) { return f->CalcTextSizeA(size, FLT_MAX, 0, s.c_str()).x; }

// The right edge of a note's bar in the piano roll: a hair short of where it
// ends, so a note played again at once (a retrigger) reads as a new one.
float noteBarEnd(float start, float end, bool ended) { return std::max(ended ? end - px(1.5f) : end, start + px(2)); }

void text(ImDrawList* dl, ImFont* f, float size, float x, float y, ImU32 col, const std::string& s, H h = H::Left,
          V v = V::Top) {
    const ImVec2 sz = f->CalcTextSizeA(size, FLT_MAX, 0, s.c_str());
    if (h == H::Center)
        x -= sz.x * 0.5f;
    else if (h == H::Right)
        x -= sz.x;
    if (v == V::Middle)
        y -= sz.y * 0.5f;
    dl->AddText(f, size, ImVec2(x, y), col, s.c_str());
}

// Text cut to `width`, ending with "…" when cut.
std::string fit(ImFont* f, float size, const std::string& s, float width) {
    if (textWidth(f, size, s) <= width)
        return s;
    std::string cut = s;
    while (!cut.empty() && textWidth(f, size, cut + "…") > width) {
        cut.pop_back();
        while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80)  // UTF-8 continuation
            cut.pop_back();
    }
    return cut + "…";
}

// The first of `options` (longest first) that fits `width`; none: the last, cut.
std::string fitFirst(ImFont* f, float size, std::initializer_list<std::string> options, float width) {
    for (const std::string& o : options)
        if (textWidth(f, size, o) <= width)
            return o;
    return fit(f, size, *(options.end() - 1), width);
}

// A rounded badge with centered text; returns its width.
float badge(ImDrawList* dl, ImFont* f, float size, float x, float y, float h, const std::string& s, ImU32 fg, ImU32 bg,
            ImU32 border, H align = H::Center, float pad = 7) {
    const float w = textWidth(f, size, s) + px(pad) * 2;
    if (align == H::Center)
        x -= w * 0.5f;
    else if (align == H::Right)
        x -= w;
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), bg, h * 0.5f);
    if (border)
        dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), border, h * 0.5f, px(1.3f));
    text(dl, f, size, x + w * 0.5f, y + h * 0.5f, fg, s, H::Center, V::Middle);
    return w;
}

// What a binding plays, in a few characters: "Ebmaj11", "C3", "CC 52".
std::string compact(const TriggerBinding& b, bool flats) {
    switch (b.type) {
    case ActionType::None: return "-";
    case ActionType::Note: {  // random: "F3 ~1·3·5·7"
        if (!b.random)
            return noteName(b.number, flats);
        std::string degrees;
        for (int d = 0; d < 7; ++d)
            if ((b.randomDegrees >> d) & 1u)
                degrees += (degrees.empty() ? "" : "\xC2\xB7") + std::to_string(d + 1);
        return noteName(b.number, flats) + " ~" + degrees;
    }
    case ActionType::ControlChange: return "CC " + std::to_string(b.number);
    case ActionType::Chord: {
        if (!b.chordName.empty())
            return b.chordName;
        std::string notes;
        for (auto n : b.chord.view())
            notes += (notes.empty() ? "" : " ") + noteName(n, flats);
        return notes;
    }
    case ActionType::Transport:
        return b.transport == TransportCommand::Start ? "Start" : b.transport == TransportCommand::Stop ? "Stop" : "Continue";
    case ActionType::ChannelStep: return std::string("Ch ") + (b.channelStep > 0 ? "+" : "") + std::to_string(b.channelStep);
    case ActionType::Freeze: return "Freeze";
    case ActionType::LoopRecord: return "Rec";
    case ActionType::Shift: return "Shift";
    case ActionType::TapTempo: return "Tap";
    case ActionType::SessionScreen: return "Session";
    case ActionType::RecenterTilt: return "Center";
    case ActionType::Effect:
        return b.effect == EffectKind::Delay ? "Delay " + std::to_string(b.effectFeedback) + "%" : "Retrig \xC3\x97" + std::to_string(b.effectRepeats);
    case ActionType::ProgramChange:
        return b.programStep != 0 ? std::string("PC ") + (b.programStep > 0 ? "+1" : "-1") : "PC " + std::to_string(b.number + 1);
    }
    return {};
}

// What an axis sends, for its chip: "CC 40", "PC 1-16", "VEL +40%", "TR -2", "-".
std::string axisTarget(const AxisBinding& b, const LiveState& live) {
    if (!b.enabled)
        return "-";
    char buf[24];
    switch (b.mode) {
    case AxisMode::Program:
        return "PC " + std::to_string(b.min + 1) + "-" + std::to_string(b.max + 1);
    case AxisMode::Velocity: {
        const float v = b.velocityTarget == VelocityTarget::Loop ? live.velocityLoop : live.velocityShaping;
        if (std::abs(v) < 0.005f)
            return b.velocityTarget == VelocityTarget::Loop ? "VEL LOOP" : "VEL";
        std::snprintf(buf, sizeof buf, "VEL %+d%%", static_cast<int>(std::lround(v * 100.0f)));
        return buf;
    }
    case AxisMode::Transpose: {
        const int steps = b.transposeTarget == TransposeTarget::Loop ? live.transposeLoop : live.transposeNotes;
        if (steps == 0)
            return b.transposeTarget == TransposeTarget::Loop ? "TR LOOP" : "TR";
        std::snprintf(buf, sizeof buf, "TR %+d", steps);
        return buf;
    }
    case AxisMode::Aftertouch:
        return "AT";
    case AxisMode::Cc:
        break;
    }
    return "CC " + std::to_string(b.cc);
}

// A small loop arrow marking toggle bindings.
void toggleMark(ImDrawList* dl, ImVec2 c, float r, ImU32 col) {
    dl->PathArcTo(c, r, 0.22f * kPi, 1.83f * kPi, 16);
    dl->PathStroke(col, px(1.6f));
    const ImVec2 tip(c.x + std::cos(1.83f * kPi) * r, c.y + std::sin(1.83f * kPi) * r);
    dl->AddTriangleFilled(ImVec2(tip.x + r * 0.6f, tip.y), ImVec2(tip.x - r * 0.25f, tip.y - r * 0.5f),
                          ImVec2(tip.x - r * 0.25f, tip.y + r * 0.5f), col);
}

void led(ImDrawList* dl, ImVec2 c, float r, ImU32 col, bool on) {
    if (on)
        dl->AddCircleFilled(c, r * 1.9f, alpha(col, 0.22f));
    dl->AddCircleFilled(c, r, on ? col : shade(col, 0.35f));
}

// Each channel's colour, on the session and song screens (by channel % 8).
constexpr ImU32 kChannelColors[] = {T::kBlue, T::kPink, T::kGreen, T::kOrange, T::kViolet,
                                    T::kCyan, IM_COL32(0xFF, 0xD6, 0x40, 255), IM_COL32(0xFF, 0x78, 0x5A, 255)};

}  // namespace

ImU32 PerformanceView::defaultChannelColor(int channel) {
    return kChannelColors[((channel % 8) + 8) % 8];
}

ImU32 PerformanceView::channelColor(int channel) const {
    const auto& own = channelColors_[static_cast<std::size_t>(std::clamp(channel, 0, kChannelCount - 1))];
    return own ? IM_COL32((*own >> 16) & 0xFF, (*own >> 8) & 0xFF, *own & 0xFF, 255) : defaultChannelColor(channel);
}

namespace {

// A movement track's colour (its module's) and short name, for the badges of a modulation.
ImU32 trackColor(int track) {
    static constexpr ImU32 kColors[] = {T::kBlue, T::kOrange, T::kCyan, T::kOrange, T::kPink, T::kViolet};
    return kColors[std::clamp(track / 2, 0, 5)];
}
std::string trackShortName(int track) {
    static constexpr const char* kNames[] = {"LEFT X", "LEFT Y", "RIGHT X", "RIGHT Y", "F1 X", "F1 Y", "F2 X", "F2 Y"};
    if (track == 8 || track == 9)
        return label(track == 8 ? Button::LeftTrigger : Button::RightTrigger);
    if (track == 10 || track == 11)
        return track == 10 ? "TILT X" : "TILT Y";
    return track >= 0 && track < 8 ? kNames[track] : "";
}

// The phosphor looks' neon, before GuiApp tints it.
constexpr ImU32 kNeon = IM_COL32(0x3C, 0xD8, 0xFF, 255);

// A block of a phosphor look: lines on black, a rule under the title (header 0: none).
void frame(ImDrawList* dl, ImVec2 a, ImVec2 b, float header, ImU32 accent) {
    const ImU32 line = IM_COL32(235, 240, 245, 245), dim = IM_COL32(175, 182, 190, 190);
    const float t = px(1.4f);
    if (gLook == 1) {  // square, a thin outline
        dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 120), px(2));
        dl->AddRect(a, b, line, px(2), t);
        if (header > 0)
            dl->AddLine(ImVec2(a.x, a.y + header), ImVec2(b.x, a.y + header), dim, t);
        return;
    }
    const float c = px(10);  // chamfered corners
    ImVec2 pts[] = {ImVec2(a.x + c, a.y), ImVec2(b.x - c, a.y), ImVec2(b.x, a.y + c), ImVec2(b.x, b.y - c),
                    ImVec2(b.x - c, b.y), ImVec2(a.x + c, b.y), ImVec2(a.x, b.y - c), ImVec2(a.x, a.y + c)};
    dl->AddConvexPolyFilled(pts, 8, IM_COL32(0, 0, 0, 120));
    dl->AddPolyline(pts, 8, line, t, ImDrawFlags_Closed);
    if (header > 0) {
        dl->AddLine(ImVec2(a.x + px(10), a.y + header), ImVec2(b.x - px(10), a.y + header), dim, t);
        dl->AddLine(ImVec2(a.x + px(10), a.y + header), ImVec2(a.x + px(46), a.y + header), accent, px(2));
    }
}

// A module's colour, from its title: the rule under it in a phosphor look.
ImU32 accentFor(const std::string& title) {
    if (gLook == 1)
        return kNeon;
    return title == "LEFT STICK" ? T::kBlue : title == "RIGHT STICK" ? T::kOrange : title == "TRIGGERS" ? T::kPink
         : title == "TOUCHPAD" ? T::kCyan : title == "TILT" ? T::kViolet : T::kLabel;
}

// A CRT-like screen: dark glass, content, scanlines and a vignette.
template <typename Content>
void screen(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 tint, Content&& content) {
    if (gLook == 0)  // a bezel; a phosphor look outlines the glass instead
        dl->AddRectFilled(ImVec2(a.x - 3, a.y - 3), ImVec2(b.x + 3, b.y + 3), IM_COL32(0x12, 0x13, 0x15, 255), px(7));
    else if (gLook == 1)
        dl->AddRect(ImVec2(a.x - 2, a.y - 2), ImVec2(b.x + 2, b.y + 2), alpha(mix(tint, kNeon, 0.5f), 0.45f), px(4), px(1));
    else
        dl->AddRect(ImVec2(a.x - 1, a.y - 1), ImVec2(b.x + 1, b.y + 1), IM_COL32(0x3A, 0x3E, 0x45, 255), px(5), px(1));
    dl->AddRectFilledMultiColor(a, b, shade(tint, 0.10f), shade(tint, 0.10f), shade(tint, 0.24f), shade(tint, 0.24f));
    dl->PushClipRect(a, b, true);
    content();
    for (float y = a.y; y < b.y; y += 3.0f)  // one pixel each: a line would spread over three
        dl->AddRectFilled(ImVec2(a.x, y), ImVec2(b.x, y + 1.0f), IM_COL32(0, 0, 0, 55));
    const float v = std::min(b.x - a.x, b.y - a.y) * 0.18f;
    dl->AddRectFilledMultiColor(a, ImVec2(b.x, a.y + v), IM_COL32(0, 0, 0, 110), IM_COL32(0, 0, 0, 110), 0, 0);
    dl->AddRectFilledMultiColor(ImVec2(a.x, b.y - v), b, 0, 0, IM_COL32(0, 0, 0, 110), IM_COL32(0, 0, 0, 110));
    dl->PopClipRect();
    if (gLook == 0)
        dl->AddRect(a, b, IM_COL32(0, 0, 0, 220), px(4), 1.5f);
}

// A clip or a section in the default look: a flat card, outlined, or filled
// with `fill` of its tint (no outline); a screen in a phosphor look.
template <typename Content>
void card(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 tint, Content&& content, float fill = 0.0f) {
    if (gLook != 0) {
        screen(dl, a, b, tint, content);
        return;
    }
    dl->AddRectFilled(a, b, IM_COL32(0x1E, 0x20, 0x24, 255), px(6));
    if (fill > 0)
        dl->AddRectFilled(a, b, alpha(tint, fill), px(6));
    else
        dl->AddRect(a, b, IM_COL32(0x30, 0x34, 0x3A, 255), px(6), px(1));
    dl->PushClipRect(a, b, true);
    content();
    dl->PopClipRect();
}

// An empty one in the default look: darker, a dashed outline.
void emptyCard(ImDrawList* dl, ImVec2 a, ImVec2 b) {
    const ImU32 dash = IM_COL32(0x36, 0x3A, 0x41, 255);
    dl->AddRectFilled(a, b, IM_COL32(0x1E, 0x20, 0x24, 255), px(6));
    for (float x = a.x + px(6); x < b.x - px(6); x += px(8)) {
        dl->AddLine(ImVec2(x, a.y + 0.5f), ImVec2(std::min(x + px(4), b.x - px(6)), a.y + 0.5f), dash, px(1));
        dl->AddLine(ImVec2(x, b.y - 0.5f), ImVec2(std::min(x + px(4), b.x - px(6)), b.y - 0.5f), dash, px(1));
    }
    for (float y = a.y + px(6); y < b.y - px(6); y += px(8)) {
        dl->AddLine(ImVec2(a.x + 0.5f, y), ImVec2(a.x + 0.5f, std::min(y + px(4), b.y - px(6))), dash, px(1));
        dl->AddLine(ImVec2(b.x - 0.5f, y), ImVec2(b.x - 0.5f, std::min(y + px(4), b.y - px(6))), dash, px(1));
    }
}

// A dashed outline: where something dragged would land.
void dashedRect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float thickness) {
    const float dash = px(4), step = px(8);
    for (float x = a.x; x < b.x; x += step) {
        dl->AddLine(ImVec2(x, a.y), ImVec2(std::min(x + dash, b.x), a.y), col, thickness);
        dl->AddLine(ImVec2(x, b.y), ImVec2(std::min(x + dash, b.x), b.y), col, thickness);
    }
    for (float y = a.y; y < b.y; y += step) {
        dl->AddLine(ImVec2(a.x, y), ImVec2(a.x, std::min(y + dash, b.y)), col, thickness);
        dl->AddLine(ImVec2(b.x, y), ImVec2(b.x, std::min(y + dash, b.y)), col, thickness);
    }
}

// A screen off (an empty clip slot): dark grey glass.
constexpr ImU32 kScreenOff = IM_COL32(0x60, 0x66, 0x6E, 255);
constexpr ImU32 kSongScreen = IM_COL32(0x6E, 0x96, 0xC8, 255);  // the song's screens: a steel blue

// An organic shape, like the blobs of hardware-synth displays.
void blob(ImDrawList* dl, ImVec2 c, float r, ImU32 col, double t, float stretchX, float stretchY) {
    constexpr int kPoints = 64;
    auto shape = [&](float scale, ImU32 color, ImVec2 offset) {
        ImVec2 pts[kPoints];
        for (int i = 0; i < kPoints; ++i) {
            const float th = static_cast<float>(i) / kPoints * 2.0f * kPi;
            const auto tt = static_cast<float>(t);
            const float wobble = 1.0f + 0.10f * std::sin(3 * th + 1.7f * tt) + 0.06f * std::sin(5 * th - 2.3f * tt) +
                                 0.04f * std::sin(7 * th + 0.9f * tt);
            const float rr = r * scale * wobble;
            pts[i] = ImVec2(c.x + offset.x + std::cos(th) * rr * stretchX, c.y + offset.y + std::sin(th) * rr * stretchY);
        }
        dl->AddConcavePolyFilled(pts, kPoints, color);
    };
    shape(1.45f, alpha(col, 0.16f), ImVec2(0, 0));
    shape(1.2f, alpha(col, 0.27f), ImVec2(0, 0));
    shape(1.0f, col, ImVec2(0, 0));
    shape(0.55f, alpha(mix(col, IM_COL32_WHITE, 0.6f), 0.86f), ImVec2(-r * 0.15f, -r * 0.18f));
}

// Where a stick was frozen: a still, translucent silhouette.
void ghost(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float stretchX, float stretchY) {
    constexpr int kPoints = 64;
    auto shape = [&](float scale, ImU32 color) {
        ImVec2 pts[kPoints];
        for (int i = 0; i < kPoints; ++i) {
            const float th = static_cast<float>(i) / kPoints * 2.0f * kPi;
            const float wobble = 1.0f + 0.10f * std::sin(3 * th + 1.2f) + 0.06f * std::sin(5 * th - 1.6f) +
                                 0.04f * std::sin(7 * th + 0.6f);
            const float rr = r * scale * wobble;
            pts[i] = ImVec2(c.x + std::cos(th) * rr * stretchX, c.y + std::sin(th) * rr * stretchY);
        }
        dl->AddConcavePolyFilled(pts, kPoints, color);
    };
    shape(1.25f, alpha(col, 0.14f));
    shape(1.08f, alpha(col, 0.34f));
}

float stickPosition(const LiveState& live, Axis a) {
    return std::clamp(static_cast<float>(live.axes[static_cast<std::size_t>(a)]) / 32767.0f, -1.0f, 1.0f);
}

float axisPosition01(const LiveState& live, Axis a) {
    const float raw = static_cast<float>(live.axes[static_cast<std::size_t>(a)]) / 32767.0f;
    return std::clamp(isTrigger(a) ? raw : (raw + 1.0f) * 0.5f, 0.0f, 1.0f);
}

std::optional<HatDir> liveHat(const LiveState& live) {
    const int y = int(live.isDown(Button::DpadUp)) - int(live.isDown(Button::DpadDown));
    const int x = int(live.isDown(Button::DpadRight)) - int(live.isDown(Button::DpadLeft));
    static constexpr std::optional<HatDir> kFromXY[3][3] = {
        {HatDir::DownLeft, HatDir::Down, HatDir::DownRight},
        {HatDir::Left, std::nullopt, HatDir::Right},
        {HatDir::UpLeft, HatDir::Up, HatDir::UpRight},
    };
    return kFromXY[y + 1][x + 1];
}

// The button whose freeze action covers `axes`, if any.
std::optional<Button> freezeButton(const Mapping& m, std::uint8_t axes) {
    for (int b = 0; b < kButtonCount; ++b) {
        const auto& t = m.buttons[static_cast<std::size_t>(b)];
        if (t.type == ActionType::Freeze && (t.freezeAxes & axes))
            return static_cast<Button>(b);
    }
    return std::nullopt;
}

// A module: rounded panel with a header (title and activity LED). Returns the
// y where its content starts.
float panel(ImDrawList* dl, float x, float y, float w, float h, const char* title, bool active) {
    const float header = px(36);
    const float r = px(6);
    if (gLook == 0) {
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), T::kPanel, r);
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + header), T::kPanelHeader, r, ImDrawFlags_RoundCornersTop);
        dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), T::kBorder, r, px(1));
        text(dl, gBold, px(14), x + px(12), y + header * 0.5f, T::kText, title, H::Left, V::Middle);
    } else {
        frame(dl, ImVec2(x, y), ImVec2(x + w, y + h), header, accentFor(title));
        text(dl, gBold, px(gLook == 1 ? 13.5f : 12.5f), x + px(12), y + header * 0.5f, gLook == 1 ? IM_COL32(0xB8, 0xEC, 0xFF, 255) : T::kLabel, title, H::Left, V::Middle);
    }
    led(dl, ImVec2(x + w - px(16), y + header * 0.5f), px(5), T::kGreen, active);
    if (!active)
        dl->AddCircleFilled(ImVec2(x + w - px(16), y + header * 0.5f), px(5), T::kDim);
    return y + header;
}

// A section title with a rule, e.g. "VALUES ————".
void section(ImDrawList* dl, float x, float w, float y, const std::string& title) {
    const float size = px(11);
    text(dl, gBold, size, x + px(12), y, T::kDim, title, H::Left, V::Middle);
    const float tw = textWidth(gBold, size, title);
    dl->AddLine(ImVec2(x + px(16) + tw, y), ImVec2(x + w - px(12), y), IM_COL32(0x40, 0x44, 0x4B, 255), px(1));
}

// A full-width rounded row: a toggle, a status line...
void row(ImDrawList* dl, float x, float y, float w, float h, ImU32 fill, ImU32 border) {
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), fill, px(6));
    dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), border, px(6), px(1.3f));
}

// Edit mode, during a draw: the items the cursor can go to, the one it is
// on, and whether it clicks it this frame. gNoFocus: the next button is not one.
struct FocusEntry {
    std::string id;
    ImVec2 a, b;
};
std::vector<FocusEntry>* gFocusItems = nullptr;
const std::string* gFocusId = nullptr;
bool gFocusClick = false;
bool gNoFocus = false;

void focusFrame(ImVec2 a, ImVec2 b) {
    ImGui::GetWindowDrawList()->AddRect(ImVec2(a.x - px(2), a.y - px(2)), ImVec2(b.x + px(2), b.y + px(2)), IM_COL32(0x78, 0xDC, 0xFF, 255), px(7), px(2.5f));
}

// Registers a focus item; true when the edit cursor is on it and clicks it now.
bool focusItem(const std::string& id, ImVec2 a, ImVec2 b) {
    if (!gFocusItems || gNoFocus)
        return false;
    gFocusItems->push_back({id, a, b});
    if (!gFocusId || *gFocusId != id)
        return false;
    focusFrame(a, b);
    return std::exchange(gFocusClick, false);
}

bool hoverButton(const char* id, ImVec2 a, ImVec2 b) {
    ImGui::SetCursorScreenPos(a);
    ImGui::InvisibleButton(id, ImVec2(std::max(b.x - a.x, 1.0f), std::max(b.y - a.y, 1.0f)));
    if (ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::GetWindowDrawList()->AddRect(a, b, IM_COL32(255, 255, 255, 70), px(6), px(1));
    }
    const bool focusClicked = focusItem(id, a, b);
    return ImGui::IsItemClicked() || focusClicked;
}

// A padlock `h` high, its left edge at `x`, centred on `y`: the sign of a locked loop.
void drawLock(ImDrawList* dl, float x, float y, float h, ImU32 col) {
    const float w = h * 0.82f, top = y - h * 0.5f, bodyTop = top + h * 0.48f;
    const float stroke = std::max(h * 0.15f, 1.2f), r = w * 0.5f - stroke * 1.1f, cx = x + w * 0.5f;
    const float arcY = top + stroke * 0.5f + r;
    dl->PathLineTo(ImVec2(cx - r, bodyTop + stroke));  // the shackle: up, over, down
    dl->PathArcTo(ImVec2(cx, arcY), r, 3.14159265f, 6.2831853f, 12);
    dl->PathLineTo(ImVec2(cx + r, bodyTop + stroke));
    dl->PathStroke(col, stroke);
    dl->AddRectFilled(ImVec2(x, bodyTop), ImVec2(x + w, top + h), col, h * 0.15f);
    dl->AddCircleFilled(ImVec2(cx, bodyTop + (top + h - bodyTop) * 0.45f), h * 0.1f, IM_COL32(0x20, 0x22, 0x26, 255));
}

// The border of a locked loop's box: solid, in its colour, with a soft halo.
void drawLockedBorder(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float rounding) {
    const float halo = px(2);
    dl->AddRect(ImVec2(a.x - halo, a.y - halo), ImVec2(b.x + halo, b.y + halo), (col & 0x00FFFFFFu) | (60u << 24), rounding + halo, px(3));
    dl->AddRect(a, b, col, rounding, px(2));
}

// --- Idle animations ------------------------------------------------------
// When a LOOP box has nothing to show, a screen in grey plays a little 80s
// arcade game, drawn smooth and glowing rather than in big pixels.
// kIdleArtCount of them; PerformanceView picks one per box, and which boxes play.

constexpr int kIdleArtCount = 10;
constexpr ImU32 kIdleTint = IM_COL32(0x9A, 0xA0, 0xA8, 255), kIdleInk = IM_COL32(0xE6, 0xE8, 0xEC, 255);

// A soft glow under a shape: the shape drawn wider and fainter.
void glowLine(ImDrawList* dl, ImVec2 p1, ImVec2 p2, ImU32 col, float th) {
    dl->AddLine(p1, p2, alpha(col, 0.18f), th * 3.5f);
    dl->AddLine(p1, p2, col, th);
}
void glowCircle(ImDrawList* dl, ImVec2 c, float r, ImU32 col) {
    dl->AddCircleFilled(c, r * 1.9f, alpha(col, 0.12f));
    dl->AddCircleFilled(c, r, col);
}
void glowRect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float round) {
    const float g = std::max(std::min(b.x - a.x, b.y - a.y) * 0.45f, 1.5f);
    dl->AddRectFilled(ImVec2(a.x - g, a.y - g), ImVec2(b.x + g, b.y + g), alpha(col, 0.12f), round + g);
    dl->AddRectFilled(a, b, col, round);
}
// A sprite of soft dots, like a LED matrix: 'X' lit.
void dots(ImDrawList* dl, std::initializer_list<const char*> rows, float x, float y, float q, ImU32 col) {
    float yy = y;
    for (const char* row : rows) {
        float xx = x;
        for (const char* c = row; *c; ++c, xx += q)
            if (*c == 'X')
                dl->AddRectFilled(ImVec2(xx + q * 0.08f, yy + q * 0.08f), ImVec2(xx + q * 0.92f, yy + q * 0.92f), col, q * 0.3f);
        yy += q;
    }
}
float tri01(float v) { return std::abs(std::fmod(v, 2.0f) - 1.0f); }  // a triangle wave in [0, 1]
float hash01(int k) { return static_cast<float>((k * 2654435761u) % 1000u) / 1000.0f; }

// The games of the idle LOOP boxes. Each is worked out from the time alone,
// its wave (a few seconds to a minute) simulated again from its start at
// every frame: no state kept, a few thousand small steps at most.
struct Arcade {
    ImDrawList* dl;
    ImVec2 a, b, c;
    float t, w, h, u;
    ImU32 col, dim, faint;
};

// Pac-Man: eating the pellets of a corridor, a ghost behind; past a power
// pellet the ghost turns hollow and flees, blinking before it comes back.
void gamePacMan(const Arcade& g) {
    auto [dl, a, b, c, t, w, h, u, col, dim, faint] = g;
    const float y = c.y, span = w + u * 30, speed = u * 9;
    const float x = a.x - u * 12 + std::fmod(t * speed, span);
    dl->AddLine(ImVec2(a.x, y - u * 7), ImVec2(b.x, y - u * 7), faint, u * 0.6f);
    dl->AddLine(ImVec2(a.x, y + u * 7), ImVec2(b.x, y + u * 7), faint, u * 0.6f);
    auto power = [&](float px_) { return std::fmod(px_ - a.x, u * 25) < u * 4; };
    float lastPower = -1e9f;
    for (float px_ = a.x + u * 3; px_ < b.x; px_ += u * 5) {
        if (px_ > x + u * 2)
            glowCircle(dl, ImVec2(px_, y), u * (power(px_) ? 1.3f : 0.6f), col);
        else if (power(px_))
            lastPower = px_;
    }
    const float scared = (x - lastPower) / speed;  // seconds since the last power pellet
    const bool frightened = scared >= 0 && scared < 3.0f;
    const float open = 0.15f + 0.6f * tri01(t * 6.0f);
    dl->PathLineTo(ImVec2(x, y));
    dl->PathArcTo(ImVec2(x, y), u * 4.5f, open, 6.2832f - open, 24);
    dl->PathFillConvex(col);
    // The ghost: behind, or fleeing (hollow, its eyes small, blinking near the end).
    const float gx = x - u * 16 - (frightened ? std::min(scared, 1.5f) * u * 6 : 0.0f);
    const bool shown = !frightened || scared < 2.2f || std::fmod(t, 0.25f) < 0.13f;
    if (shown) {
        dl->PathArcTo(ImVec2(gx, y - u * 0.5f), u * 4.2f, 3.1416f, 6.2832f, 16);
        for (int k = 0; k <= 6; ++k)
            dl->PathLineTo(ImVec2(gx + u * 4.2f - static_cast<float>(k) * u * 1.4f, y + u * 4.2f - (k % 2 ? u * 1.2f : 0) + std::sin(t * 12) * u * 0.3f));
        if (frightened) {
            dl->PathStroke(col, u * 0.6f, ImDrawFlags_Closed);
            for (int k = 0; k < 4; ++k)  // its wavy mouth
                dl->AddLine(ImVec2(gx - u * 2.4f + static_cast<float>(k) * u * 1.2f, y + u * 1.4f + (k % 2 ? u * 0.6f : 0)),
                            ImVec2(gx - u * 1.2f + static_cast<float>(k) * u * 1.2f, y + u * 1.4f + (k % 2 ? 0 : u * 0.6f)), col, u * 0.4f);
            for (int e = -1; e <= 1; e += 2)
                dl->AddCircleFilled(ImVec2(gx + static_cast<float>(e) * u * 1.4f, y - u * 1.0f), u * 0.5f, col);
        } else {
            dl->PathFillConvex(dim);
            for (int e = -1; e <= 1; e += 2) {
                dl->AddCircleFilled(ImVec2(gx + static_cast<float>(e) * u * 1.6f, y - u * 0.8f), u * 1.1f, IM_COL32(255, 255, 255, 230));
                dl->AddCircleFilled(ImVec2(gx + static_cast<float>(e) * u * 1.6f + u * 0.5f, y - u * 0.7f), u * 0.5f, IM_COL32(20, 20, 30, 255));
            }
        }
    }
}

// Space Invaders: the cannon fires; a shot stops on the lowest invader of the
// column it meets, which blows up; bombs wear the shields down; a new wave
// marches in when the formation is gone.
void gameInvaders(const Arcade& g) {
    auto [dl, a, b, c, t, w, h, u, col, dim, faint] = g;
    constexpr float kWave = 20.0f;
    const int wave = static_cast<int>(t / kWave);
    const float tw = std::fmod(t, kWave);
    const float q = u * 0.62f, formation = q * (13 * 4 + 11), room = std::max(0.0f, w - formation - u * 2);
    auto left = [&](float s) { return a.x + u + room * tri01(s * 0.12f); };
    const float top = a.y + u * 3 + std::min(std::floor(tw / 4.0f), 3.0f) * u;
    auto invaderY = [&](int row) { return top + static_cast<float>(row) * q * 11; };
    auto cannonX = [&](float s) { return a.x + u * 3 + (w - u * 6) * tri01(s * 0.2f + hash01(wave * 7) * 2); };
    const float shotY0 = b.y - u * 5, shotSpeed = h * 1.2f;
    std::array<float, 15> dead;  // when each invader blew up (row * 5 + k); > kWave: alive
    dead.fill(kWave * 2);
    struct Shot {
        float at, x, end, endY;
    };
    std::array<Shot, 16> shots{};
    int shotCount = 0;
    for (int k = 0; k < 16; ++k) {
        const float at = 0.8f + static_cast<float>(k) * 1.1f;
        const float x = cannonX(at);
        Shot s{at, x, at + shotY0 / shotSpeed, a.y};
        for (int row = 2; row >= 0; --row) {  // from the lowest row up: the first alive in its way
            const float y = invaderY(row) + q * 4;
            const float hit = at + (shotY0 - y) / shotSpeed;
            const float col0 = left(hit);
            const int k2 = static_cast<int>(std::floor((x - col0) / (q * 13)));
            if (k2 < 0 || k2 > 4 || x - col0 - static_cast<float>(k2) * q * 13 > q * 11)
                continue;
            if (dead[static_cast<std::size_t>(row * 5 + k2)] < hit)
                continue;
            dead[static_cast<std::size_t>(row * 5 + k2)] = hit;
            s.end = hit;
            s.endY = y;
            break;
        }
        shots[static_cast<std::size_t>(shotCount++)] = s;
    }
    const bool frame = std::fmod(t, 1.0f) < 0.5f;
    for (int row = 0; row < 3; ++row)
        for (int k = 0; k < 5; ++k) {
            const float d = dead[static_cast<std::size_t>(row * 5 + k)];
            const float ix = left(std::min(tw, d)) + static_cast<float>(k) * q * 13, iy = invaderY(row);
            if (tw < d) {
                const ImU32 ic = row == 0 ? col : alpha(col, 0.75f);
                if (frame)
                    dots(dl, {"..X.....X..", "...X...X...", "..XXXXXXX..", ".XX.XXX.XX.", "XXXXXXXXXXX", "X.XXXXXXX.X", "X.X.....X.X", "...XX.XX..."}, ix, iy, q, ic);
                else
                    dots(dl, {"..X.....X..", "X..X...X..X", "X.XXXXXXX.X", "XXX.XXX.XXX", "XXXXXXXXXXX", ".XXXXXXXXX.", "..X.....X..", ".X.......X."}, ix, iy, q, ic);
            } else if (tw < d + 0.3f) {  // blowing up
                dots(dl, {"X...X...X..", ".X..X..X...", "..X...X....", "XX.......XX", "..X...X....", ".X..X..X...", "X...X...X.."}, ix, iy, q,
                     alpha(col, 1.0f - (tw - d) / 0.3f));
            }
        }
    // Bombs, from an invader still there, every second and a half; each wears down the shield it falls on.
    std::array<int, 3> worn{};
    for (int k = 0; k < 13; ++k) {
        const float at = 1.3f + static_cast<float>(k) * 1.5f;
        if (at > tw)
            break;
        const int who = static_cast<int>(hash01(wave * 31 + k) * 15);
        if (dead[static_cast<std::size_t>(who)] < at)
            continue;
        const float bx = left(at) + static_cast<float>(who % 5) * q * 13 + q * 5.5f, by0 = invaderY(who / 5) + q * 8;
        const float fall = (tw - at) * h * 0.45f, by = by0 + fall;
        int shield = -1;
        for (int s = 0; s < 3; ++s)
            if (std::abs(bx - (a.x + w * (0.2f + 0.3f * static_cast<float>(s)))) < u * 3)
                shield = s;
        const float stop = shield >= 0 ? b.y - u * 9 : b.y;
        if (by < stop)
            glowLine(dl, ImVec2(bx, by - u * 1.5f), ImVec2(bx, by), alpha(col, 0.8f), u * 0.35f);
        else if (shield >= 0)
            ++worn[static_cast<std::size_t>(shield)];
    }
    for (int s = 0; s < 3; ++s) {  // the shields, lower as they wear
        const float sx = a.x + w * (0.2f + 0.3f * static_cast<float>(s)), sy = b.y - u * 9;
        const float left2 = std::max(3.0f - static_cast<float>(worn[static_cast<std::size_t>(s)]), 0.0f);
        if (left2 > 0)
            dl->AddRectFilled(ImVec2(sx - u * 3, sy + u * (3 - left2)), ImVec2(sx + u * 3, sy + u * 3), dim, u * 1.5f, ImDrawFlags_RoundCornersTop);
    }
    const float cx = cannonX(tw);
    glowRect(dl, ImVec2(cx - u * 2.5f, b.y - u * 3), ImVec2(cx + u * 2.5f, b.y - u * 1.5f), col, u * 0.5f);
    dl->AddRectFilled(ImVec2(cx - u * 0.6f, b.y - u * 4.5f), ImVec2(cx + u * 0.6f, b.y - u * 3), col, u * 0.3f);
    for (int k = 0; k < shotCount; ++k) {
        const Shot& s = shots[static_cast<std::size_t>(k)];
        if (tw < s.at || tw > s.end)
            continue;
        const float sy = shotY0 - (tw - s.at) * shotSpeed;
        glowLine(dl, ImVec2(s.x, sy), ImVec2(s.x, sy - u * 2), col, u * 0.5f);
    }
}

// Asteroids: the ship turns to the nearest rock and fires; a big rock hit
// splits in two, a small one goes; everything wraps around the screen.
void gameAsteroids(const Arcade& g) {
    auto [dl, a, b, c, t, w, h, u, col, dim, faint] = g;
    constexpr float kWave = 24.0f, kDt = 1.0f / 30.0f;
    const int wave = static_cast<int>(t / kWave);
    const float tw = std::fmod(t, kWave);
    struct Rock {
        ImVec2 p, v;
        float r;
        int seed;
        bool on;
    };
    std::array<Rock, 12> rocks{};
    int count = 0, round = 0;
    auto spawn = [&] {  // four big rocks, coming in from the edges
        for (int k = 0; k < 4; ++k) {
            const int seed = (wave * 5 + round) * 4 + k;
            const float ang = hash01(seed * 13) * 6.2832f;
            const ImVec2 p = k % 2 ? ImVec2(a.x - u * 5, a.y + h * hash01(seed * 11)) : ImVec2(a.x + w * hash01(seed * 7), a.y - u * 5);
            rocks[static_cast<std::size_t>(k)] = {p, ImVec2(std::cos(ang) * u * 4, std::sin(ang) * u * 4), u * 6, seed, true};
        }
        count = 4;
        ++round;
    };
    spawn();
    struct Bullet {
        ImVec2 p, v;
        float life;
    };
    std::array<Bullet, 4> bullets{};
    float ang = 0, nextShot = 0.5f;
    auto wrap = [&](ImVec2& p) {
        if (p.x < a.x - u * 6) p.x += w + u * 12;
        if (p.x > b.x + u * 6) p.x -= w + u * 12;
        if (p.y < a.y - u * 6) p.y += h + u * 12;
        if (p.y > b.y + u * 6) p.y -= h + u * 12;
    };
    const int steps = static_cast<int>(tw / kDt);
    for (int s = 0; s < steps; ++s) {
        const float now = static_cast<float>(s) * kDt;
        if (std::none_of(rocks.begin(), rocks.begin() + count, [](const Rock& r) { return r.on; }))
            spawn();
        int target = -1;
        float best = 1e9f;
        for (int k = 0; k < count; ++k)
            if (rocks[static_cast<std::size_t>(k)].on) {
                const float dx = rocks[static_cast<std::size_t>(k)].p.x - c.x, dy = rocks[static_cast<std::size_t>(k)].p.y - c.y, d = dx * dx + dy * dy;
                if (d < best) {
                    best = d;
                    target = k;
                }
            }
        if (target >= 0) {  // turns to it, a little at a time
            const float want = std::atan2(rocks[static_cast<std::size_t>(target)].p.y - c.y, rocks[static_cast<std::size_t>(target)].p.x - c.x);
            const float diff = std::remainder(want - ang, 6.2832f);
            ang += std::clamp(diff, -3.0f * kDt, 3.0f * kDt);
            if (now >= nextShot && std::abs(diff) < 0.2f)
                for (Bullet& bl : bullets)
                    if (bl.life <= 0) {
                        bl = {ImVec2(c.x + std::cos(ang) * u * 3.5f, c.y + std::sin(ang) * u * 3.5f), ImVec2(std::cos(ang) * u * 45, std::sin(ang) * u * 45), 0.9f};
                        nextShot = now + 1.0f;
                        break;
                    }
        }
        for (int k = 0; k < count; ++k) {
            Rock& r = rocks[static_cast<std::size_t>(k)];
            r.p.x += r.v.x * kDt;
            r.p.y += r.v.y * kDt;
            wrap(r.p);
        }
        for (Bullet& bl : bullets) {
            if (bl.life <= 0)
                continue;
            bl.p.x += bl.v.x * kDt;
            bl.p.y += bl.v.y * kDt;
            bl.life -= kDt;
            for (int k = 0; k < count && bl.life > 0; ++k) {
                Rock& r = rocks[static_cast<std::size_t>(k)];
                if (!r.on || (bl.p.x - r.p.x) * (bl.p.x - r.p.x) + (bl.p.y - r.p.y) * (bl.p.y - r.p.y) > r.r * r.r)
                    continue;
                bl.life = 0;
                r.on = false;
                if (r.r > u * 4 && count + 2 <= static_cast<int>(rocks.size()))  // a big one: two small ones
                    for (int half = -1; half <= 1; half += 2) {
                        const float va = std::atan2(r.v.y, r.v.x) + static_cast<float>(half) * 0.9f;
                        rocks[static_cast<std::size_t>(count++)] = {r.p, ImVec2(std::cos(va) * u * 7, std::sin(va) * u * 7), u * 3.2f, r.seed * 3 + half + 2, true};
                    }
            }
        }
    }
    for (int k = 0; k < count; ++k) {
        const Rock& r = rocks[static_cast<std::size_t>(k)];
        if (!r.on)
            continue;
        ImVec2 pts[9];
        for (int i = 0; i < 9; ++i) {
            const float an = static_cast<float>(i) / 9 * 6.2832f + tw * 0.3f;
            const float rr = r.r * (0.75f + 0.25f * hash01(r.seed * 31 + i));
            pts[i] = ImVec2(r.p.x + std::cos(an) * rr, r.p.y + std::sin(an) * rr);
        }
        dl->AddPolyline(pts, 9, alpha(col, 0.18f), u * 1.6f, ImDrawFlags_Closed);
        dl->AddPolyline(pts, 9, col, u * 0.45f, ImDrawFlags_Closed);
    }
    auto rot = [&](float x, float y) { return ImVec2(c.x + x * std::cos(ang) - y * std::sin(ang), c.y + x * std::sin(ang) + y * std::cos(ang)); };
    const ImVec2 ship[4] = {rot(u * 3.5f, 0), rot(-u * 2.5f, u * 2.2f), rot(-u * 1.5f, 0), rot(-u * 2.5f, -u * 2.2f)};
    dl->AddPolyline(ship, 4, alpha(col, 0.2f), u * 1.8f, ImDrawFlags_Closed);
    dl->AddPolyline(ship, 4, col, u * 0.55f, ImDrawFlags_Closed);
    for (const Bullet& bl : bullets)
        if (bl.life > 0)
            glowCircle(dl, bl.p, u * 0.45f, col);
}

// Pong: both paddles chase the ball, as fast as a hand goes; now and then one
// is too late and the other side scores; the ball goes faster at each hit.
void gamePong(const Arcade& g) {
    auto [dl, a, b, c, t, w, h, u, col, dim, faint] = g;
    constexpr float kMatch = 90.0f, kDt = 1.0f / 30.0f;
    const int match = static_cast<int>(t / kMatch);
    const float tm = std::fmod(t, kMatch);
    for (float y = a.y + u; y < b.y; y += u * 3)
        dl->AddRectFilled(ImVec2(c.x - u * 0.3f, y), ImVec2(c.x + u * 0.3f, y + u * 1.5f), faint, u * 0.3f);
    const float ph = u * 9, lx = a.x + u * 2.7f, rx = b.x - u * 2.7f;
    ImVec2 ball(c.x, c.y), v(u * 22, u * 13);
    float ly = c.y - ph * 0.5f, ry = c.y - ph * 0.5f, wait = 0.6f;
    int left = 0, right = 0, rally = 0, hits = 0;
    std::array<ImVec2, 8> trail{};
    const int steps = static_cast<int>(tm / kDt);
    for (int s = 0; s < steps; ++s) {
        // At each return, about one chance in three that the hand stays still.
        const bool slowLeft = hits > 0 && hash01(match * 97 + rally * 31 + hits * 2) < 0.3f, slowRight = hits > 0 && hash01(match * 97 + rally * 31 + hits * 2 + 1) < 0.3f;
        auto chase = [&](float& py, bool coming, bool slow) {
            const float want = (coming ? ball.y : c.y) - ph * 0.5f, most = (slow ? 0.0f : u * 30) * kDt;
            py = std::clamp(py + std::clamp(want - py, -most, most), a.y, b.y - ph);
        };
        chase(ly, v.x < 0, slowLeft);
        chase(ry, v.x > 0, slowRight);
        if (wait > 0) {
            wait -= kDt;
            continue;
        }
        ball.x += v.x * kDt;
        ball.y += v.y * kDt;
        if (ball.y < a.y + u || ball.y > b.y - u) {
            v.y = -v.y;
            ball.y = std::clamp(ball.y, a.y + u, b.y - u);
        }
        const bool atLeft = v.x < 0 && ball.x <= lx + u, atRight = v.x > 0 && ball.x >= rx - u;
        if (atLeft || atRight) {
            const float py = atLeft ? ly : ry;
            if (ball.y >= py - u && ball.y <= py + ph + u) {  // hit: back, a little faster, steered by where it hit
                v.x = -v.x * 1.05f;
                v.y = (ball.y - (py + ph * 0.5f)) / (ph * 0.5f) * u * 18;
                ++hits;
            } else if (ball.x < a.x || ball.x > b.x) {  // missed: a point, the ball served again
                (atLeft ? right : left) += 1;
                ++rally;
                hits = 0;
                ball = c;
                v = ImVec2((rally % 2 ? -1.0f : 1.0f) * u * 22, (hash01(match * 13 + rally) - 0.5f) * u * 30);
                wait = 0.6f;
            }
        }
        for (std::size_t k = trail.size() - 1; k > 0; --k)
            trail[k] = trail[k - 1];
        trail[0] = ball;
    }
    if (wait <= 0)
        for (std::size_t k = 1; k < trail.size(); ++k)
            if (trail[k].x != 0)
                dl->AddCircleFilled(trail[k], u * 1.1f * (1 - static_cast<float>(k) * 0.08f), alpha(col, 0.06f * static_cast<float>(trail.size() - k)));
    glowCircle(dl, ball, u * 1.2f, col);
    glowRect(dl, ImVec2(a.x + u * 1.5f, ly), ImVec2(lx, ly + ph), col, u * 0.6f);
    glowRect(dl, ImVec2(rx, ry), ImVec2(b.x - u * 1.5f, ry + ph), col, u * 0.6f);
    text(dl, gBold, u * 6, c.x - u * 5, a.y + u * 2, dim, std::to_string(left % 10), H::Right);
    text(dl, gBold, u * 6, c.x + u * 5, a.y + u * 2, dim, std::to_string(right % 10), H::Left);
}

// Breakout: the ball breaks the bricks it hits and bounces off them; the
// paddle follows it; the wall comes back when it is gone.
void gameBreakout(const Arcade& g) {
    auto [dl, a, b, c, t, w, h, u, col, dim, faint] = g;
    constexpr float kWave = 45.0f, kDt = 1.0f / 30.0f;
    const int wave = static_cast<int>(t / kWave);
    const float tw = std::fmod(t, kWave);
    const float bw = (w - u * 4) / 7.0f, brickH = u * 2.2f;
    auto brickRect = [&](int row, int k, ImVec2& p0, ImVec2& p1) {
        p0 = ImVec2(a.x + u * 2 + static_cast<float>(k) * bw + u * 0.4f, a.y + u * 2 + static_cast<float>(row) * u * 3);
        p1 = ImVec2(a.x + u * 2 + static_cast<float>(k + 1) * bw - u * 0.4f, p0.y + brickH);
    };
    std::array<bool, 28> brick;
    brick.fill(true);
    ImVec2 ball(c.x, b.y - u * 6), v((hash01(wave * 5) < 0.5f ? -1.0f : 1.0f) * u * 16, -u * 20);
    std::array<ImVec2, 6> trail{};
    int left = 28;
    const int steps = static_cast<int>(tw / kDt);
    for (int s = 0; s < steps && left > 0; ++s) {
        ball.x += v.x * kDt;
        ball.y += v.y * kDt;
        if (ball.x < a.x + u || ball.x > b.x - u)
            v.x = -v.x, ball.x = std::clamp(ball.x, a.x + u, b.x - u);
        if (ball.y < a.y + u)
            v.y = std::abs(v.y);
        if (ball.y > b.y - u * 3.2f && v.y > 0)  // the paddle, always there
            v.y = -std::abs(v.y), v.x = std::clamp(v.x + (hash01(wave * 17 + s) - 0.5f) * u * 8, -u * 22, u * 22);
        for (int i = 0; i < 28; ++i) {
            if (!brick[static_cast<std::size_t>(i)])
                continue;
            ImVec2 p0, p1;
            brickRect(i / 7, i % 7, p0, p1);
            if (ball.x >= p0.x - u && ball.x <= p1.x + u && ball.y >= p0.y - u && ball.y <= p1.y + u) {
                brick[static_cast<std::size_t>(i)] = false;
                --left;
                v.y = -v.y;
                break;
            }
        }
        for (std::size_t k = trail.size() - 1; k > 0; --k)
            trail[k] = trail[k - 1];
        trail[0] = ball;
    }
    for (int i = 0; i < 28; ++i)
        if (brick[static_cast<std::size_t>(i)]) {
            ImVec2 p0, p1;
            brickRect(i / 7, i % 7, p0, p1);
            dl->AddRectFilled(p0, p1, alpha(col, 1.0f - 0.18f * static_cast<float>(i / 7)), u * 0.7f);
        }
    for (std::size_t k = 1; k < trail.size(); ++k)
        if (trail[k].x != 0)
            dl->AddCircleFilled(trail[k], u, alpha(col, 0.07f * static_cast<float>(trail.size() - k)));
    glowCircle(dl, ball, u * 1.1f, col);
    const float pw = u * 10, pxl = std::clamp(ball.x - pw * 0.5f, a.x, b.x - pw);
    glowRect(dl, ImVec2(pxl, b.y - u * 2.5f), ImVec2(pxl + pw, b.y - u * 1.2f), col, u * 0.65f);
}

// Missile Command: missiles fall on the cities; the base fires interceptors
// that bloom where the missiles are; one gets through now and then, and its
// city goes dark until the next wave.
void gameMissiles(const Arcade& g) {
    auto [dl, a, b, c, t, w, h, u, col, dim, faint] = g;
    constexpr float kWave = 14.0f, kFall = 5.0f;
    const int wave = static_cast<int>(t / kWave);
    const float tw = std::fmod(t, kWave);
    const float ground = b.y - u * 2;
    dl->AddLine(ImVec2(a.x, ground), ImVec2(b.x, ground), dim, u * 0.6f);
    const ImVec2 base(c.x, ground - u * 2);
    dl->AddTriangleFilled(ImVec2(c.x - u * 3, ground), ImVec2(c.x + u * 3, ground), ImVec2(c.x, ground - u * 3), col);
    std::array<bool, 4> hit{};
    auto cityX = [&](int k) { return a.x + w * (k < 2 ? 0.1f + 0.17f * static_cast<float>(k) : 0.56f + 0.17f * static_cast<float>(k - 2)); };
    for (int k = 0; k < 6; ++k) {
        const float at = 0.5f + static_cast<float>(k) * 1.4f;
        if (tw < at)
            continue;
        const int city = static_cast<int>(hash01(wave * 19 + k) * 4);
        const ImVec2 from(a.x + w * hash01(wave * 11 + k), a.y), to(cityX(city), ground - u * 2);
        const bool through = hash01(wave * 23 + k) < 0.25f;
        const float cut = through ? 1.0f : 0.55f;  // where it stops: intercepted, or on its city
        const float life = std::min((tw - at) / kFall, cut);
        const ImVec2 head(from.x + (to.x - from.x) * life, from.y + (to.y - from.y) * life);
        if (life < cut) {
            glowLine(dl, from, head, alpha(col, 0.7f), u * 0.35f);
            glowCircle(dl, head, u * 0.5f, IM_COL32(255, 255, 255, 220));
        }
        if (!through) {  // the interceptor, from the base, meeting it
            const float launch = cut - 0.2f, k2 = (tw - at) / kFall;
            const ImVec2 meet(from.x + (to.x - from.x) * cut, from.y + (to.y - from.y) * cut);
            if (k2 >= launch && k2 < cut) {
                const float f = (k2 - launch) / 0.2f;
                const ImVec2 p(base.x + (meet.x - base.x) * f, base.y + (meet.y - base.y) * f);
                dl->AddLine(base, p, faint, u * 0.3f);
                glowCircle(dl, p, u * 0.4f, col);
            }
            const float bloom = (tw - at - cut * kFall) / 1.0f;
            if (bloom >= 0 && bloom < 1) {
                dl->AddCircleFilled(meet, u * 5 * std::sin(bloom * 3.1416f), alpha(col, 0.22f * (1 - bloom)));
                dl->AddCircle(meet, u * 5 * std::sin(bloom * 3.1416f), alpha(col, 0.8f * (1 - bloom)), 24, u * 0.4f);
            }
        } else if (tw - at >= kFall) {
            hit[static_cast<std::size_t>(city)] = true;
            const float flash = (tw - at - kFall) / 0.6f;
            if (flash < 1)
                dl->AddCircleFilled(to, u * 4 * (1 - flash), alpha(IM_COL32(255, 255, 255, 255), 0.5f * (1 - flash)));
        }
    }
    for (int k = 0; k < 4; ++k)
        dl->AddRectFilled(ImVec2(cityX(k) - u * 2, ground - u * 2), ImVec2(cityX(k) + u * 2, ground), hit[static_cast<std::size_t>(k)] ? faint : col, u * 0.6f,
                          ImDrawFlags_RoundCornersTop);
}

// Tetris: each piece falls and lands on the stack, where it leaves it lowest;
// full lines flash and go; the well is emptied when it fills up.
void gameTetris(const Arcade& g) {
    auto [dl, a, b, c, t, w, h, u, col, dim, faint] = g;
    constexpr int kW = 10, kH = 11;
    constexpr float kPiece = 1.6f;
    const float cell = std::min(u * 3.2f, (h - u * 2) / static_cast<float>(kH));
    const float wx = c.x - cell * kW * 0.5f, wy = b.y - u;
    dl->AddLine(ImVec2(wx - u, a.y), ImVec2(wx - u, wy), dim, u * 0.5f);
    dl->AddLine(ImVec2(wx + cell * kW + u, a.y), ImVec2(wx + cell * kW + u, wy), dim, u * 0.5f);
    // Pieces in their four turns, blocks as (x, y) from their top left.
    static constexpr int kPieces[5][4][4][2] = {
        {{{0, 1}, {1, 1}, {2, 1}, {3, 1}}, {{1, 0}, {1, 1}, {1, 2}, {1, 3}}, {{0, 1}, {1, 1}, {2, 1}, {3, 1}}, {{1, 0}, {1, 1}, {1, 2}, {1, 3}}},  // I
        {{{0, 0}, {1, 0}, {0, 1}, {1, 1}}, {{0, 0}, {1, 0}, {0, 1}, {1, 1}}, {{0, 0}, {1, 0}, {0, 1}, {1, 1}}, {{0, 0}, {1, 0}, {0, 1}, {1, 1}}},  // O
        {{{0, 0}, {1, 0}, {2, 0}, {1, 1}}, {{1, 0}, {1, 1}, {1, 2}, {0, 1}}, {{1, 0}, {0, 1}, {1, 1}, {2, 1}}, {{0, 0}, {0, 1}, {0, 2}, {1, 1}}},  // T
        {{{0, 0}, {0, 1}, {0, 2}, {1, 2}}, {{0, 0}, {1, 0}, {2, 0}, {0, 1}}, {{0, 0}, {1, 0}, {1, 1}, {1, 2}}, {{2, 0}, {0, 1}, {1, 1}, {2, 1}}},  // L
        {{{1, 0}, {2, 0}, {0, 1}, {1, 1}}, {{0, 0}, {0, 1}, {1, 1}, {1, 2}}, {{1, 0}, {2, 0}, {0, 1}, {1, 1}}, {{0, 0}, {0, 1}, {1, 1}, {1, 2}}}};  // S
    std::array<std::array<bool, kW>, kH> well{};  // row 0 at the bottom
    auto fits = [&](int p, int r, int x, int y) {  // y: the piece's top row, counted from the bottom
        for (const auto& bl : kPieces[p][r]) {
            const int cx = x + bl[0], cy = y - bl[1];
            if (cx < 0 || cx >= kW || cy < 0 || (cy < kH && well[static_cast<std::size_t>(cy)][static_cast<std::size_t>(cx)]))
                return false;
        }
        return true;
    };
    auto landing = [&](int p, int r, int x) {
        int y = kH + 2;
        while (fits(p, r, x, y - 1))
            --y;
        return y;
    };
    const int pieces = static_cast<int>(t / kPiece);
    const int first = std::max(0, pieces - 60);  // a long enough past to have a stack
    int lastCleared = -1;
    std::array<int, 4> clearedRows{};
    int clearedCount = 0;
    int curP = 0, curR = 0, curX = 0;
    for (int i = first; i <= pieces; ++i) {
        const int p = static_cast<int>(hash01(i * 7 + 3) * 5), r = static_cast<int>(hash01(i * 13 + 1) * 4);
        int bestX = 0, bestY = 1 << 20;
        for (int x = -1; x < kW; ++x) {  // where it lands lowest (ties: by chance)
            if (!fits(p, r, x, kH + 2))
                continue;
            const int y = landing(p, r, x);
            if (y < bestY || (y == bestY && hash01(i * 31 + x) < 0.4f)) {
                bestY = y;
                bestX = x;
            }
        }
        if (i == pieces) {
            curP = p;
            curR = r;
            curX = bestX;
            break;
        }
        if (bestY > kH - 2) {  // full: emptied
            for (auto& row : well)
                row.fill(false);
            continue;
        }
        for (const auto& bl : kPieces[p][r])
            well[static_cast<std::size_t>(bestY - bl[1])][static_cast<std::size_t>(bestX + bl[0])] = true;
        clearedCount = 0;
        for (int y = kH - 1; y >= 0; --y)
            if (std::all_of(well[static_cast<std::size_t>(y)].begin(), well[static_cast<std::size_t>(y)].end(), [](bool on) { return on; })) {
                if (clearedCount < 4)
                    clearedRows[static_cast<std::size_t>(clearedCount++)] = y;
                for (int y2 = y; y2 < kH - 1; ++y2)
                    well[static_cast<std::size_t>(y2)] = well[static_cast<std::size_t>(y2 + 1)];
                well[kH - 1].fill(false);
            }
        if (clearedCount > 0)
            lastCleared = i;
    }
    auto block = [&](float x, float y, ImU32 bc) { dl->AddRectFilled(ImVec2(x + u * 0.25f, y + u * 0.25f), ImVec2(x + cell - u * 0.25f, y + cell - u * 0.25f), bc, u * 0.6f); };
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x)
            if (well[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)])
                block(wx + static_cast<float>(x) * cell, wy - static_cast<float>(y + 1) * cell, alpha(col, 0.55f + 0.04f * static_cast<float>(y % 4)));
    const float into = std::fmod(t, kPiece) / kPiece;
    if (lastCleared == pieces - 1 && into < 0.25f)  // the lines just made: a flash
        for (int k = 0; k < clearedCount; ++k)
            dl->AddRectFilled(ImVec2(wx, wy - static_cast<float>(clearedRows[static_cast<std::size_t>(k)] + 1) * cell), ImVec2(wx + cell * kW, wy - static_cast<float>(clearedRows[static_cast<std::size_t>(k)]) * cell),
                              alpha(IM_COL32(255, 255, 255, 255), 0.7f * (1 - into / 0.25f)), u * 0.6f);
    // The piece falling: from the top to where it lands, then resting a moment.
    const int land = landing(curP, curR, curX);
    const float fallTop = static_cast<float>(kH + 1), y = fallTop - (fallTop - static_cast<float>(land)) * std::min(into / 0.8f, 1.0f);
    for (const auto& bl : kPieces[curP][curR]) {
        const float bx = wx + static_cast<float>(curX + bl[0]) * cell, by = wy - (y - static_cast<float>(bl[1]) + 1) * cell;
        if (by < a.y - cell)
            continue;
        dl->AddRectFilled(ImVec2(bx - u * 0.4f, by - u * 0.4f), ImVec2(bx + cell + u * 0.4f, by + cell + u * 0.4f), alpha(col, 0.15f), u);
        block(bx, by, col);
    }
}

// Galaga: the fighter fires at the bug above it, which blows up; one bug
// dives in a loop and goes back to its place; a new formation when all are gone.
void gameGalaga(const Arcade& g) {
    auto [dl, a, b, c, t, w, h, u, col, dim, faint] = g;
    constexpr float kWave = 18.0f;
    const int wave = static_cast<int>(t / kWave);
    const float tw = std::fmod(t, kWave);
    auto bug = [&](ImVec2 p, ImU32 bc, float flap) {
        dl->AddEllipseFilled(ImVec2(p.x - u * 1.6f, p.y), ImVec2(u * 1.4f, u * (0.7f + 0.5f * flap)), alpha(bc, 0.6f));
        dl->AddEllipseFilled(ImVec2(p.x + u * 1.6f, p.y), ImVec2(u * 1.4f, u * (0.7f + 0.5f * flap)), alpha(bc, 0.6f));
        glowCircle(dl, p, u * 1.1f, bc);
    };
    auto slot = [&](int i, float s) {
        return ImVec2(a.x + w * (0.14f + 0.145f * static_cast<float>(i % 6)) + std::sin(s * 0.8f) * u * 3, a.y + u * 5 + static_cast<float>(i / 6) * u * 6);
    };
    auto fighterX = [&](float s) { return c.x + std::sin(s * 0.7f + static_cast<float>(wave)) * w * 0.3f; };
    const int diver = static_cast<int>(hash01(wave * 3) * 12);
    auto diving = [&](float s, ImVec2& p) {  // the diver, out of its place for the first half of each 5 s
        const float d = std::fmod(s, 5.0f) / 2.5f;
        if (d >= 1)
            return false;
        const ImVec2 home = slot(diver, s), turn = ImVec2(c.x + std::sin(d * 6.2832f) * w * 0.32f, a.y + u * 5 + (1 - std::cos(d * 6.2832f)) * h * 0.3f);
        const float back = std::sin(d * 3.1416f);
        p = ImVec2(home.x + (turn.x - home.x) * back, home.y + (turn.y - home.y) * back);
        return true;
    };
    std::array<float, 12> dead;
    dead.fill(kWave * 2);
    const float fy = b.y - u * 4, speed = h * 1.1f;
    struct Shot {
        float at, x, end;
    };
    std::array<Shot, 18> shots{};
    for (int k = 0; k < 18; ++k) {
        const float at = 0.6f + static_cast<float>(k) * 0.9f, x = fighterX(at);
        Shot s{at, x, at + h / speed};
        float bestHit = 1e9f;
        int who = -1;
        for (int i = 0; i < 12; ++i) {  // the first bug in its way
            ImVec2 p = slot(i, at);
            if (i == diver)
                diving(at, p);
            const float hit = at + (fy - u * 4 - p.y) / speed;
            if (dead[static_cast<std::size_t>(i)] < hit || std::abs(p.x - x) > u * 2 || hit >= bestHit)
                continue;
            bestHit = hit;
            who = i;
        }
        if (who >= 0) {
            dead[static_cast<std::size_t>(who)] = bestHit;
            s.end = bestHit;
        }
        shots[static_cast<std::size_t>(k)] = s;
    }
    const float flap = tri01(t * 4);
    for (int i = 0; i < 12; ++i) {
        ImVec2 p = slot(i, tw);
        if (i == diver)
            diving(tw, p);
        const float d = dead[static_cast<std::size_t>(i)];
        if (tw < d)
            bug(p, i / 6 == 0 || i == diver ? col : dim, flap);
        else if (tw < d + 0.35f)
            for (int k = 0; k < 8; ++k) {
                const float an = static_cast<float>(k) * 0.785f, r = u * (1 + 8 * (tw - d));
                dl->AddCircleFilled(ImVec2(p.x + std::cos(an) * r, p.y + std::sin(an) * r), u * 0.4f, alpha(col, 1 - (tw - d) / 0.35f));
            }
    }
    const float fx = fighterX(tw);
    dl->AddTriangleFilled(ImVec2(fx, fy - u * 3), ImVec2(fx - u * 2.5f, fy + u * 1.5f), ImVec2(fx + u * 2.5f, fy + u * 1.5f), col);
    dl->AddCircleFilled(ImVec2(fx, fy), u * 3.5f, alpha(col, 0.1f));
    for (const Shot& s : shots)
        if (tw >= s.at && tw < s.end) {
            const float sy = fy - u * 4 - (tw - s.at) * speed;
            glowLine(dl, ImVec2(s.x, sy), ImVec2(s.x, sy - u * 2), IM_COL32(255, 255, 255, 220), u * 0.4f);
        }
}

// Donkey Kong: barrels roll down the girders; a little man walks up from the
// bottom, climbs the ladders and jumps over the barrels on his way to Kong.
void gameKong(const Arcade& g) {
    auto [dl, a, b, c, t, w, h, u, col, dim, faint] = g;
    const int floors = 3;
    auto girderY = [&](int f, float x) {
        const float y0 = a.y + u * 9 + static_cast<float>(f) * (h - u * 12) / static_cast<float>(floors - 1);
        const float tilt = (f % 2 ? 1.0f : -1.0f) * u * 2;
        return y0 + tilt * ((x - a.x) / w - 0.5f);
    };
    auto ladderX = [&](int f) { return f % 2 ? a.x + w * 0.2f : a.x + w * 0.75f; };  // between floor f and f + 1
    for (int f = 0; f < floors; ++f) {
        const ImVec2 l(a.x + (f % 2 ? u * 4 : 0), girderY(f, a.x)), r(b.x - (f % 2 ? 0 : u * 4), girderY(f, b.x));
        glowLine(dl, l, r, dim, u * 1.2f);
        for (float x = l.x + u * 2; x < r.x; x += u * 4)
            dl->AddCircleFilled(ImVec2(x, girderY(f, x)), u * 0.35f, col);
        if (f < floors - 1) {
            const float lx = ladderX(f);
            for (float yy = girderY(f, lx) + u; yy < girderY(f + 1, lx) - u; yy += u * 1.5f)
                dl->AddLine(ImVec2(lx - u * 1.2f, yy), ImVec2(lx + u * 1.2f, yy), faint, u * 0.4f);
        }
    }
    auto barrelX = [&](int f, float s) {
        const float dir = f % 2 ? -1.0f : 1.0f, prog = std::fmod(s * 0.25f + static_cast<float>(f) * 0.33f, 1.0f);
        return std::pair{dir > 0 ? a.x + u * 3 + prog * (w - u * 6) : b.x - u * 3 - prog * (w - u * 6), prog};
    };
    for (int f = 0; f < floors; ++f) {  // a barrel per floor, rolling the floor's way
        const auto [x, prog] = barrelX(f, t);
        const float dir = f % 2 ? -1.0f : 1.0f;
        const ImVec2 bc(x, girderY(f, x) - u * 2.2f);
        glowCircle(dl, bc, u * 1.8f, col);
        const float ang = prog * 25.0f * dir;
        dl->AddLine(ImVec2(bc.x - std::cos(ang) * u * 1.4f, bc.y - std::sin(ang) * u * 1.4f), ImVec2(bc.x + std::cos(ang) * u * 1.4f, bc.y + std::sin(ang) * u * 1.4f),
                    IM_COL32(20, 20, 30, 200), u * 0.5f);
    }
    dl->AddRectFilled(ImVec2(a.x + u * 2, girderY(0, a.x) - u * 7), ImVec2(a.x + u * 7, girderY(0, a.x) - u * 1.5f), dim, u * 1.2f);  // Kong, at the top
    // The little man: along floor 2, up to floor 1, along it, up to floor 0, to Kong; then again.
    const float walk = u * 6, climb = u * 4;
    struct Leg {
        int floor;
        float x0, x1;
        bool up;
    };
    const Leg legs[5] = {{2, b.x - u * 6, ladderX(1), false}, {1, ladderX(1), ladderX(1), true}, {1, ladderX(1), ladderX(0), false}, {0, ladderX(0), ladderX(0), true},
                         {0, ladderX(0), a.x + u * 10, false}};
    float total = 0;
    float length[5];
    for (int k = 0; k < 5; ++k) {
        length[k] = legs[k].up ? (girderY(legs[k].floor + 1, legs[k].x0) - girderY(legs[k].floor, legs[k].x0)) / climb : std::abs(legs[k].x1 - legs[k].x0) / walk;
        total += length[k];
    }
    float s = std::fmod(t, total + 1.0f);
    int leg = 0;
    while (leg < 4 && s > length[leg]) {
        s -= length[leg];
        ++leg;
    }
    const Leg& l = legs[leg];
    const float f = std::clamp(s / std::max(length[leg], 0.01f), 0.0f, 1.0f);
    float mx, my;
    if (l.up) {
        mx = l.x0;
        my = girderY(l.floor + 1, mx) + (girderY(l.floor, mx) - girderY(l.floor + 1, mx)) * f;
    } else {
        mx = l.x0 + (l.x1 - l.x0) * f;
        my = girderY(l.floor, mx);
        const float bx = barrelX(l.floor, t).first;  // a barrel coming: a jump over it
        if (std::abs(bx - mx) < u * 5)
            my -= u * 4 * std::cos((bx - mx) / (u * 5) * 1.5708f);
    }
    const float step = std::fmod(t * 6, 2.0f) < 1 ? 1.0f : -1.0f;
    dl->AddCircleFilled(ImVec2(mx, my - u * 4.6f), u * 1.0f, col);  // head
    dl->AddRectFilled(ImVec2(mx - u * 1.0f, my - u * 3.6f), ImVec2(mx + u * 1.0f, my - u * 1.6f), col, u * 0.4f);  // body
    dl->AddLine(ImVec2(mx, my - u * 1.6f), ImVec2(mx - u * 0.8f * step, my), col, u * 0.5f);  // legs
    dl->AddLine(ImVec2(mx, my - u * 1.6f), ImVec2(mx + u * 0.8f * step, my), col, u * 0.5f);
}

// Q*bert: he hops around the pyramid, lighting the tops he lands on; when all
// are lit they flash and go dark; a snake, a hollow ball, follows his trail.
void gameQbert(const Arcade& g) {
    auto [dl, a, b, c, t, w, h, u, col, dim, faint] = g;
    const float s = u * 3.6f;  // half a cube's width
    const ImVec2 top(c.x, a.y + u * 6);
    auto cubeAt = [&](int r, int k) { return ImVec2(top.x + (static_cast<float>(k) - static_cast<float>(r) * 0.5f) * s * 2, top.y + static_cast<float>(r) * s * 1.5f); };
    constexpr float kHop = 0.7f;
    const int hops = static_cast<int>(t / kHop);
    // His path from the level's start: random hops that stay on the pyramid.
    std::array<std::array<int, 2>, 64> path{};
    std::array<bool, 10> lit{};
    int count = 0, levelStart = std::max(0, hops - 60), litCount = 0, done = -1;
    int r = 0, k = 0;
    for (int i = levelStart; i <= hops; ++i) {
        if (litCount == 10) {  // all lit: they flash, then a new level
            if (done < 0)
                done = i;
            if (i - done >= 2) {
                lit.fill(false);
                litCount = 0;
                done = -1;
                r = k = 0;
                count = 0;
            }
        } else {
            const float pick = hash01(i * 11 + 5);
            const int moves[4][2] = {{1, 0}, {1, 1}, {-1, -1}, {-1, 0}};
            for (int m = 0; m < 4; ++m) {
                const auto& mv = moves[(static_cast<int>(pick * 4) + m) % 4];
                const int r2 = r + mv[0], k2 = k + mv[1];
                if (r2 >= 0 && r2 < 4 && k2 >= 0 && k2 <= r2) {
                    r = r2;
                    k = k2;
                    break;
                }
            }
        }
        const int cube = r * (r + 1) / 2 + k;
        if (!lit[static_cast<std::size_t>(cube)]) {
            lit[static_cast<std::size_t>(cube)] = true;
            ++litCount;
        }
        path[static_cast<std::size_t>(count++ % 64)] = {r, k};
    }
    const bool flash = litCount == 10 && std::fmod(t, 0.3f) < 0.15f;
    for (int rr = 0; rr < 4; ++rr)
        for (int kk = 0; kk <= rr; ++kk) {
            const ImVec2 p = cubeAt(rr, kk);
            const bool on = lit[static_cast<std::size_t>(rr * (rr + 1) / 2 + kk)] && !flash;
            const ImVec2 t0(p.x, p.y - s * 0.5f), t1(p.x + s, p.y), t2(p.x, p.y + s * 0.5f), t3(p.x - s, p.y);
            dl->AddQuadFilled(t0, t1, t2, t3, on ? col : alpha(col, 0.3f));
            dl->AddQuadFilled(t3, t2, ImVec2(p.x, p.y + s * 1.6f), ImVec2(p.x - s, p.y + s * 1.1f), alpha(col, 0.18f));
            dl->AddQuadFilled(t2, t1, ImVec2(p.x + s, p.y + s * 1.1f), ImVec2(p.x, p.y + s * 1.6f), alpha(col, 0.1f));
        }
    const float f = std::fmod(t, kHop) / kHop;
    auto hopper = [&](int back, float lift) {  // `back` hops behind him on his path
        if (count - 1 - back < 1)
            return std::optional<ImVec2>{};
        const auto& p0 = path[static_cast<std::size_t>((count - 2 - back) % 64)];
        const auto& p1 = path[static_cast<std::size_t>((count - 1 - back) % 64)];
        const ImVec2 q0 = cubeAt(p0[0], p0[1]), q1 = cubeAt(p1[0], p1[1]);
        return std::optional<ImVec2>{ImVec2(q0.x + (q1.x - q0.x) * f, q0.y + (q1.y - q0.y) * f - s * 0.9f - std::sin(f * 3.1416f) * u * lift)};
    };
    if (const auto snake = hopper(3, 3))  // the snake: hollow, its eyes on
        if (litCount < 10) {
            dl->AddCircle(*snake, u * 1.5f, col, 16, u * 0.5f);
            dl->AddCircleFilled(ImVec2(snake->x - u * 0.5f, snake->y - u * 0.3f), u * 0.3f, col);
            dl->AddCircleFilled(ImVec2(snake->x + u * 0.5f, snake->y - u * 0.3f), u * 0.3f, col);
        }
    if (const auto him = hopper(0, 4))
        glowCircle(dl, *him, u * 1.6f, IM_COL32(255, 255, 255, 235));
}

// One game in the box a-b, its shapes in `col`.
void arcade(ImDrawList* dl, int game, ImVec2 a, ImVec2 b, double time, ImU32 col) {
    const float w = b.x - a.x, h = b.y - a.y, u = h / 40.0f;  // a unit: a fortieth of the height
    const Arcade g{dl, a, b, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), static_cast<float>(std::fmod(time, 3600.0)), w, h, u, col, alpha(col, 0.35f), alpha(col, 0.15f)};
    dl->PushClipRect(a, b, true);
    switch (game) {
    case 0: gamePacMan(g); break;
    case 1: gameInvaders(g); break;
    case 2: gameAsteroids(g); break;
    case 3: gamePong(g); break;
    case 4: gameBreakout(g); break;
    case 5: gameMissiles(g); break;
    case 6: gameTetris(g); break;
    case 7: gameGalaga(g); break;
    case 8: gameKong(g); break;
    default: gameQbert(g); break;
    }
    dl->PopClipRect();
}

// The idle animation of an empty LOOP box: its game on a grey screen.
// The idle screen of an empty LOOP box: its game on a grey screen, or the
// screen still (art -1).
void idleArt(ImDrawList* dl, int art, ImVec2 a, ImVec2 b, double time) {
    screen(dl, a, b, kIdleTint, [&] {
        if (art >= 0)
            arcade(dl, art % kIdleArtCount, ImVec2(a.x + px(4), a.y + px(4)), ImVec2(b.x - px(4), b.y - px(4)), time, kIdleInk);
    });
}

// Screen geometry shared by the modules.
struct ScreenBox {
    ImVec2 a, b;
};

// Where the LOOP panels start below their module's screen, the same in every
// module so their boxes line up.
float loopOffset() { return px(108); }

// The height the modules' screens are sized from: the whole top row, so every
// module has the same screen whatever its own height.
float gScreenRef = 0;

ScreenBox screenBox(float x, float top, float w, float h) {
    if (gScreenRef > 0)
        h = gScreenRef;
    const float pad = px(10);
    const float sh = std::clamp(h * 0.30f, px(100), (w - 2 * pad) * 0.85f);
    return {ImVec2(x + pad, top + px(10)), ImVec2(x + w - pad, top + px(10) + sh)};
}

// A loop's stretch as shown: "+2.5x" lasts 2.5 times as long, "-2.5x" 2.5 times less.
std::string stretchText(int stretch) {
    if (stretch == 0)
        return "1x";
    const int halves = 2 + std::abs(stretch);  // the factor, in halves
    char buf[16];
    if (halves % 2 == 0)
        std::snprintf(buf, sizeof buf, "%c%dx", stretch > 0 ? '+' : '-', halves / 2);
    else
        std::snprintf(buf, sizeof buf, "%c%d.5x", stretch > 0 ? '+' : '-', halves / 2);
    return buf;
}

// A synced loop's length: "1 BEAT", "3 BEATS", "1 BAR", "2.5 BARS".
std::string beatsText(double beats, int beatsPerBar) {
    char buf[24];
    const double bars = beats / beatsPerBar;
    const bool wholeBeats = std::abs(beats - std::round(beats)) < 1e-6;
    const bool halfBars = std::abs(bars * 2 - std::round(bars * 2)) < 1e-6;
    if (halfBars && bars >= 1.0) {
        if (std::abs(bars - std::round(bars)) < 1e-6)
            std::snprintf(buf, sizeof buf, "%d %s", static_cast<int>(std::round(bars)), std::round(bars) == 1 ? "BAR" : "BARS");
        else
            std::snprintf(buf, sizeof buf, "%.1f BARS", bars);
    } else if (wholeBeats) {
        std::snprintf(buf, sizeof buf, "%d %s", static_cast<int>(std::round(beats)), std::round(beats) == 1 ? "BEAT" : "BEATS");
    } else {
        std::snprintf(buf, sizeof buf, "%.1f BEATS", beats);
    }
    return buf;
}

// The beat grid of a synced note loop's clip over [x0, x1]: a line per beat,
// stronger on bars, and the bars' numbers along the top. Where beats would crowd (a loop
// stretched far), a line per bar, then every 2, 4, 8... bars.
void beatGrid(ImDrawList* dl, ImFont* font, float x0, float x1, float y0, float y1, double beats, int beatsPerBar) {
    if (beats <= 0 || x1 <= x0)
        return;
    const float perBeat = (x1 - x0) / static_cast<float>(beats);
    int step = 1;  // beats between lines
    if (perBeat < px(14)) {
        step = beatsPerBar;
        while (static_cast<float>(step) * perBeat < px(14))
            step *= 2;
    }
    const bool numbers = static_cast<float>(std::max(step, beatsPerBar)) * perBeat > px(22);
    if (numbers)  // a ruler along the top, the bars numbered on it
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y0 + px(13)), IM_COL32(0, 0, 0, 70));
    for (int k = 0; k < beats - 1e-6; k += step) {
        const float x = x0 + (x1 - x0) * static_cast<float>(k / beats);
        const bool bar = k % beatsPerBar == 0;
        if (k > 0)
            dl->AddLine(ImVec2(x, y0), ImVec2(x, y1), bar ? IM_COL32(255, 255, 255, 70) : IM_COL32(255, 255, 255, 20), px(bar ? 1.2f : 1.0f));
        if (bar && numbers)
            text(dl, font, px(10), x + px(3), y0 + px(6.5f), T::kLabel, std::to_string(k / beatsPerBar + 1), H::Left, V::Middle);
    }
}

// A loop's length as shown, stretched: "4.0 s", "12:30 min".
std::string durationText(double seconds) {
    char buf[24];
    if (seconds < 60.0)
        std::snprintf(buf, sizeof buf, "%.1f s", seconds);
    else
        std::snprintf(buf, sizeof buf, "%d:%02d min", static_cast<int>(seconds) / 60, static_cast<int>(seconds) % 60);
    return buf;
}

// While Shift is on, top right of a stick's or the touchpad's screen: what
// moving it changes in its loops, their lengths or their amplitudes (Shift +
// its click switches).
void shiftModeBadge(ImDrawList* dl, ImVec2 a, ImVec2 b, Engine::ShapeMode mode, ImU32 color) {
    const char* label = mode == Engine::ShapeMode::Offset ? "OFS" : mode == Engine::ShapeMode::Amplitude ? "AMP" : "LEN";
    const float w = textWidth(gBold, px(11), label) + px(14);
    badge(dl, gBold, px(11), b.x - px(8) - w * 0.5f, a.y + px(8), px(20), label, T::kText, alpha(color, 0.3f), color);
}

}  // namespace

std::string loopBeatsText(double beats, int beatsPerBar) { return beatsText(beats, beatsPerBar); }
std::string loopDurationText(double seconds) { return durationText(seconds); }

void PerformanceView::setLook(Look look) { gLook = static_cast<int>(look); }

PerformanceView::PerformanceView() {
    std::mt19937 random(std::random_device{}());
    // The two games of each channel: the least played so far first (dealt
    // evenly), none of the channel before (nor, for the last, of the first),
    // never a pair already dealt. Drawn again in the rare case it gets stuck.
    constexpr std::size_t kChannels = 16;
    std::array<std::array<int, 2>, kChannels> games{};
    for (bool done = false; !done;) {
        done = true;
        std::array<int, kIdleArtCount> used{};
        for (std::size_t c = 0; c < kChannels && done; ++c) {
            std::array<int, kIdleArtCount> order{};
            for (int i = 0; i < kIdleArtCount; ++i)
                order[static_cast<std::size_t>(i)] = i;
            std::shuffle(order.begin(), order.end(), random);
            std::stable_sort(order.begin(), order.end(), [&](int x, int y) { return used[static_cast<std::size_t>(x)] < used[static_cast<std::size_t>(y)]; });
            auto allowed = [&](int g) {
                if (c > 0 && (games[c - 1][0] == g || games[c - 1][1] == g))
                    return false;
                return !(c == kChannels - 1 && (games[0][0] == g || games[0][1] == g));
            };
            bool found = false;
            for (std::size_t i = 0; i < order.size() && !found; ++i)
                for (std::size_t j = i + 1; j < order.size() && !found; ++j) {
                    const int g0 = order[i], g1 = order[j];
                    if (!allowed(g0) || !allowed(g1))
                        continue;
                    bool dealt = false;
                    for (std::size_t k = 0; k < c; ++k)
                        dealt = dealt || (std::min(games[k][0], games[k][1]) == std::min(g0, g1) && std::max(games[k][0], games[k][1]) == std::max(g0, g1));
                    if (dealt)
                        continue;
                    games[c] = {g0, g1};
                    ++used[static_cast<std::size_t>(g0)];
                    ++used[static_cast<std::size_t>(g1)];
                    found = true;
                }
            done = found;
        }
    }
    // The two boxes of five that play them, never the same pair as the channel before.
    for (std::size_t c = 0; c < kChannels; ++c) {
        std::array<int, 5> boxes{0, 1, 2, 3, 4};
        do
            std::shuffle(boxes.begin(), boxes.end(), random);
        while (c > 0 && idlePlays_[c - 1] == ((1u << boxes[0]) | (1u << boxes[1])));
        idlePlays_[c] = static_cast<std::uint8_t>((1u << boxes[0]) | (1u << boxes[1]));
        idleArt_[c].fill(0);
        idleArt_[c][static_cast<std::size_t>(boxes[0])] = static_cast<std::uint8_t>(games[c][0]);
        idleArt_[c][static_cast<std::size_t>(boxes[1])] = static_cast<std::uint8_t>(games[c][1]);
    }
}

float PerformanceView::smooth(int id, float target, float speed) {
    auto& v = smoothed_[static_cast<std::size_t>(id)];
    if (!smoothedInit_[static_cast<std::size_t>(id)]) {
        smoothedInit_[static_cast<std::size_t>(id)] = true;
        v = target;
    }
    v += (target - v) * std::min(1.0f, dt_ * speed);
    return v;
}

void PerformanceView::click(const std::string& spec) { clicked_ = spec; }

void PerformanceView::menuOnRightClick(const MenuTarget& target, bool recorded, bool locked, const ImVec2* a, const ImVec2* b) {
    if (!ImGui::IsItemHovered() || (a && !ImGui::IsMouseHoveringRect(*a, *b)))
        return;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        menuRequest_ = MenuRequest{target, ImGui::GetIO().MousePos};
    if ((recorded || locked) && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && ImGui::BeginTooltip()) {
        if (locked)
            ImGui::TextUnformatted("Locked: Record keeps it");
        ImGui::EndTooltip();
    }
}

bool PerformanceView::focusable(const std::string& id, ImVec2 a, ImVec2 b, const MenuTarget& target) {
    if (!gFocusItems)
        return false;
    focusTargets_.push_back({id, target});
    return focusItem(id, a, b);
}

std::optional<PerformanceView::MenuTarget> PerformanceView::focusTarget() const {
    for (const auto& [id, target] : focusTargets_)
        if (id == focus_)
            return target;
    for (const FocusItem& item : focusItems_)
        if (item.id == focus_)
            return MenuTarget{MenuTarget::Kind::Control};  // its window
    return std::nullopt;
}

void PerformanceView::moveFocus(int dx, int dy) {
    const FocusItem* now = nullptr;
    for (const FocusItem& item : focusItems_)
        if (item.id == focus_)
            now = &item;
    if (!now) {
        if (!focusItems_.empty())
            focus_ = focusItems_.front().id;
        return;
    }
    const ImVec2 c((now->a.x + now->b.x) * 0.5f, (now->a.y + now->b.y) * 0.5f);
    const FocusItem* best = nullptr;
    float bestScore = 1e9f;
    for (const FocusItem& item : focusItems_) {
        if (&item == now)
            continue;
        const ImVec2 o((item.a.x + item.b.x) * 0.5f, (item.a.y + item.b.y) * 0.5f);
        const float along = dx != 0 ? (o.x - c.x) * static_cast<float>(dx) : (o.y - c.y) * static_cast<float>(dy);
        if (along <= px(2))
            continue;
        const float across = dx != 0 ? std::abs(o.y - c.y) : std::abs(o.x - c.x);
        const float score = along + across * 2.5f;
        if (score < bestScore) {
            bestScore = score;
            best = &item;
        }
    }
    if (best)
        focus_ = best->id;
}

void PerformanceView::stretchWheel(std::uint16_t tracks, ImVec2 a, ImVec2 b) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool amplitude = io.KeyCtrl && !io.KeyShift;            // Ctrl + wheel: the amplitude
    const bool offset = io.KeyAlt && !io.KeyShift && !io.KeyCtrl;  // Alt + wheel: the offset
    if ((!io.KeyShift && !amplitude && !offset) || !ImGui::IsWindowHovered() || !ImGui::IsMouseHoveringRect(a, b))
        return;
    // Some systems turn Shift + wheel into a horizontal scroll.
    const float wheel = io.MouseWheel != 0.0f ? io.MouseWheel : io.MouseWheelH;
    if (wheel == 0.0f)
        return;
    wheelRest_ += wheel;
    const int notches = static_cast<int>(wheelRest_);
    if (notches == 0)
        return;
    wheelRest_ -= static_cast<float>(notches);
    // Turned quickly, each notch goes further: 100x is 198 steps away.
    wheelStreak_ = time_ - lastWheel_ < 0.12 ? wheelStreak_ + 1 : 0;
    lastWheel_ = time_;
    const int accel = std::min(1 + wheelStreak_ / 2, amplitude || offset ? 4 : 10);
    using K = StretchRequest::Kind;
    stretch_ = StretchRequest{offset ? K::Offset : amplitude ? K::Amplitude : K::Stretch, tracks, notches * accel};
    auto& shown = offset ? offsetShown_ : amplitude ? amplitudeShown_ : stretchShown_;
    for (std::size_t i = 0; i < shown.size(); ++i)
        if (tracks & (1u << i))
            shown[i] = time_;
}

float PerformanceView::drawStretchChip(ImDrawList* dl, float right, float y, int stretch, ImU32 color) {
    return stretch == 0 ? right : drawChip(dl, right, y, stretchText(stretch), color);
}

// While the offset changes (and a moment after), a gauge across the bottom of
// the lane: -100 % to +100 %, 0 marked.
void PerformanceView::drawOffsetGauge(ImDrawList* dl, ImVec2 ga, ImVec2 gb, std::uint16_t tracks, int offset, ImU32 color) {
    double shownAt = -1e9;
    for (std::size_t i = 0; i < offsetShown_.size(); ++i)
        if (tracks & (1u << i))
            shownAt = std::max(shownAt, offsetShown_[i]);
    const double age = time_ - shownAt;
    if (age > 1.6)
        return;
    const float a = age < 1.2 ? 1.0f : static_cast<float>(1.0 - (age - 1.2) / 0.4);
    const ImVec2 ba(ga.x + px(6), gb.y - px(34)), bb(gb.x - px(6), gb.y - px(6));
    dl->AddRectFilled(ba, bb, IM_COL32(0x14, 0x16, 0x19, static_cast<int>(240 * a)), px(5));
    dl->AddRect(ba, bb, alpha(IM_COL32(0x2E, 0x32, 0x38, 255), a), px(5), px(1));
    const float x0 = ba.x + px(12), x1 = bb.x - px(12), ty = bb.y - px(9), ly = ba.y + px(9);
    auto xAt = [&](int pct) { return x0 + (x1 - x0) * static_cast<float>(pct + Engine::kMaxOffset) / static_cast<float>(2 * Engine::kMaxOffset); };
    const float zero = xAt(0), at = xAt(std::clamp(offset, -Engine::kMaxOffset, Engine::kMaxOffset));
    dl->AddLine(ImVec2(x0, ty), ImVec2(x1, ty), alpha(IM_COL32(0x4A, 0x4F, 0x57, 255), a), px(2));
    dl->AddLine(ImVec2(zero, ty - px(4)), ImVec2(zero, ty + px(4)), alpha(T::kDim, a), px(1.5f));
    dl->AddLine(ImVec2(std::min(zero, at), ty), ImVec2(std::max(zero, at), ty), alpha(color, a), px(3));
    dl->AddCircleFilled(ImVec2(at, ty), px(4.5f), alpha(color, a));
    const std::string value = std::string("OFS ") + (offset > 0 ? "+" : "") + std::to_string(offset) + "%";
    const float vw = textWidth(gBold, px(10), value);
    const float vx = std::clamp(at, x0 + vw * 0.5f, x1 - vw * 0.5f);
    auto fixed = [&](float x, const char* label, H align) {
        const float w = textWidth(gMedium, px(10), label);
        const float l = align == H::Left ? x : align == H::Right ? x - w : x - w * 0.5f;
        if (l + w < vx - vw * 0.5f - px(4) || l > vx + vw * 0.5f + px(4))
            text(dl, gMedium, px(10), x, ly, alpha(T::kDim, a), label, align, V::Middle);
    };
    fixed(x0 - px(6), "-100%", H::Left);
    if (offset != 0)
        fixed(zero, "0", H::Center);
    fixed(x1 + px(6), "+100%", H::Right);
    text(dl, gBold, px(10), vx, ly, alpha(T::kText, a), value, H::Center, V::Middle);
}

float PerformanceView::drawAmplitudeChip(ImDrawList* dl, float right, float y, int amplitude, ImU32 color) {
    return amplitude == 100 ? right : drawChip(dl, right, y, "AMP " + std::to_string(amplitude) + "%", color);
}

float PerformanceView::drawChip(ImDrawList* dl, float right, float y, const std::string& label, ImU32 color) {
    const float w = textWidth(gBold, px(10), label) + px(10);
    const ImVec2 a(right - w, y - px(7)), b(right, y + px(7));
    dl->AddRectFilled(a, b, alpha(color, 0.2f), px(7));
    dl->AddRect(a, b, alpha(color, 0.8f), px(7), px(1));
    text(dl, gBold, px(10), (a.x + b.x) * 0.5f, y, T::kText, label, H::Center, V::Middle);
    return a.x;
}

// While the amplitude changes (and a moment after), a gauge across the bottom
// of the LOOP box, like the stretch's: 0 % on the left, 100 % (as recorded)
// marked, up to 800 % on the right.
void PerformanceView::drawAmplitudeGauge(ImDrawList* dl, ImVec2 ga, ImVec2 gb, std::uint16_t tracks, int amplitude, ImU32 color) {
    double shownAt = -1e9;
    for (std::size_t i = 0; i < amplitudeShown_.size(); ++i)
        if (tracks & (1u << i))
            shownAt = std::max(shownAt, amplitudeShown_[i]);
    const double age = time_ - shownAt;
    if (age > 1.6)
        return;
    const float a = age < 1.2 ? 1.0f : static_cast<float>(1.0 - (age - 1.2) / 0.4);
    const ImVec2 ba(ga.x + px(6), gb.y - px(34)), bb(gb.x - px(6), gb.y - px(6));
    dl->AddRectFilled(ba, bb, IM_COL32(0x14, 0x16, 0x19, static_cast<int>(240 * a)), px(5));
    dl->AddRect(ba, bb, alpha(IM_COL32(0x2E, 0x32, 0x38, 255), a), px(5), px(1));
    const float x0 = ba.x + px(12), x1 = bb.x - px(12), ty = bb.y - px(9), ly = ba.y + px(9);
    // 0-100 % on the first third, 100-800 % on the rest.
    auto xAt = [&](int pct) {
        const float f = pct <= 100 ? 0.35f * static_cast<float>(pct) / 100.0f
                                   : 0.35f + 0.65f * static_cast<float>(pct - 100) / static_cast<float>(Engine::kMaxAmplitude - 100);
        return x0 + (x1 - x0) * f;
    };
    const float one = xAt(100), at = xAt(std::clamp(amplitude, 0, Engine::kMaxAmplitude));
    dl->AddLine(ImVec2(x0, ty), ImVec2(x1, ty), alpha(IM_COL32(0x4A, 0x4F, 0x57, 255), a), px(2));
    dl->AddLine(ImVec2(one, ty - px(4)), ImVec2(one, ty + px(4)), alpha(T::kDim, a), px(1.5f));
    dl->AddLine(ImVec2(std::min(one, at), ty), ImVec2(std::max(one, at), ty), alpha(color, a), px(3));  // away from as recorded
    dl->AddCircleFilled(ImVec2(at, ty), px(4.5f), alpha(color, a));
    const std::string value = "AMP " + std::to_string(amplitude) + "%";
    const float vw = textWidth(gBold, px(10), value);
    const float vx = std::clamp(at, x0 + vw * 0.5f, x1 - vw * 0.5f);
    auto fixed = [&](float x, const char* label, H align) {
        const float w = textWidth(gMedium, px(10), label);
        const float l = align == H::Left ? x : align == H::Right ? x - w : x - w * 0.5f;
        if (l + w < vx - vw * 0.5f - px(4) || l > vx + vw * 0.5f + px(4))
            text(dl, gMedium, px(10), x, ly, alpha(T::kDim, a), label, align, V::Middle);
    };
    fixed(x0 - px(6), "0%", H::Left);
    if (amplitude != 100)
        fixed(one, "100%", H::Center);
    fixed(x1 + px(6), "800%", H::Right);
    text(dl, gBold, px(10), vx, ly, alpha(T::kText, a), value, H::Center, V::Middle);
}

// While the wheel turns (and a moment after), a gauge across the bottom of the
// LOOP box: -20x on the left, 1x, +100x on the right, on a log scale.
void PerformanceView::drawStretchGauge(ImDrawList* dl, ImVec2 ga, ImVec2 gb, std::uint16_t tracks, int stretch, ImU32 color) {
    double shownAt = -1e9;
    for (std::size_t i = 0; i < stretchShown_.size(); ++i)
        if (tracks & (1u << i))
            shownAt = std::max(shownAt, stretchShown_[i]);
    const double age = time_ - shownAt;
    if (age > 1.6)
        return;
    const float a = age < 1.2 ? 1.0f : static_cast<float>(1.0 - (age - 1.2) / 0.4);
    const ImVec2 ba(ga.x + px(6), gb.y - px(34)), bb(gb.x - px(6), gb.y - px(6));
    dl->AddRectFilled(ba, bb, IM_COL32(0x14, 0x16, 0x19, static_cast<int>(240 * a)), px(5));
    dl->AddRect(ba, bb, alpha(IM_COL32(0x2E, 0x32, 0x38, 255), a), px(5), px(1));
    const float x0 = ba.x + px(12), x1 = bb.x - px(12), ty = bb.y - px(9), ly = ba.y + px(9);
    const double kLeft = std::log(20.0), kSpan = std::log(20.0) + std::log(100.0);
    auto xAt = [&](double factor) { return x0 + (x1 - x0) * static_cast<float>((std::log(factor) + kLeft) / kSpan); };
    const float one = xAt(1.0), at = xAt(Engine::stretchFactor(stretch));
    dl->AddLine(ImVec2(x0, ty), ImVec2(x1, ty), alpha(IM_COL32(0x4A, 0x4F, 0x57, 255), a), px(2));
    dl->AddLine(ImVec2(one, ty - px(4)), ImVec2(one, ty + px(4)), alpha(T::kDim, a), px(1.5f));
    dl->AddLine(ImVec2(std::min(one, at), ty), ImVec2(std::max(one, at), ty), alpha(color, a), px(3));
    dl->AddCircleFilled(ImVec2(at, ty), px(4.5f), alpha(color, a));
    // The value above the marker; the fixed labels where it leaves room.
    const std::string value = stretchText(stretch);
    const float vw = textWidth(gBold, px(10), value);
    const float vx = std::clamp(at, x0 + vw * 0.5f, x1 - vw * 0.5f);
    auto fixed = [&](float x, const char* label, H align) {
        const float w = textWidth(gMedium, px(10), label);
        const float l = align == H::Left ? x : align == H::Right ? x - w : x - w * 0.5f;
        if (l + w < vx - vw * 0.5f - px(4) || l > vx + vw * 0.5f + px(4))
            text(dl, gMedium, px(10), x, ly, alpha(T::kDim, a), label, align, V::Middle);
    };
    fixed(x0 - px(6), "-20x", H::Left);
    if (stretch != 0)
        fixed(one, "1x", H::Center);
    fixed(x1 + px(6), "+100x", H::Right);
    text(dl, gBold, px(10), vx, ly, alpha(T::kText, a), value, H::Center, V::Middle);
}

std::optional<std::string> PerformanceView::draw(const Mapping& normalMapping, const LiveState& live,
                                                 const std::optional<Key>& key) {
    // While Shift is on, the pads, D-pad and touchpad pads show their Shift layer.
    Mapping shifted;
    if (live.stretchHeld) {
        shifted = normalMapping;
        auto overlay = [](TriggerBinding& shown, const TriggerBinding& layer) {
            if (shown.type != ActionType::Shift && layer.isSet() && layer.type != ActionType::Shift)
                shown = layer;
        };
        for (std::size_t i = 0; i < shifted.buttons.size(); ++i)
            overlay(shifted.buttons[i], normalMapping.shift.buttons[i]);
        for (std::size_t i = 0; i < shifted.dpad.size(); ++i)
            overlay(shifted.dpad[i], normalMapping.shift.dpad[i]);
        for (std::size_t f = 0; f < shifted.fingers.size(); ++f)
            for (std::size_t z = 0; z < shifted.fingers[f].zones.size(); ++z)
                overlay(shifted.fingers[f].zones[z], normalMapping.shift.zones[f][z]);
    }
    const Mapping& mapping = live.stretchHeld ? shifted : normalMapping;
    gMedium = fonts_.medium ? fonts_.medium : ImGui::GetFont();
    gBold = fonts_.bold ? fonts_.bold : gMedium;
    gCondensed = fonts_.condensed ? fonts_.condensed : gBold;
    accent_ = channelColor(live.channel);
    time_ = ImGui::GetTime();
    dt_ = ImGui::GetIO().DeltaTime;
    flats_ = key && prefersFlats(*key);
    clicked_.reset();
    stretch_.reset();
    key_ = key;
    // Edit mode: gather the items the cursor goes to; it clicks the one it is on.
    focusItems_.clear();
    focusTargets_.clear();
    std::vector<FocusEntry> gathered;
    if (editMode_) {
        gFocusItems = &gathered;
        gFocusId = &focus_;
        gFocusClick = std::exchange(focusClick_, false);
    }
    beatsPerBar_ = std::max(live.beatsPerBar, 1);
    trackFrozenPositions(live);
    // A stretch that changed, from the wheel or the controller, shows its gauge.
    for (int track = 0; track < Engine::kNoteTrack; ++track) {
        const auto t = static_cast<std::size_t>(track);
        const LoopStatus& ls = live.loops[static_cast<std::size_t>(Engine::sourceOfTrack(track))].lanes[static_cast<std::size_t>(Engine::axisOfTrack(track))].status;
        if (ls.stretch != lastStretch_[t] && live.channel == lastStretchChannel_)
            stretchShown_[t] = time_;
        lastStretch_[t] = ls.stretch;
        if (ls.amplitude != lastAmplitude_[t] && live.channel == lastStretchChannel_)
            amplitudeShown_[t] = time_;
        lastAmplitude_[t] = ls.amplitude;
        if (ls.offset != lastOffset_[t] && live.channel == lastStretchChannel_)
            offsetShown_[t] = time_;
        lastOffset_[t] = ls.offset;
    }
    lastStretchChannel_ = live.channel;

    // Flash the buttons pressed since the last frame.
    const std::uint32_t pressed = live.buttons & ~previousButtons_;
    for (int b = 0; b < 32; ++b)
        if ((pressed >> b) & 1u)
            lastPress_[static_cast<std::size_t>(b)] = time_;
    previousButtons_ = live.buttons;

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float gap = px(8);
    const float stripH = px(100);  // the pads and what they play, no names under them
    const float topH = avail.y - stripH - gap;
    gScreenRef = topH;
    const float colW = (avail.x - 4 * gap) / 5.0f;

    // The note editor's panel: in the modules' place, the buttons below (GuiApp draws it there).
    if (notesPanel_) {
        panelA_ = origin;
        panelB_ = ImVec2(origin.x + avail.x, origin.y + topH);
        drawButtons(mapping, live, origin.x, origin.y + topH + gap, avail.x, stripH);
        ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + avail.y));
        ImGui::Dummy(ImVec2(0, 0));
        if (editMode_) {
            gFocusItems = nullptr;
            gFocusId = nullptr;
            gFocusClick = false;
            for (const FocusEntry& e : gathered)
                focusItems_.push_back({e.id, e.a, e.b});
        }
        return clicked_;
    }
    // The modules, all as tall; below them the piano roll (under the sticks
    // and triggers), the scale and the channel.
    // (The rail above takes 10 points more, the pads below 14 less: the modules
    // get the difference, the row below keeps its height.)
    const float lowH = std::clamp((topH + px(10) - px(14)) * 0.23f, px(120), px(150));
    const float moduleH = topH - lowH - gap;
    const float lowY = origin.y + moduleH + gap;
    float x = origin.x;
    // A module the controller has nothing for is off: dimmed under its title, its settings kept.
    auto off = [&](float mx, bool absent) {
        if (absent)
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(mx + px(1), origin.y + px(37)), ImVec2(mx + colW - px(1), origin.y + moduleH - px(1)),
                                                      gLook ? IM_COL32(0, 0, 0, 205) : IM_COL32(0x2E, 0x31, 0x36, 225), px(6));
    };
    drawStick(0, mapping, live, x, origin.y, colW, moduleH);
    off(x, live.connected && !live.has(Axis::LeftX) && !live.has(Axis::LeftY));
    x += colW + gap;
    drawStick(1, mapping, live, x, origin.y, colW, moduleH);
    off(x, live.connected && !live.has(Axis::RightX) && !live.has(Axis::RightY));
    x += colW + gap;
    drawTriggers(mapping, live, x, origin.y, colW, moduleH);
    off(x, live.connected && !live.has(Axis::LeftTrigger) && !live.has(Axis::RightTrigger));
    drawPianoRoll(mapping, live, origin.x, lowY, colW * 3 + gap * 2, lowH);
    x += colW + gap;
    drawDpad(mapping, live, x, origin.y, colW, moduleH);
    drawScale(key, x, lowY, colW, lowH);
    x += colW + gap;
    // The tilt, with motion sensors: in place of a touchpad the controller has
    // not, else beside it, under a tab.
    const bool touchpad = !live.connected || live.hasTouchpad || live.touchpadExpected;
    const bool tilt = live.connected && live.hasMotion;
    tabbed_ = tilt && touchpad;
    if (tilt && (!touchpad || tiltTab_)) {
        drawTilt(mapping, live, x, origin.y, colW, moduleH);
    } else {
        drawTouchpad(mapping, live, x, origin.y, colW, moduleH);
        off(x, live.connected && !live.hasTouchpad && !live.touchpadExpected);  // a DualSense's may only lack the access
    }
    drawChannel(live, x, lowY, colW, lowH);
    drawButtons(mapping, live, origin.x, origin.y + topH + gap, avail.x, stripH);

    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + avail.y));
    ImGui::Dummy(ImVec2(0, 0));
    if (editMode_) {
        gFocusItems = nullptr;
        gFocusId = nullptr;
        gFocusClick = false;
        for (const FocusEntry& e : gathered)
            focusItems_.push_back({e.id, e.a, e.b});
        const bool known = std::any_of(focusItems_.begin(), focusItems_.end(), [&](const FocusItem& i) { return i.id == focus_; });
        if (!known && !focusItems_.empty())  // a cursor to start with: the top-left item
            focus_ = std::min_element(focusItems_.begin(), focusItems_.end(), [](const FocusItem& l, const FocusItem& r) {
                         return l.a.y + l.a.x * 0.2f < r.a.y + r.a.x * 0.2f;
                     })->id;
    } else {
        focusTargets_.clear();
    }
    return clicked_;
}

void PerformanceView::syncSounding(const std::array<std::bitset<128>, midipad::kChannelCount>& sounding, double time) {
    for (RollNote& n : rollNotes_)
        if (n.sounding && !sounding[static_cast<std::size_t>(n.channel % midipad::kChannelCount)].test(n.note) && time - n.start > 0.25) {
            n.sounding = false;
            n.end = time;
        }
}

void PerformanceView::addNote(int channel, int note, int velocity, bool fromLoop, double time) {
    if (velocity > 0) {
        rollNotes_.push_back({time, time, static_cast<std::uint8_t>(channel), static_cast<std::uint8_t>(note),
                              static_cast<std::uint8_t>(velocity), fromLoop, true});
    } else {
        for (auto it = rollNotes_.rbegin(); it != rollNotes_.rend(); ++it) {  // the one it releases: a loop's, or a hand's
            if (it->sounding && it->channel == channel && it->note == note && it->fromLoop == fromLoop) {
                it->end = time;
                it->sounding = false;
                break;
            }
        }
    }
    // Keep what the roll can still show.
    while (rollNotes_.size() > 1024 || (!rollNotes_.empty() && !rollNotes_.front().sounding && rollNotes_.front().end < time - 8.0))
        rollNotes_.pop_front();
}

// The notes and chords sent on the active channel. Without a note loop, the
// last seconds scroll to a "now" line at the right edge. With one, the roll
// is the loop itself, still, a playhead sweeping it: its notes light up as it
// crosses them, and a note added in overdub sits where it lands.
void PerformanceView::drawPianoRoll(const Mapping& m, const LiveState& live, float x, float y, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    constexpr auto kNotes = static_cast<std::size_t>(LoopSource::Notes);
    const LoopStatus& st = live.loops[kNotes].status;
    const LoopBinding& lb = m.loops[kNotes];
    const bool recording = st.state == LoopStatus::State::Recording;
    const bool clip = st.state == LoopStatus::State::Playing && st.length > 1;
    const ImU32 kViolet = T::kViolet;
    const ImU32 kMauve = IM_COL32(0xC4, 0x7C, 0xFF, 255);  // selected notes, in the editor
    const ImU32 kLive = IM_COL32(0xEB, 0xEE, 0xF2, 255);
    // No title bar: the roll fills its block, its state shows top right.
    if (gLook) {
        frame(dl, ImVec2(x, y), ImVec2(x + w, y + h), 0, kNeon);
    } else {
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), T::kPanel, px(8));
        dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), T::kBorder, px(8), px(1));
    }

    char seconds[16];
    std::snprintf(seconds, sizeof seconds, "%.1f s", static_cast<double>(st.length) / Engine::kLoopRateHz);
    std::string status;
    ImU32 statusColor = T::kDim;
    if (recording) {
        status = std::string("REC  ") + seconds;
        statusColor = T::kRed;
    } else if (st.waiting) {
        status = "REC";
        statusColor = T::kRed;
    } else if (const auto rc = static_cast<std::size_t>(std::clamp(live.channel, 0, kChannelCount - 1));
               live.recordClip[rc] != live.currentClip[rc] && !editing_ &&
               live.clips[rc * Engine::kClipSlots + static_cast<std::size_t>(std::clamp<int>(live.recordClip[rc], 0, Engine::kClipSlots - 1))].sources == 0) {  // the next take goes into a new clip
        status = "NEW  CLIP " + std::to_string(live.recordClip[rc] + 1);
        statusColor = T::kRed;
    } else if (clip) {
        status = std::string(st.overdub ? "OVERDUB  " : "LOOP  ") +
                 (lb.playback == LoopPlayback::Forward ? "FWD" : lb.playback == LoopPlayback::Reverse ? "REV" : "B&F") +
                 "  \xC2\xB7  " + (st.beats > 0 ? beatsText(st.beats, beatsPerBar_) : std::string(seconds));
        statusColor = st.overdub ? T::kOrange : kViolet;
    }

    // Geometry: keyboard, then the roll.
    const float ax0 = x + px(12), ay0 = y + px(10), ax1 = x + w - px(12), ay1 = y + h - px(10);
    if (ay1 - ay0 < px(30))
        return;
    const float keyW = px(20), gx0 = ax0 + keyW + px(16);
    constexpr double kWindow = 6.0;  // seconds shown while scrolling
    const float pxPerSec = (ax1 - gx0) / static_cast<float>(kWindow);
    auto xAtTime = [&](double t) { return ax1 + static_cast<float>(t - time_) * pxPerSec; };  // scrolling
    // The loop's end dragged in the editor: its new length so far, whole beats
    // for a synced loop. Longer, the roll shows it all, the loop narrowing.
    // (The main view draws its roll too, every frame: it leaves the editor's drag alone.)
    if (editing_ && !clip)
        lengthDrag_.reset();
    int newLength = st.length;
    double newBeats = st.beats;
    if (lengthDrag_ && editing_) {
        LengthDrag& d = *lengthDrag_;
        const double perPx = static_cast<double>(d.length) / std::max((ax1 - gx0) * viewZoom_, 1.0f);
        double wanted = d.length + (ImGui::GetIO().MousePos.x - d.grabX) * perPx;
        if (d.beats > 0) {
            const double perBeat = d.length / d.beats;
            newBeats = std::clamp(std::round(wanted / perBeat), 1.0, std::max(1.0, std::floor(Engine::kMaxLoopSamples / perBeat)));
            wanted = newBeats * perBeat;
        }
        d.newLength = newLength = std::clamp(static_cast<int>(std::lround(wanted)), Engine::kLoopRateHz / 10, Engine::kMaxLoopSamples);
        std::snprintf(seconds, sizeof seconds, "%.1f s", static_cast<double>(newLength) / Engine::kLoopRateHz);
        status = std::string("LOOP  ") + (lb.playback == LoopPlayback::Forward ? "FWD" : lb.playback == LoopPlayback::Reverse ? "REV" : "B&F") +
                 "  \xC2\xB7  " + (newBeats > 0 ? beatsText(newBeats, beatsPerBar_) : std::string(seconds));
    }
    const float shownLength = static_cast<float>(std::max(newLength, st.length));
    // The editor's view: zoomed `viewZoom_` times, from `viewStart_` (a fraction of the loop).
    if (!editing_ || !clip) {
        if (editing_) {
            viewZoom_ = 1;
            viewStart_ = 0;
        }
    }
    const float zoom = editing_ ? viewZoom_ : 1.0f, viewFrom = editing_ ? viewStart_ : 0.0f;
    auto xAtSample = [&](float sample) { return gx0 + (ax1 - gx0) * (sample / shownLength - viewFrom) * zoom; };  // clip
    auto sampleAtX = [&](float sx) { return ((sx - gx0) / std::max(ax1 - gx0, 1.0f) / zoom + viewFrom) * shownLength; };
    if (editing_) {
        rollGx0_ = gx0;
        rollAx1_ = ax1;
        editorClip_ = clip;
        rollShown_ = shownLength;
        rollFrom_ = viewFrom;
        rollZoom_ = zoom;
    }

    // The range: the notes in view, two octaves at least, eased.
    int lo = 127, hi = 0;
    for (const RollNote& n : rollNotes_)
        if (n.channel == live.channel && (n.sounding || n.end > time_ - kWindow)) {
            lo = std::min<int>(lo, n.note);
            hi = std::max<int>(hi, n.note);
        }
    if (clip || recording)
        for (int i = 0; i < live.noteLoopCount; ++i) {
            lo = std::min<int>(lo, live.noteLoop[static_cast<std::size_t>(i)].note);
            hi = std::max<int>(hi, live.noteLoop[static_cast<std::size_t>(i)].note);
        }
    if (lo > hi) {
        lo = 48;
        hi = 72;
    }
    if (hi - lo < 24) {
        const int c = (lo + hi) / 2;
        lo = c - 12;
        hi = c + 12;
    }
    const float low = smooth(62, static_cast<float>(lo - 1), 6.0f), high = smooth(63, static_cast<float>(hi + 1), 6.0f);
    const float rowH = (ay1 - ay0) / std::max(high - low, 1.0f);
    auto yOf = [&](int note) { return ay1 - (static_cast<float>(note) - low) * rowH; };  // bottom of its row

    dl->PushClipRect(ImVec2(ax0, ay0), ImVec2(ax1, ay1), true);
    dl->AddRectFilled(ImVec2(gx0 - px(2), ay0), ImVec2(ax1, ay1), kGraph, px(3));
    for (int n = static_cast<int>(std::floor(low)); n <= static_cast<int>(std::ceil(high)); ++n) {
        const float yb = yOf(n), yt = yb - rowH;
        const bool black = n % 12 == 1 || n % 12 == 3 || n % 12 == 6 || n % 12 == 8 || n % 12 == 10;
        dl->AddRectFilled(ImVec2(ax0, yt), ImVec2(ax0 + keyW, yb - 0.5f), black ? IM_COL32(0x2A, 0x2C, 0x30, 255) : IM_COL32(0xCD, 0xD0, 0xD6, 255));
        if (black)
            dl->AddRectFilled(ImVec2(gx0, yt), ImVec2(ax1, yb), IM_COL32(0, 0, 0, 40));
        if (editing_ && !scaleMoves_ && rowH >= px(7))  // chromatic: each row named
            text(dl, gMedium, std::min(px(8), rowH * 0.9f), ax0 + keyW - px(2), yb - rowH * 0.5f, black ? T::kLabel : IM_COL32(0x30, 0x33, 0x38, 255),
                 noteName(n, false), H::Right, V::Middle);
        if (editing_ && scaleMoves_ && key_) {  // where notes may go: the scale's rows, its roots tinted
            if (!inKey(*key_, n))
                dl->AddRectFilled(ImVec2(gx0, yt), ImVec2(ax1, yb), IM_COL32(0, 0, 0, 95));
            else if (((n - key_->root) % 12 + 12) % 12 == 0)
                dl->AddRectFilled(ImVec2(gx0, yt), ImVec2(ax1, yb), IM_COL32(120, 170, 255, 22));
        }
        if (n % 12 == 0) {
            dl->AddLine(ImVec2(gx0, yb), ImVec2(ax1, yb), IM_COL32(255, 255, 255, 30));
            text(dl, gBold, px(9.5f), ax0 + keyW + px(2), yb - rowH * 0.5f, T::kDim, "C" + std::to_string(n / 12 - 1), H::Left, V::Middle);
        }
    }

    bool any = false;
    int noteHovered = -1;  // the loop note under the mouse
    bool noteEndHovered = false;  // on the end of a selected note: its length
    if (clip) {
        // Synced: the beats and bars of the loop. Free: half-second lines. From the loop's start, which is marked.
        dl->PushClipRect(ImVec2(gx0 - px(2), ay0), ImVec2(ax1, ay1), true);  // zoomed, nothing over the keyboard
        if (st.beats > 0) {
            beatGrid(dl, gMedium, xAtSample(0), xAtSample(shownLength), ay0, ay1, newLength > st.length ? newBeats : st.beats, beatsPerBar_);

        } else {
            const float halfSecond = static_cast<float>(Engine::kLoopRateHz) * 0.5f;
            for (float s2 = halfSecond; s2 < shownLength; s2 += halfSecond)
                dl->AddLine(ImVec2(xAtSample(s2), ay0), ImVec2(xAtSample(s2), ay1), IM_COL32(255, 255, 255, 18));
            // Free: the seconds along the top, as the bars of a synced loop.
            const float perSecond = xAtSample(static_cast<float>(Engine::kLoopRateHz)) - xAtSample(0);
            const int every = perSecond > px(30) ? 1 : perSecond > px(12) ? 2 : 5;
            dl->AddRectFilled(ImVec2(gx0, ay0), ImVec2(ax1, ay0 + px(13)), IM_COL32(0, 0, 0, 70));
            for (int sec = every; static_cast<float>(sec * Engine::kLoopRateHz) < shownLength; sec += every)
                text(dl, gMedium, px(10), xAtSample(static_cast<float>(sec * Engine::kLoopRateHz)) + px(3), ay0 + px(6.5f), T::kLabel,
                     std::to_string(sec) + " s", H::Left, V::Middle);
        }
        if (const double gstep = editorStep(st); editing_ && gstep > 0 && xAtSample(static_cast<float>(gstep)) - xAtSample(0) >= px(6))
            for (int k = 1; k * gstep < shownLength; ++k)  // the editor's grid between the beats (or half seconds)
                dl->AddLine(ImVec2(xAtSample(static_cast<float>(k * gstep)), ay0 + px(13)), ImVec2(xAtSample(static_cast<float>(k * gstep)), ay1),
                            IM_COL32(255, 255, 255, 10));
        dl->AddLine(ImVec2(xAtSample(0), ay0), ImVec2(xAtSample(0), ay1), IM_COL32(255, 255, 255, 90), px(1.2f));
        text(dl, gMedium, px(9.5f), xAtSample(0) + px(3), ay1 - px(6), T::kDim, "start", H::Left, V::Middle);
        // Beneath the loop, what is played live scrolls by as without a loop, from
        // "now" at the right edge: faint cyan, so the loop stays in front.
        bool liveShown = false;
        for (const RollNote& n : rollNotes_) {
            if (n.channel != live.channel || n.fromLoop)
                continue;
            const double end = n.sounding ? time_ : n.end;
            if (end < time_ - kWindow)
                continue;
            liveShown = true;
            const float yb = yOf(n.note);
            const float a = 0.14f + 0.08f * static_cast<float>(n.velocity) / 127.0f;
            dl->AddRectFilled(ImVec2(std::max(xAtTime(n.start), gx0), yb - rowH + 0.5f),
                              ImVec2(noteBarEnd(xAtTime(n.start), xAtTime(end), !n.sounding), yb - 0.5f), alpha(T::kCyan, a), px(1));
        }
        if (liveShown)
            dl->AddLine(ImVec2(ax1 - px(1), ay0), ImVec2(ax1 - px(1), ay1), alpha(T::kCyan, 0.3f), px(1.2f));
        // Notes being moved: where they go so far, the group as a block inside
        // the loop and the MIDI range, its first note on the quantize grid.
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const float sampleAt = sampleAtX(mouse.x);
        const bool byDegrees = scaleMoves_ && key_.has_value();
        if (drag_ && editing_ && drag_->resize) {
            // Lengths: every selected note alike, the grabbed end onto the
            // quantize grid; each keeps a sample, and ends inside the loop.
            double moved = static_cast<double>(sampleAt - drag_->grabSample);
            if (const double step = editorStep(st); step > 0)
                moved = std::max(step, std::round((drag_->grabEnd + moved) / step) * step) - drag_->grabEnd;
            int shortest = -(1 << 30), longest = 1 << 30;
            for (const NoteInterval& n : drag_->notes) {
                shortest = std::max(shortest, 1 - std::max(static_cast<int>(n.end - n.start), 1));
                longest = std::min(longest, st.length - 1 - static_cast<int>(n.end));
            }
            drag_->samples = std::clamp(static_cast<int>(std::lround(moved)), shortest, std::max(longest, shortest));
        } else if (drag_ && editing_) {
            int first = st.length, last = 0, lowest = 127, highest = 0;
            for (const NoteInterval& n : drag_->notes) {
                first = std::min(first, static_cast<int>(n.start));
                last = std::max(last, std::max(static_cast<int>(n.end), static_cast<int>(n.start) + 1));
                lowest = std::min<int>(lowest, n.note);
                highest = std::max<int>(highest, n.note);
            }
            double moved = static_cast<double>(sampleAt - drag_->grabSample);
            if (const double step = editorStep(st); step > 0)
                moved = std::round((first + moved) / step) * step - first;
            drag_->samples = std::clamp(static_cast<int>(std::lround(moved)), -first, std::max(st.length - 1 - last, -first));
            const int rows = static_cast<int>(std::lround((drag_->grabY - mouse.y) / rowH));
            drag_->semitones = byDegrees ? rows : std::clamp(rows, -lowest, 127 - highest);  // degrees, or semitones
        }
        auto movedNote = [&](int note) {
            return byDegrees ? Engine::transposedIn(key_, note, drag_->semitones) : std::clamp(note + drag_->semitones, 0, 127);
        };
        // The loop's notes: white, as opaque as they are loud; a halo while
        // the playhead crosses them; orange while being added in overdub (from
        // their start to the playhead). In the editor, selected notes are
        // mauve, as opaque as they are loud, outlined in cyan, and the halo is
        // white; notes being moved are faint.
        const auto pos = static_cast<float>(st.position);
        int hovered = -1;
        auto moving = [&](const NoteInterval& n) {
            if (!drag_ || !editing_)
                return false;
            for (const NoteInterval& other : drag_->notes)
                if (other.start == n.start && other.note == n.note)
                    return true;
            return false;
        };
        for (int i = 0; i < live.noteLoopCount; ++i) {
            const NoteInterval& n = live.noteLoop[static_cast<std::size_t>(i)];
            const float yb = yOf(n.note);
            if (n.open && st.overdub) {
                const float xa = xAtSample(static_cast<float>(n.start));
                const float xb = pos >= static_cast<float>(n.start) ? xAtSample(pos) : ax1;  // wraps past the end
                dl->AddRectFilled(ImVec2(xa, yb - rowH + 0.5f), ImVec2(std::max(xb, xa + px(2)), yb - 0.5f), T::kOrange, px(1));
                continue;
            }
            const bool dragged = moving(n) && !drag_->resize;
            const bool lit = pos >= static_cast<float>(n.start) && pos < static_cast<float>(n.end);
            const ImVec2 na(xAtSample(static_cast<float>(n.start)), yb - rowH + 0.5f);
            const ImVec2 nb(std::max(xAtSample(static_cast<float>(n.end)), na.x + px(2)), yb - 0.5f);
            if (mouse.x >= na.x - px(2) && mouse.x <= std::max(nb.x, na.x + px(4)) + px(2) && mouse.y >= na.y - 1 && mouse.y <= nb.y + 1)
                hovered = i;
            const bool chosen = editing_ && selected(n);
            if (chosen && hovered == i && mouse.x >= std::max(nb.x, na.x + px(4)) - px(6))
                noteEndHovered = true;
            if (lit && !dragged)
                dl->AddRectFilled(ImVec2(na.x - px(2), na.y - px(2)), ImVec2(nb.x + px(2), nb.y + px(2)),
                                  editing_ ? IM_COL32(255, 255, 255, 70) : alpha(kViolet, 0.6f), px(3));
            const bool cut = n.start >= newLength;  // past the loop's new end: it goes
            const ImU32 fill = alpha(cut ? IM_COL32(0xFF, 0x5C, 0x5C, 255) : chosen ? kMauve : IM_COL32_WHITE,
                                     (cut ? 0.75f : 0.1f) + (cut ? 0.25f : 0.9f) * static_cast<float>(n.velocity) / 127.0f);
            dl->AddRectFilled(na, ImVec2(noteBarEnd(na.x, nb.x, true), nb.y), dragged ? alpha(IM_COL32_WHITE, 0.12f) : fill, px(1));
            if (n.chance < 100 && !dragged)  // played by chance: dashed
                for (float gx = na.x + px(4); gx < noteBarEnd(na.x, nb.x, true) - px(1); gx += px(6))
                    dl->AddRectFilled(ImVec2(gx, na.y), ImVec2(std::min(gx + px(2), nb.x), nb.y), IM_COL32(0x16, 0x18, 0x1B, 230));
            if (!dragged && chosen)
                dl->AddRect(ImVec2(na.x - 1, na.y - 1), ImVec2(nb.x + 1, nb.y + 1), T::kCyan, px(1), px(1.5f));
            if (editing_ && !dragged && laneHot_ && laneHot_->start == n.start && laneHot_->note == n.note)  // its stem under the mouse, in the lane
                dl->AddRect(ImVec2(na.x - px(2), na.y - px(2)), ImVec2(nb.x + px(2), nb.y + px(2)), IM_COL32_WHITE, px(2), px(2));
        }
        if (drag_ && editing_ && drag_->resize) {  // their new ends
            for (const NoteInterval& n : drag_->notes) {
                const float yb = yOf(n.note);
                const int end = static_cast<int>(n.end) + drag_->samples;
                const ImVec2 na(xAtSample(static_cast<float>(n.start)), yb - rowH + 0.5f);
                const float oldX = xAtSample(static_cast<float>(n.end)), newX = std::max(xAtSample(static_cast<float>(end)), na.x + px(2));
                if (newX > oldX)
                    dl->AddRectFilled(ImVec2(oldX, na.y), ImVec2(newX, yb - 0.5f), alpha(T::kCyan, 0.55f), px(1));
                else
                    dl->AddRectFilled(ImVec2(newX, na.y), ImVec2(oldX, yb - 0.5f), IM_COL32(0, 0, 0, 150), px(1));
                dl->AddRect(ImVec2(na.x - 1, na.y - 1), ImVec2(newX + 1, yb + 0.5f), T::kCyan, px(1), px(1.5f));
                dl->AddRectFilled(ImVec2(newX - px(3), na.y - px(1)), ImVec2(newX + px(1), yb + px(0.5f)), IM_COL32_WHITE, px(1));
            }
                } else if (drag_ && editing_) {  // where they go
            for (const NoteInterval& n : drag_->notes) {
                const float yb = yOf(movedNote(n.note));
                const int start = n.start + drag_->samples, end = std::max(static_cast<int>(n.end), static_cast<int>(n.start) + 1) + drag_->samples;
                const ImVec2 na(xAtSample(static_cast<float>(start)), yb - rowH + 0.5f);
                const ImVec2 nb(std::max(xAtSample(static_cast<float>(end)), na.x + px(2)), yb - 0.5f);
                dl->AddRectFilled(na, nb, alpha(T::kCyan, 0.85f), px(1));
                dl->AddRect(ImVec2(na.x - 1, na.y - 1), ImVec2(nb.x + 1, nb.y + 1), IM_COL32_WHITE, px(1), px(1));
            }
        } else if (editing_ && hovered >= 0 && ImGui::IsWindowHovered()) {
            const NoteInterval& n = live.noteLoop[static_cast<std::size_t>(hovered)];
            const float yb = yOf(n.note);
            dl->AddRect(ImVec2(xAtSample(static_cast<float>(n.start)) - 2, yb - rowH - 1.5f),
                        ImVec2(std::max(xAtSample(static_cast<float>(n.end)), xAtSample(static_cast<float>(n.start)) + px(2)) + 2, yb + 1.5f),
                        IM_COL32(255, 255, 255, 200), px(1), px(1));
        }
        if (bandFrom_ && editing_) {  // the selection rectangle
            const ImVec2 ra(std::min(bandFrom_->x, mouse.x), std::min(bandFrom_->y, mouse.y));
            const ImVec2 rb(std::max(bandFrom_->x, mouse.x), std::max(bandFrom_->y, mouse.y));
            dl->AddRectFilled(ra, rb, IM_COL32(255, 255, 255, 25));
            dl->AddRect(ra, rb, IM_COL32(255, 255, 255, 160), 0.0f, px(1));
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                for (int i = 0; i < live.noteLoopCount; ++i) {
                    const NoteInterval& n = live.noteLoop[static_cast<std::size_t>(i)];
                    const float yb = yOf(n.note);
                    const float xa = xAtSample(static_cast<float>(n.start));
                    const float xb = std::max(xAtSample(static_cast<float>(n.end)), xa + px(2));
                    if (xb >= ra.x && xa <= rb.x && yb >= ra.y && yb - rowH <= rb.y && !selected(n))
                        selection_.push_back({n.start, n.note});
                }
                bandFrom_.reset();
            }
        }
        if (editing_) {
            // The loop's end: what goes (dimmed, hatched) or the silence added,
            // and the handle, at the right edge at rest.
            const float endX = xAtSample(static_cast<float>(newLength)), oldX = xAtSample(static_cast<float>(st.length));
            if (newLength < st.length) {
                const float cutTo = std::min(oldX, ax1);
                dl->AddRectFilled(ImVec2(endX, ay0), ImVec2(cutTo, ay1), IM_COL32(10, 10, 12, 130));
                dl->PushClipRect(ImVec2(endX, ay0), ImVec2(cutTo, ay1), true);
                for (float hx = endX - (ay1 - ay0); hx < cutTo; hx += px(10))
                    dl->AddLine(ImVec2(hx, ay1), ImVec2(hx + (ay1 - ay0), ay0), IM_COL32(255, 255, 255, 16), px(1));
                dl->PopClipRect();
                dl->AddLine(ImVec2(oldX - px(1), ay0), ImVec2(oldX - px(1), ay1), alpha(kViolet, 0.3f), px(1));
            } else if (newLength > st.length) {
                dl->AddRectFilled(ImVec2(oldX, ay0), ImVec2(ax1, ay1), alpha(kViolet, 0.1f));
                dl->AddLine(ImVec2(oldX, ay0), ImVec2(oldX, ay1), alpha(kViolet, 0.35f), px(1));
                if (ax1 - oldX > px(80))
                    text(dl, gMedium, px(10), (oldX + ax1) * 0.5f, ay1 - px(10), alpha(kViolet, 0.7f), "silence added", H::Center, V::Middle);
            }
            const ImVec2 at = ImGui::GetIO().MousePos;
            const float restX = std::min(xAtSample(shownLength), ax1);  // the end, at the right edge unzoomed
            const bool endShown = xAtSample(shownLength) <= ax1 + px(1);
            lengthHovered_ = endShown && !drag_ && !bandFrom_ && ImGui::IsWindowHovered() && at.x >= restX - px(8) &&
                             at.x <= restX + px(3) && at.y >= ay0 && at.y <= ay1;
            const bool active = lengthDrag_ || lengthHovered_;
            const float hx = (newLength < st.length ? endX : restX) - px(1);
            if (endShown || lengthDrag_) {
                if (active)
                    dl->AddLine(ImVec2(hx, ay0), ImVec2(hx, ay1), alpha(kViolet, 0.25f), px(6));
                dl->AddLine(ImVec2(hx, ay0), ImVec2(hx, ay1), alpha(kViolet, active ? 1.0f : 0.65f), px(2));
                const float gy = (ay0 + ay1) * 0.5f;
                // Its grip, inside the roll.
                dl->AddRectFilled(ImVec2(hx - px(6), gy - px(14)), ImVec2(hx + px(1), gy + px(14)), alpha(kViolet, active ? 1.0f : 0.8f), px(3));
                for (int k = -1; k <= 1; ++k)
                    dl->AddLine(ImVec2(hx - px(4), gy + static_cast<float>(k) * px(5)), ImVec2(hx - px(1.5f), gy + static_cast<float>(k) * px(5)),
                                IM_COL32(0x28, 0x1E, 0x3C, 255), px(1));
            }
        }
        dl->PopClipRect();
        noteHovered = hovered;
        any = true;
    } else {
        // Half-second lines, scrolling with time.
        for (double t = std::floor(time_ * 2.0) / 2.0; xAtTime(t) > gx0; t -= 0.5)
            dl->AddLine(ImVec2(xAtTime(t), ay0), ImVec2(xAtTime(t), ay1), IM_COL32(255, 255, 255, 18));
        // What was played: white, or violet from a loop; brighter when louder.
        for (const RollNote& n : rollNotes_) {
            if (n.channel != live.channel)
                continue;
            const double end = n.sounding ? time_ : n.end;
            if (end < time_ - kWindow)
                continue;
            any = true;
            const float yb = yOf(n.note);
            const float a = 0.55f + 0.45f * static_cast<float>(n.velocity) / 127.0f;
            dl->AddRectFilled(ImVec2(std::max(xAtTime(n.start), gx0), yb - rowH + 0.5f),
                              ImVec2(noteBarEnd(xAtTime(n.start), xAtTime(end), !n.sounding), yb - 0.5f), alpha(n.fromLoop ? kViolet : kLive, a), px(1));
        }
    }
    dl->PopClipRect();

    // The playhead (clip) or "now" (scrolling, at the right edge).
    if (clip) {
        const float hx = xAtSample(static_cast<float>(st.position));
        const ImU32 col = st.overdub ? T::kOrange : IM_COL32(255, 255, 255, 200);
        dl->AddLine(ImVec2(hx, ay0), ImVec2(hx, ay1), col, px(st.overdub ? 2.0f : 1.4f));
        const float s2 = px(4), dir = static_cast<float>(st.direction);  // which way it sweeps
        dl->AddTriangleFilled(ImVec2(hx + dir * s2, ay0 + s2), ImVec2(hx - dir * s2, ay0), ImVec2(hx - dir * s2, ay0 + s2 * 2), col);
    } else if (any || recording) {
        dl->AddLine(ImVec2(ax1 - px(1), ay0), ImVec2(ax1 - px(1), ay1), recording ? alpha(T::kRed, 0.9f) : IM_COL32(255, 255, 255, 120), px(1.5f));
    }
    if (!status.empty()) {
        const float tw = textWidth(gBold, px(10), status);
        const float chipX = ax1 - tw - px(12) - (st.locked && clip ? px(16) : 0.0f) - (editing_ && clip ? px(8) : 0.0f);
        const float chipR = ax1 - px(3) - (editing_ && clip ? px(8) : 0.0f);  // clear of the loop's end handle
        dl->AddRectFilled(ImVec2(chipX, ay0 + px(3)), ImVec2(chipR, ay0 + px(17)), IM_COL32(0x20, 0x22, 0x26, 230), px(4));
        if (lengthDrag_ && editing_)
            dl->AddRect(ImVec2(chipX, ay0 + px(3)), ImVec2(chipR, ay0 + px(17)), kViolet, px(4), px(1));
        text(dl, gBold, px(10), chipR - px(4), ay0 + px(10), lengthDrag_ && editing_ ? kViolet : statusColor, status, H::Right, V::Middle);
        if (st.locked && clip)
            drawLock(dl, chipX + px(5), ay0 + px(10), px(10), kViolet);
        if (clip && std::abs(live.velocityLoop) >= 0.005f) {  // a Velocity axis on the loop: by how much
            char vel[24];
            std::snprintf(vel, sizeof vel, "VEL %+d%%", static_cast<int>(std::lround(live.velocityLoop * 100.0f)));
            drawChip(dl, chipX - px(6), ay0 + px(10), vel, T::kBlue);
        }
    }
    if (st.locked && clip)
        drawLockedBorder(dl, ImVec2(ax0, ay0), ImVec2(ax1, ay1), kViolet, px(3));
    const bool pressed = hoverButton("##pianoroll", ImVec2(ax0, ay0), ImVec2(ax1, ay1));
    const bool hovering = ImGui::IsItemHovered();
    if (!editing_) {  // in the editor, a right-click deletes notes
        const MenuTarget target{MenuTarget::Kind::NoteLoop, 0, 0, static_cast<int>(kNotes), -1, "notes"};
        menuOnRightClick(target, clip, st.locked);
        if (gFocusItems)
            focusTargets_.push_back({"##pianoroll", target});
    }
    if (!clip || live.channel != selectionChannel_) {
        drag_.reset();
        if (editing_ || !clip)
            lengthDrag_.reset();
        if (editing_) {
            viewZoom_ = 1;
            viewStart_ = 0;
        }
        bandFrom_.reset();
        selection_.clear();
        selectionChannel_ = live.channel;
    }
    if (!editing_ || !clip) {  // the view's piano roll: a click opens the editor
        if (pressed && !editing_)
            click("notes");
        if (editing_)
            quantizeAsked_ = false;
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    // Ctrl + wheel zooms around the mouse, from the whole loop to a second (or
    // a beat) across; the wheel alone or a sideways scroll moves along. The
    // window does not scroll.
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    if (hovering && !lengthDrag_ && !drag_ && (io.MouseWheel != 0.0f || io.MouseWheelH != 0.0f)) {
        const float most = std::max(1.0f, st.beats > 0 ? static_cast<float>(st.beats) : static_cast<float>(st.length) / Engine::kLoopRateHz);
        if (io.MouseWheel != 0.0f && io.KeyCtrl) {  // Ctrl + wheel: zoom, as everywhere
            const float f = std::clamp((mouse.x - gx0) / std::max(ax1 - gx0, 1.0f), 0.0f, 1.0f);
            const float under = viewStart_ + f / viewZoom_;  // the place under the mouse stays there
            viewZoom_ = std::clamp(viewZoom_ * std::pow(1.25f, io.MouseWheel), 1.0f, most);
            viewStart_ = under - f / viewZoom_;
        } else if (io.MouseWheel != 0.0f) {  // the wheel alone moves along
            viewStart_ -= io.MouseWheel * 0.1f / viewZoom_;
        }
        viewStart_ -= io.MouseWheelH * 0.1f / viewZoom_;
        viewStart_ = std::clamp(viewStart_, 0.0f, 1.0f - 1.0f / viewZoom_);
    }
    const float sampleAt = sampleAtX(mouse.x);
    const bool byDegrees = scaleMoves_ && key_.has_value();
    // The grid notes are added and quantized on: the editor's grid (sixteenths
    // with none) on a synced loop, eighths of a second on a free one.
    const double gridStep = editorStep(st) > 0 ? editorStep(st)
                            : st.beats > 0 ? static_cast<double>(st.length) / (st.beats * 4)
                                           : static_cast<double>(Engine::kLoopRateHz) / 8.0;
    // The selection keeps only notes still there (once an edit had time to land).
    if (time_ - lastNoteEdit_ > 0.5)
        std::erase_if(selection_, [&](const LoopNoteRef& r) {
            for (int i = 0; i < live.noteLoopCount; ++i)
                if (live.noteLoop[static_cast<std::size_t>(i)].start == r.start && live.noteLoop[static_cast<std::size_t>(i)].note == r.note)
                    return false;
            return true;
        });
    auto noteAt = [&](int i) -> const NoteInterval& { return live.noteLoop[static_cast<std::size_t>(i)]; };
    // The loop's end: dragged, its new length on release; Escape keeps it as it was.
    if (lengthDrag_ || lengthHovered_)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (lengthDrag_) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            lengthDrag_.reset();
            escapeTaken_ = true;
        } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (lengthDrag_->newLength != lengthDrag_->length) {
                NoteEdit edit;
                edit.loopLength = lengthDrag_->newLength;
                noteEdit_ = std::move(edit);
                lastNoteEdit_ = time_;
            }
            lengthDrag_.reset();
        }
        return;
    }
    if (pressed && lengthHovered_) {
        lengthDrag_ = LengthDrag{mouse.x, st.length, st.beats, st.length};
        return;
    }
    if ((hovering && noteEndHovered) || (drag_ && drag_->resize))
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    else if (hovering && noteHovered >= 0)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    if (pressed && noteHovered >= 0 && noteEndHovered && !io.KeyCtrl && !ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        // The end of a selected note: every selected note's length.
        NoteDrag d;
        for (int i = 0; i < live.noteLoopCount; ++i)
            if (selected(noteAt(i)))
                d.notes.push_back(noteAt(i));
        d.grabSample = sampleAt;
        d.grabY = mouse.y;
        d.resize = true;
        d.grabEnd = noteAt(noteHovered).end;
        drag_ = std::move(d);
    } else if (pressed && noteHovered >= 0) {
        const NoteInterval& n = noteAt(noteHovered);
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            // Its chord: the notes of the same press (or, unknown, starting with it).
            drag_.reset();
            selection_.clear();
            for (int i = 0; i < live.noteLoopCount; ++i) {
                const NoteInterval& other = noteAt(i);
                if (n.press != 0 ? other.press == n.press : std::abs(other.start - n.start) <= Engine::kLoopRateHz / 10)
                    selection_.push_back({other.start, other.note});
            }
        } else if (io.KeyCtrl) {
            if (selected(n))
                std::erase_if(selection_, [&](const LoopNoteRef& r) { return r.start == n.start && r.note == n.note; });
            else
                selection_.push_back({n.start, n.note});
        } else {
            if (!selected(n))
                selection_ = {{n.start, n.note}};
            preview_ = std::pair{static_cast<int>(n.note), static_cast<int>(n.velocity)};  // heard as it is picked
            NoteDrag d;
            for (int i = 0; i < live.noteLoopCount; ++i)
                if (selected(noteAt(i)))
                    d.notes.push_back(noteAt(i));
            d.grabSample = sampleAt;
            d.grabY = mouse.y;
            drag_ = std::move(d);
        }
    } else if (pressed && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        // A double-click on an empty place: a note there, on the scale's row nearest, as long as
        // the loop's notes usually are (their median length, on the grid; a step without any),
        // ending at the latest where the next note starts.
        bandFrom_.reset();
        const double step = gridStep;
        std::vector<int> lengths;
        for (int i = 0; i < live.noteLoopCount; ++i)
            if (const int l = noteAt(i).end - noteAt(i).start; l > 0)
                lengths.push_back(l);
        // Without a grid (synced loop, grid "none"): where the mouse is, the median length as it is.
        const bool snaps = editorGrid_ > 0;
        double steps = 1.0;
        if (!lengths.empty()) {
            std::nth_element(lengths.begin(), lengths.begin() + static_cast<std::ptrdiff_t>(lengths.size() / 2), lengths.end());
            steps = snaps ? std::max(1.0, std::round(lengths[lengths.size() / 2] / step)) : lengths[lengths.size() / 2] / step;
        }
        int start = static_cast<int>(std::lround(snaps ? std::floor(std::max(sampleAt, 0.0f) / step) * step : std::max(sampleAt, 0.0f)));
        int note = std::clamp(static_cast<int>(std::floor(low + (ay1 - mouse.y) / rowH)), 0, 127);
        if (byDegrees)
            for (int d = 0; d < 7; ++d) {
                if (note + d <= 127 && inKey(*key_, note + d)) {
                    note += d;
                    break;
                }
                if (note - d >= 0 && inKey(*key_, note - d)) {
                    note -= d;
                    break;
                }
            }
        // Snapped back into a note of its row (a double-click just after it): it starts where that one ends.
        for (int i = 0; i < live.noteLoopCount; ++i)
            if (noteAt(i).note == note && noteAt(i).start < start && noteAt(i).end > start)
                start = snaps ? static_cast<int>(std::lround(std::ceil(noteAt(i).end / step - 1e-6) * step)) : static_cast<int>(noteAt(i).end);
        int nextStart = st.length - 1;  // the next note after it on its row
        for (int i = 0; i < live.noteLoopCount; ++i)
            if (noteAt(i).note == note && noteAt(i).start > start)
                nextStart = std::min(nextStart, static_cast<int>(noteAt(i).start));
        if (start < st.length - 1) {
            NoteInterval n;
            n.start = start;
            n.end = std::max(std::min(static_cast<int>(std::lround(start + step * steps)), nextStart), start + 1);
            n.note = static_cast<std::uint8_t>(note);
            n.velocity = 100;
            NoteEdit edit;
            edit.added = {n};
            noteEdit_ = std::move(edit);
            preview_ = std::pair{static_cast<int>(n.note), static_cast<int>(n.velocity)};  // heard as it is added
            lastNoteEdit_ = time_;
            selection_ = {{n.start, n.note}};
        }
    } else if (pressed) {  // empty space: a selection rectangle (with Ctrl, added to the selection)
        bandFrom_ = mouse;
        if (!io.KeyCtrl)
            selection_.clear();
    }
    auto removeNotes = [&](std::vector<LoopNoteRef> notes) {
        NoteEdit edit;
        edit.remove = true;
        edit.notes = std::move(notes);
        noteEdit_ = std::move(edit);
        lastNoteEdit_ = time_;
    };
    if (hovering && noteHovered >= 0 && !drag_ && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        const NoteInterval& n = noteAt(noteHovered);
        removeNotes(selected(n) ? std::exchange(selection_, {}) : std::vector<LoopNoteRef>{{n.start, n.note}});
    }
    const bool keysFree = !ImGui::IsAnyItemActive() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (!selection_.empty() && !drag_ && keysFree && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
        removeNotes(std::exchange(selection_, {}));
    if (std::exchange(quantizeAsked_, false) || (!drag_ && keysFree && ImGui::IsKeyPressed(ImGuiKey_Q, false))) {
        // The selection (or every note) on the grid, each to its nearest step; the selection follows.
        NoteEdit edit;
        edit.quantizeStep = gridStep;
        if (selection_.empty())
            for (int i = 0; i < live.noteLoopCount; ++i)
                edit.notes.push_back({noteAt(i).start, noteAt(i).note});
        else
            edit.notes = selection_;
        for (LoopNoteRef& r : selection_) {
            r.start = static_cast<std::int32_t>(std::lround(std::round(r.start / gridStep) * gridStep));
            if (r.start >= st.length - 1)
                r.start = 0;
        }
        if (!edit.notes.empty()) {
            noteEdit_ = std::move(edit);
            lastNoteEdit_ = time_;
        }
    }
    if (!selection_.empty() && !drag_ && keysFree && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        selection_.clear();
        escapeTaken_ = true;
    }
    // The keyboard: Ctrl+A selects every note; on the selection, the arrows move it a grid step
    // or a row (a degree on the scale), Shift + left / right shortens or lengthens it a grid step,
    // Ctrl+D duplicates it right after itself.
    if (keysFree && !drag_ && editing_) {
        const ImGuiIO& kio = ImGui::GetIO();
        const bool ctrl = kio.KeyCtrl, shift = kio.KeyShift;
        auto pressedKey = [&](ImGuiKey k) { return ImGui::IsKeyPressed(k, true); };
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) {
            selection_.clear();
            for (int i = 0; i < live.noteLoopCount; ++i)
                selection_.push_back({noteAt(i).start, noteAt(i).note});
        }
        const int stepSamples = std::max(1, static_cast<int>(std::lround(gridStep)));
        if (!selection_.empty() && !ctrl) {
            const int dx = pressedKey(ImGuiKey_RightArrow) ? 1 : pressedKey(ImGuiKey_LeftArrow) ? -1 : 0;
            const int dy = shift ? 0 : pressedKey(ImGuiKey_UpArrow) ? 1 : pressedKey(ImGuiKey_DownArrow) ? -1 : 0;
            if (shift && dx != 0) {  // lengths
                NoteEdit edit;
                edit.notes = selection_;
                edit.samples = dx * stepSamples;
                edit.resize = true;
                noteEdit_ = std::move(edit);
                lastNoteEdit_ = time_;
            } else if (dx != 0 || dy != 0) {  // a step in time, or a row
                NoteEdit edit;
                edit.notes = selection_;
                edit.samples = dx * stepSamples;
                edit.semitones = dy;
                edit.byDegrees = byDegrees;
                for (LoopNoteRef& r : selection_) {
                    r.start += edit.samples;
                    r.note = static_cast<std::uint8_t>(byDegrees ? Engine::transposedIn(key_, r.note, dy) : std::clamp(r.note + dy, 0, 127));
                }
                noteEdit_ = std::move(edit);
                lastNoteEdit_ = time_;
            }
        }
        if (!selection_.empty() && ctrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) {  // a copy right after, on the grid
            int first = st.length, last = 0;
            std::vector<NoteInterval> picked;
            for (int i = 0; i < live.noteLoopCount; ++i)
                if (selected(noteAt(i))) {
                    picked.push_back(noteAt(i));
                    first = std::min(first, static_cast<int>(noteAt(i).start));
                    last = std::max(last, static_cast<int>(noteAt(i).end));
                }
            const int offset = static_cast<int>(std::lround(std::ceil((last - first) / gridStep - 1e-6) * gridStep));
            NoteEdit edit;
            std::vector<LoopNoteRef> copies;
            for (NoteInterval n : picked) {
                n.start += offset;
                n.end += offset;
                if (n.start >= st.length - 1)
                    continue;  // past the loop's end
                n.end = std::min(static_cast<int>(n.end), st.length - 1);
                edit.added.push_back(n);
                copies.push_back({n.start, n.note});
            }
            if (offset > 0 && !edit.added.empty()) {
                noteEdit_ = std::move(edit);
                lastNoteEdit_ = time_;
                selection_ = std::move(copies);
            }
        }
    }
    if (drag_ && drag_->resize && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (drag_->samples != 0) {
            NoteEdit edit;
            for (const NoteInterval& n : drag_->notes)
                edit.notes.push_back({n.start, n.note});
            edit.samples = drag_->samples;
            edit.resize = true;
            noteEdit_ = std::move(edit);
            lastNoteEdit_ = time_;
        }
        drag_.reset();
    }
    if (drag_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (drag_->samples != 0 || drag_->semitones != 0) {
            NoteEdit edit;
            for (const NoteInterval& n : drag_->notes)
                edit.notes.push_back({n.start, n.note});
            edit.samples = drag_->samples;
            edit.semitones = drag_->semitones;
            edit.byDegrees = byDegrees;
            for (LoopNoteRef& r : selection_) {  // the selection moves with them
                r.start += drag_->samples;
                r.note = static_cast<std::uint8_t>(byDegrees ? Engine::transposedIn(key_, r.note, drag_->semitones)
                                                             : std::clamp(r.note + drag_->semitones, 0, 127));
            }
            noteEdit_ = std::move(edit);
            lastNoteEdit_ = time_;
        }
        drag_.reset();
    }
}

// The session screen: a column per channel, a row per clip slot, a stop at
// the bottom of each column; the clips with what they hold and their state.
std::optional<PerformanceView::SessionAction> PerformanceView::drawSession(const LiveState& live, int cursorSlot, int chainCursor, int button) {
    gMedium = fonts_.medium ? fonts_.medium : ImGui::GetFont();
    gBold = fonts_.bold ? fonts_.bold : gMedium;
    gCondensed = fonts_.condensed ? fonts_.condensed : gBold;
    time_ = ImGui::GetTime();
    std::optional<SessionAction> action;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    constexpr int kColumns = 8, kSlots = Engine::kClipSlots;
    const bool rowsNamed = std::any_of(rowNames_.begin(), rowNames_.end(), [](const std::string& n) { return !n.empty(); });
    const float gap = px(6), launchW = rowsNamed ? px(84) : px(28), colW = (width - launchW - gap * (kColumns - 1)) / kColumns;
    const float stripH = px(104);  // the chain, under the grid
    const float headH = px(34), stopH = px(28);
    const float cellH = std::clamp((ImGui::GetContentRegionAvail().y - headH - stopH - px(10) - px(8) - stripH - px(4)) / kSlots, px(44), px(70));
    const float gridH = headH + cellH * kSlots + stopH + px(10);
    auto rowY = [&](int slot) { return origin.y + headH + cellH * static_cast<float>(slot); };
    const bool blink = std::fmod(time_, 0.8) < 0.45;
    if (!ImGui::GetDragDropPayload())
        dragOutAsked_ = false;
    if (live.channel != sessionChannelSeen_) {  // the active channel changed: show its eight
        sessionFirst_ = live.channel / kColumns * kColumns;
        sessionChannelSeen_ = live.channel;
    }
    struct ClipBox {
        int channel, slot;
        ImVec2 a, b;
    };
    std::vector<ClipBox> clipBoxes;  // the clips, for a rectangle drawn over them
    for (int col = 0; col < kColumns; ++col) {
        const int ch = sessionFirst_ + col;
        const auto c = static_cast<std::size_t>(ch);
        const ImU32 chColor = channelColor(ch);
        const float x = origin.x + launchW + static_cast<float>(col) * (colW + gap);
        const bool playing = (live.clipsPlaying >> ch) & 1u;
        if (gLook) {
            frame(dl, ImVec2(x, origin.y), ImVec2(x + colW, origin.y + gridH), headH, gLook == 1 ? kNeon : chColor);
        } else {
            dl->AddRectFilled(ImVec2(x, origin.y), ImVec2(x + colW, origin.y + gridH), T::kPanel, px(8));
            dl->AddRectFilled(ImVec2(x, origin.y), ImVec2(x + colW, origin.y + headH), T::kPanelHeader, px(8), ImDrawFlags_RoundCornersTop);
            dl->AddRect(ImVec2(x, origin.y), ImVec2(x + colW, origin.y + gridH), T::kBorder, px(8), px(1));
        }
        // Header, as a module's: the channel, a LED while it plays; the active one underlined. A click chooses it.
        const bool active = ch == live.channel;
        led(dl, ImVec2(x + colW - px(15), origin.y + px(17)), px(5), T::kGreen, playing);
        if (!playing)
            dl->AddCircleFilled(ImVec2(x + colW - px(15), origin.y + px(17)), px(5), T::kDim);
        // A chain sign when it has one (green with its chain and step while one runs), left of the LED;
        // the name in the room before it. Short of room, the sign drops its step, then the name shortens.
        float nameRight = x + colW - px(26);
        {
            const LiveState::Chains& chains = live.chains[c];
            const bool runs = chains.at >= 0 && chains.playing >= 0;
            const LiveState::Chain& chain = chains.list[static_cast<std::size_t>(runs ? chains.playing : 0)];
            int used = 0, index = 0;
            for (int k = 0; k < Engine::kChainSteps; ++k)
                if (chain.clip[static_cast<std::size_t>(k)] >= 0) {
                    ++used;
                    if (k <= chains.at)
                        index = used;
                }
            bool any = runs;
            for (const LiveState::Chain& other : chains.list)
                any = any || !other.empty();
            if (any) {
                std::string label = runs ? chainLetter(chains.playing) + " " + std::to_string(index) + "/" + std::to_string(used) : "";
                const float right = x + colW - px(26);
                auto signW = [&](const std::string& l) { return px(24) + (l.empty() ? 0.0f : textWidth(gBold, px(8), l) + px(3)); };
                // The name whole first: the step goes when the name would not fit beside it.
                if (right - signW(label) - px(6) - (x + px(12)) < textWidth(gBold, px(12.5f), channelTitle(ch)))
                    label.clear();
                const float w = signW(label);
                const ImU32 cc = runs ? T::kGreen : T::kDim;
                const ImVec2 ca(right - w, origin.y + px(10)), cb(right, origin.y + px(24));
                dl->AddRectFilled(ca, cb, alpha(cc, 0.18f), px(6));
                dl->AddRect(ca, cb, alpha(cc, 0.8f), px(6), px(1));
                const ImU32 link = runs ? T::kText : T::kDim;
                const float ly = origin.y + px(17);
                dl->AddRect(ImVec2(ca.x + px(5), ly - px(3)), ImVec2(ca.x + px(13), ly + px(3)), link, px(3), px(1.3f));
                dl->AddRect(ImVec2(ca.x + px(10), ly - px(3)), ImVec2(ca.x + px(18), ly + px(3)), link, px(3), px(1.3f));
                if (!label.empty())
                    text(dl, gBold, px(11), ca.x + px(22), ly, T::kText, label, H::Left, V::Middle);
                nameRight = ca.x - px(6);
            }
        }
        const std::string title = fit(gBold, px(12.5f), channelTitle(ch), std::max(nameRight - (x + px(12)), px(8)));
        text(dl, gBold, px(12.5f), x + px(12), origin.y + px(17), active ? T::kText : T::kLabel, title, H::Left, V::Middle);
        if (active)
            dl->AddLine(ImVec2(x + px(12), origin.y + px(28)), ImVec2(x + px(12) + std::max(textWidth(gBold, px(12.5f), title), px(16)), origin.y + px(28)), chColor, px(2));
        ImGui::PushID(ch);
        ImGui::SetCursorScreenPos(ImVec2(x, origin.y));
        if (ImGui::InvisibleButton("##head", ImVec2(colW, headH)))
            action = SessionAction{SessionAction::Kind::Channel, ch, 0};
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            renameRequest_ = ch;
        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            menuRequest_ = MenuRequest{MenuTarget{MenuTarget::Kind::Channel, ch}, ImGui::GetIO().MousePos};
        for (int slot = 0; slot < kSlots; ++slot) {
            const LiveState::Clip& clip = live.clips[c * kSlots + static_cast<std::size_t>(slot)];
            const float cy = rowY(slot);
            const ImVec2 a(x + px(6), cy + px(4)), b(x + colW - px(6), cy + cellH - px(4));
            const bool current = live.currentClip[c] == slot;
            const bool clipPlays = current && playing;
            const bool queued = live.queuedClip[c] == slot;
            ImGui::PushID(slot);
            ImGui::SetCursorScreenPos(a);
            const bool clicked = ImGui::InvisibleButton("##clip", ImVec2(b.x - a.x, b.y - a.y));
            const bool hovered = ImGui::IsItemHovered();
            const bool doubleClicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            // Its play button, top right (where its light was): launches it, or stops it while it plays.
            const ImVec2 pc(b.x - px(13), a.y + px(13));
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            const bool overPlay = clip.sources && std::abs(mouse.x - pc.x) <= px(11) && std::abs(mouse.y - pc.y) <= px(10);
            const double clipBars = static_cast<double>(live.clipBeats[c][static_cast<std::size_t>(slot)]) / std::max(live.beatsPerBar, 1);
            if (clip.sources && hovered && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                if (overPlay) {
                    ImGui::SetTooltip(clipPlays ? "Stop" : "Launch clip %d", slot + 1);
                } else {  // what it holds
                    static constexpr const char* kSources[] = {"left stick", "right stick", "finger 1", "finger 2", "triggers", "tilt", "D-pad", "notes"};
                    std::string held;
                    for (int s = kLoopSourceCount - 1; s >= 0; --s)
                        if (clip.sources & (1u << s))
                            held += (held.empty() ? "" : ", ") + std::string(kSources[s]);
                    held[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(held[0])));
                    ImGui::SetItemTooltip("%s", held.c_str());
                }
            }
            if (clip.sources && ImGui::BeginDragDropSource()) {  // onto another slot, or a step of the chain
                const int payload[2] = {ch, slot};
                ImGui::SetDragDropPayload("MIDIPAD_CLIP", payload, sizeof payload);
                ImGui::TextUnformatted(clipLabel(ch, slot).c_str());
                ImGui::EndDragDropSource();
                // At the window's edge: on out of it, into another application (a DAW).
                const ImVec2 mp = ImGui::GetIO().MousePos, size = ImGui::GetIO().DisplaySize;
                if (!dragOutAsked_ && (mp.x <= 2 || mp.y <= 2 || mp.x >= size.x - 3 || mp.y >= size.y - 3)) {
                    dragOut_ = std::pair{ch, slot};
                    dragOutAsked_ = true;
                }
            }
            // A clip dropped here: moved (swapped with this one), or copied with Ctrl.
            const char* dropHint = nullptr;
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(
                        "MIDIPAD_CLIP", ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
                    const int* v = static_cast<const int*>(p->Data);
                    const bool copy = ImGui::GetIO().KeyCtrl;
                    if (v[0] != ch || v[1] != slot) {
                        dropHint = copy ? "Copy here" : clip.sources ? "Swap" : "Move here";
                        if (p->IsDelivery()) {
                            SessionAction drop{SessionAction::Kind::ClipDrop, ch, slot};
                            drop.fromChannel = v[0];
                            drop.fromSlot = v[1];
                            drop.copy = copy;
                            action = drop;
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::PopID();
            if (clip.sources)
                clipBoxes.push_back({ch, slot, a, b});
            if (ImGui::IsItemActivated() && !clip.sources) {  // from an empty slot: a rectangle that selects
                band_ = 1;
                selBandFrom_ = mouse;
                bandDrawn_ = false;
            }
            const bool shift = ImGui::GetIO().KeyShift;
            if (clicked && clip.sources && overPlay)
                action = clipPlays ? SessionAction{SessionAction::Kind::Stop, ch, 0} : SessionAction{SessionAction::Kind::Launch, ch, slot};
            else if (clicked && clip.sources && shift)
                action = SessionAction{SessionAction::Kind::SelectToggle, ch, slot};
            else if (doubleClicked && clip.sources)
                action = SessionAction{SessionAction::Kind::Launch, ch, slot};
            else if (clicked && !(band_ == 1 && bandDrawn_))
                action = SessionAction{clip.sources ? SessionAction::Kind::Select : SessionAction::Kind::Launch, ch, slot};
            if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                menuRequest_ = MenuRequest{MenuTarget{MenuTarget::Kind::Clip, ch, slot}, ImGui::GetIO().MousePos};
            if (!clip.sources) {  // empty: a card or a screen off
                if (gLook == 0)
                    emptyCard(dl, a, b);
                else
                    screen(dl, a, b, kScreenOff, [] {});
                if (hovered)
                    dl->AddRect(a, b, T::kControlBorder, px(gLook == 0 ? 6 : 4), px(1));
            } else {  // a card or a screen in the channel's colour, its state around it
                const ImU32 outline = clip.recording ? T::kRed : clipPlays ? T::kGreen : queued ? alpha(T::kGreen, blink ? 0.9f : 0.3f)
                                    : hovered      ? T::kControlBorder
                                                   : 0;
                card(
                    dl, a, b, chColor, [&] {
                    // Its name and a green LED (lit playing or recording, blinking
                    // waiting to start), its notes below, else one of its curves;
                    // a bar of its channel's colour on a screen.
                    if (gLook != 0)
                        dl->AddRectFilled(ImVec2(a.x + px(2), a.y + px(4)), ImVec2(a.x + px(5), b.y - px(4)), chColor, px(1));
                    const std::string name = fit(gBold, px(12.5f), clipLabel(ch, slot), b.x - a.x - px(40));
                    text(dl, gBold, px(12.5f), a.x + px(11), a.y + px(13), T::kText, name, H::Left, V::Middle);
                    if (clipBars > 0) {  // its length, beside its name, where it fits
                        char len[24];
                        if (std::abs(clipBars - std::round(clipBars)) < 0.01)
                            std::snprintf(len, sizeof len, "%d %s", static_cast<int>(std::lround(clipBars)), std::lround(clipBars) == 1 ? "bar" : "bars");
                        else
                            std::snprintf(len, sizeof len, "%.1f bars", clipBars);
                        const float lx = a.x + px(17) + textWidth(gBold, px(12.5f), name);
                        if (lx + textWidth(gMedium, px(10.5f), len) < pc.x - px(13))
                            text(dl, gMedium, px(11.5f), lx, a.y + px(13), alpha(T::kText, 0.6f), len, H::Left, V::Middle);
                    }
                    // The play button: green with a stop sign while it plays, blinking while it waits, red while recording.
                    const ImVec2 pa(pc.x - px(9), pc.y - px(8)), pb(pc.x + px(9), pc.y + px(8));
                    const bool lit = clipPlays || (queued && blink);
                    dl->AddRectFilled(pa, pb, clip.recording ? T::kRed : lit ? T::kGreen : overPlay && hovered ? alpha(T::kGreen, 0.35f) : IM_COL32(0, 0, 0, 90), px(4));
                    const ImU32 sign = clip.recording || lit ? IM_COL32(0x0B, 0x1A, 0x10, 255) : IM_COL32(0xE6, 0xE8, 0xEC, 230);
                    if (clipPlays || clip.recording)
                        dl->AddRectFilled(ImVec2(pc.x - px(3), pc.y - px(3)), ImVec2(pc.x + px(3), pc.y + px(3)), sign, px(1));
                    else
                        dl->AddTriangleFilled(ImVec2(pc.x - px(3), pc.y - px(5)), ImVec2(pc.x - px(3), pc.y + px(5)), ImVec2(pc.x + px(5), pc.y), sign);
                    const float x0 = a.x + px(11), x1 = b.x - px(9), y0 = a.y + px(26), y1 = b.y - px(8), th = px(3);
                    if ((clip.sources & (1u << static_cast<int>(LoopSource::Notes))) && clip.noteCount > 0) {
                        int lo = 127, hi = 0;
                        for (int i = 0; i < clip.noteCount; ++i) {
                            lo = std::min<int>(lo, clip.notes[static_cast<std::size_t>(i)][2]);
                            hi = std::max<int>(hi, clip.notes[static_cast<std::size_t>(i)][2]);
                        }
                        for (int i = 0; i < clip.noteCount; ++i) {
                            const auto& n = clip.notes[static_cast<std::size_t>(i)];
                            const float nx0 = x0 + (x1 - x0) * static_cast<float>(n[0]) / 255.0f;
                            const float nx1 = std::max(x0 + (x1 - x0) * static_cast<float>(n[1]) / 255.0f, nx0 + px(3));
                            const float t = hi > lo ? static_cast<float>(n[2] - lo) / static_cast<float>(hi - lo) : 0.5f;
                            const float ny = y1 - th - t * (y1 - y0 - th);
                            dl->AddRectFilled(ImVec2(nx0, ny), ImVec2(nx1, ny + th), IM_COL32(0xF0, 0xF2, 0xF5, 242),
                                              th * 0.4f);
                        }
                    } else {
                        for (const auto& curve : clip.curves) {
                            if (std::all_of(curve.begin(), curve.end(), [](std::uint8_t v) { return v == 0; }))
                                continue;
                            ImVec2 pts[LiveState::Clip::kCurvePoints];
                            for (int i = 0; i < LiveState::Clip::kCurvePoints; ++i) {
                                const float t = static_cast<float>(i) / static_cast<float>(LiveState::Clip::kCurvePoints - 1);
                                pts[i] = ImVec2(x0 + t * (x1 - x0), y1 - static_cast<float>(curve[static_cast<std::size_t>(i)]) / 255.0f * (y1 - y0));
                            }
                            dl->AddPolyline(pts, LiveState::Clip::kCurvePoints, mix(chColor, IM_COL32(255, 255, 255, 255), 0.35f), px(2));
                            break;
                        }
                    }
                    if (clipPlays) {  // how far in its turn
                        const float p = std::clamp(live.clipProgress[c], 0.0f, 1.0f);
                        const ImVec2 ta(a.x + px(9), b.y - px(7)), tb(b.x - px(9), b.y - px(3.5f));  // a dark track under it
                        dl->AddRectFilled(ta, tb, IM_COL32(0, 0, 0, 170), px(2));
                        dl->AddRectFilled(ta, ImVec2(ta.x + (tb.x - ta.x) * p, tb.y), T::kGreen, px(2));
                    }
                }, clipPlays ? 0.40f : 0.20f);
                if (outline)
                    dl->AddRect(a, b, outline, px(gLook == 0 ? 6 : 4), px(clip.recording || clipPlays || queued ? 2.0f : 1.0f));
            }
            if (clip.sources && std::find(selectedClips_.begin(), selectedClips_.end(), std::pair{ch, slot}) != selectedClips_.end())
                dl->AddRect(ImVec2(a.x + px(1), a.y + px(1)), ImVec2(b.x - px(1), b.y - px(1)), T::kCyan, px(6), px(1.5f));
            if (dropHint) {
                dl->AddRectFilled(a, b, IM_COL32(0x12, 0x13, 0x15, 170), px(6));
                dashedRect(dl, a, b, T::kCyan, px(2));
                text(dl, gBold, px(12.5f), (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f - px(7), T::kCyan, dropHint, H::Center, V::Middle);
                text(dl, gMedium, px(11.5f), (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f + px(9), T::kLabel, ImGui::GetIO().KeyCtrl ? "" : "Ctrl: copy", H::Center,
                     V::Middle);
            }
            if (active && slot == cursorSlot) {  // the cursor
                sessionCursorBox_ = {a, b};
                dl->AddRect(ImVec2(a.x - px(3), a.y - px(3)), ImVec2(b.x + px(3), b.y + px(3)), T::kCyan, px(7), px(2.5f));
                if (!clip.sources) {  // empty: where Record records, a record sign
                    const ImVec2 rc((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
                    dl->AddRect(ImVec2(a.x + px(2), a.y + px(2)), ImVec2(b.x - px(2), b.y - px(2)), alpha(T::kRed, 0.55f), px(5), px(1.5f));
                    dl->AddCircle(rc, px(9), T::kRed, 0, px(1.8f));
                    dl->AddCircleFilled(rc, px(4.5f), T::kRed);
                }
            }
        }
        // A channel muted, or out of the solo, sends nothing from its clips: they dim.
        const float sy = origin.y + headH + cellH * kSlots + px(2);
        const bool muted = ((live.muted >> ch) & 1u) != 0, soloed = ((live.soloed >> ch) & 1u) != 0;
        if (muted || (live.soloed != 0 && !soloed))
            dl->AddRectFilled(ImVec2(x + px(3), origin.y + headH), ImVec2(x + colW - px(3), sy - px(2)), IM_COL32(0, 0, 0, muted ? 150 : 95), px(4));
        // At the bottom: the stop (blinking while waiting for the end of the turn), then M and S.
        const float msW = px(34), gapB = px(4);
        const float stopW = colW - px(12) - 2 * (msW + gapB);
        for (int k = 0; k < 2; ++k) {
            const bool on = k == 0 ? muted : soloed;
            const ImU32 tone = k == 0 ? IM_COL32(0xD9, 0xA0, 0x48, 255) : IM_COL32(0x6F, 0xB8, 0xD6, 255);  // amber, blue: muted tones
            const float bx = x + px(6) + stopW + gapB + static_cast<float>(k) * (msW + gapB);
            const ImVec2 ba(bx, sy), bb(bx + msW, sy + stopH - px(2));
            ImGui::SetCursorScreenPos(ba);
            if (ImGui::InvisibleButton(k == 0 ? "##mute" : "##solo", ImVec2(msW, bb.y - ba.y)))
                action = SessionAction{k == 0 ? SessionAction::Kind::Mute : SessionAction::Kind::Solo, ch, on ? 0 : 1};
            const bool hovered = ImGui::IsItemHovered();
            ImGui::SetItemTooltip(k == 0 ? "Mute: its clips, chains and song play on, silent" : "Solo: only the channels in solo sound");
            dl->AddRectFilled(ba, bb, on ? alpha(tone, 0.32f) : IM_COL32(0x28, 0x2A, 0x2E, 255), px(5));
            dl->AddRect(ba, bb, on ? alpha(tone, 0.8f) : hovered ? T::kControlBorder : IM_COL32(0x3A, 0x3E, 0x45, 255), px(5), px(1));
            text(dl, gBold, px(12), (ba.x + bb.x) * 0.5f, (ba.y + bb.y) * 0.5f, on ? mix(tone, T::kText, 0.45f) : T::kLabel, k == 0 ? "M" : "S", H::Center, V::Middle);
            if (active && button == k + 1) {
                dl->AddRect(ImVec2(ba.x - px(3), ba.y - px(3)), ImVec2(bb.x + px(3), bb.y + px(3)), T::kCyan, px(7), px(2.5f));
                sessionCursorBox_ = {ba, bb};
            }
        }
        const ImVec2 sa(x + px(6), sy), sb(x + px(6) + stopW, sy + stopH - px(2));
        if (active && button == 0) {
            dl->AddRect(ImVec2(sa.x - px(3), sa.y - px(3)), ImVec2(sb.x + px(3), sb.y + px(3)), T::kCyan, px(7), px(2.5f));
            sessionCursorBox_ = {sa, sb};
        }
        ImGui::SetCursorScreenPos(sa);
        const bool stopClicked = ImGui::InvisibleButton("##stop", ImVec2(sb.x - sa.x, sb.y - sa.y));
        const bool stopHovered = ImGui::IsItemHovered();
        ImGui::SetItemTooltip("Stops this channel at the end of its clip's turn");
        if (stopClicked)
            action = SessionAction{SessionAction::Kind::Stop, ch, 0};
        const bool stopping = live.queuedClip[c] == kSlots;
        dl->AddRectFilled(sa, sb, IM_COL32(0x28, 0x2A, 0x2E, 255), px(5));
        dl->AddRect(sa, sb, stopHovered ? T::kControlBorder : IM_COL32(0x3A, 0x3E, 0x45, 255), px(5), px(1));
        const float mx = (sa.x + sb.x) * 0.5f, my = (sa.y + sb.y) * 0.5f;
        dl->AddRectFilled(ImVec2(mx - px(5), my - px(5)), ImVec2(mx + px(5), my + px(5)),
                          stopping ? alpha(T::kRed, blink ? 1.0f : 0.35f) : playing ? T::kLabel : IM_COL32(0x50, 0x55, 0x5C, 255), px(1));
        ImGui::PopID();
    }
    // The rectangle being drawn from an empty slot; let go, it selects the clips it touches.
    if (band_ == 1) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        bandDrawn_ = bandDrawn_ || std::abs(m.x - selBandFrom_.x) > px(5) || std::abs(m.y - selBandFrom_.y) > px(5);
        const ImVec2 lo(std::min(m.x, selBandFrom_.x), std::min(m.y, selBandFrom_.y)), hi(std::max(m.x, selBandFrom_.x), std::max(m.y, selBandFrom_.y));
        if (bandDrawn_) {
            dl->AddRectFilled(lo, hi, alpha(T::kCyan, 0.08f));
            dl->AddRect(lo, hi, alpha(T::kCyan, 0.8f), 0.0f, px(1));
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (bandDrawn_) {
                std::vector<std::pair<int, int>> picked;
                for (const ClipBox& box : clipBoxes)
                    if (box.a.x <= hi.x && box.b.x >= lo.x && box.a.y <= hi.y && box.b.y >= lo.y)
                        picked.push_back({box.channel, box.slot});
                clipBand_ = std::move(picked);
            }
            band_ = 0;
        }
    }
    // Left of the columns, a button per row: its clips launched on every channel that has one there
    // (lit while each of them plays it).
    for (int slot = 0; slot < kSlots; ++slot) {
        const float cy = rowY(slot);
        const ImVec2 a(origin.x, cy + px(4)), b(origin.x + launchW - px(6), cy + cellH - px(4));
        bool any = false, all = true;
        for (int ch = 0; ch < kChannelCount; ++ch)
            if (live.clips[static_cast<std::size_t>(ch * kSlots + slot)].sources) {
                any = true;
                all = all && ((((live.clipsPlaying >> ch) & 1u) && live.currentClip[static_cast<std::size_t>(ch)] == slot) ||
                              live.queuedClip[static_cast<std::size_t>(ch)] == slot);
            }
        ImGui::PushID(1000 + slot);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton("##row", ImVec2(b.x - a.x, b.y - a.y)) && any)
            action = SessionAction{SessionAction::Kind::LaunchRow, 0, slot};
        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))  // its menu: launch or stop, rename
            menuRequest_ = MenuRequest{MenuTarget{MenuTarget::Kind::Row, 0, slot}, ImGui::GetIO().MousePos};
        const std::string& rowName = rowNames_[static_cast<std::size_t>(slot)];
        const bool hovered = ImGui::IsItemHovered() && any;
        if (hovered)
            ImGui::SetTooltip("%s", ((all ? "Stop " : "Launch ") + (rowName.empty() ? "row " + std::to_string(slot + 1) : rowName)).c_str());
        ImGui::PopID();
        const bool lit = any && all;
        dl->AddRectFilled(a, b, lit ? alpha(T::kGreen, 0.25f) : hovered ? IM_COL32(0x2C, 0x30, 0x36, 255) : IM_COL32(0x1E, 0x20, 0x24, 255), px(5));
        dl->AddRect(a, b, lit ? T::kGreen : IM_COL32(0x30, 0x34, 0x3A, 255), px(5), px(1));
        const float mx = (a.x + b.x) * 0.5f, my = (a.y + b.y) * 0.5f;
        text(dl, gBold, px(12), mx, my - px(9), any ? T::kText : T::kDim,
             rowName.empty() ? std::to_string(slot + 1) : fit(gBold, px(12), rowName, b.x - a.x - px(8)), H::Center, V::Middle);
        const ImU32 sign = lit ? T::kGreen : hovered ? T::kGreen : any ? T::kLabel : IM_COL32(0x40, 0x44, 0x4A, 255);
        if (lit && hovered)  // a click stops it
            dl->AddRectFilled(ImVec2(mx - px(4), my + px(4)), ImVec2(mx + px(4), my + px(12)), sign, px(1));
        else
            dl->AddTriangleFilled(ImVec2(mx - px(3.5f), my + px(3)), ImVec2(mx - px(3.5f), my + px(13)), ImVec2(mx + px(5), my + px(8)), sign);
    }
    // Above the rows' buttons: capture, the clips playing copied into the first empty row.
    {
        const ImVec2 ca(origin.x, origin.y + px(6)), cb(origin.x + launchW - px(6), origin.y + headH - px(4));
        ImGui::SetCursorScreenPos(ca);
        if (ImGui::InvisibleButton("##capture", ImVec2(cb.x - ca.x, cb.y - ca.y)))
            action = SessionAction{SessionAction::Kind::CaptureRow, live.channel, 0};
        const bool hov = ImGui::IsItemHovered();
        ImGui::SetItemTooltip("Capture: the clips playing, copied into the first empty row");
        dl->AddRectFilled(ca, cb, hov ? IM_COL32(0x2C, 0x30, 0x36, 255) : IM_COL32(0x1E, 0x20, 0x24, 255), px(5));
        dl->AddRect(ca, cb, IM_COL32(0x30, 0x34, 0x3A, 255), px(5), px(1));
        const ImVec2 cc((ca.x + cb.x) * 0.5f, (ca.y + cb.y) * 0.5f);
        dl->AddCircle(cc, px(6.5f), hov ? T::kText : T::kLabel, 0, px(1.5f));
        dl->AddLine(ImVec2(cc.x - px(3), cc.y), ImVec2(cc.x + px(3.5f), cc.y), hov ? T::kText : T::kLabel, px(1.5f));
        dl->AddLine(ImVec2(cc.x, cc.y - px(3)), ImVec2(cc.x, cc.y + px(3.5f)), hov ? T::kText : T::kLabel, px(1.5f));
    }

    // The chain of the active channel, then the other eight channels' link in its header.
    const float by = origin.y + gridH + px(8);
    if (auto chainAction = drawChainStrip(dl, live, ImVec2(origin.x, by), width, stripH, cursorSlot == kSlots ? chainCursor : -1))
        action = chainAction;
    return action;
}

std::pair<ImVec2, ImVec2> PerformanceView::cursorBox() const {
    if (editMode_)
        for (const FocusItem& item : focusItems_)
            if (item.id == focus_)
                return {item.a, item.b};
    return sessionCursorBox_;
}

// A controller button as a small sign: the face buttons' symbols, a pill with the name for the others.
float buttonSign(ImDrawList* dl, float x, float y, const std::string& name) {
    const float r = px(12);
    // Xbox and Nintendo face buttons: a letter in a ring (Xbox's in their colours).
    const ControllerFamily family = labelFamily();
    if ((family == ControllerFamily::Xbox || family == ControllerFamily::Nintendo) && name.size() == 1 && std::string("ABXY").find(name) != std::string::npos) {
        const ImU32 ring = family == ControllerFamily::Nintendo ? kPadGrey
                           : name == "A" ? IM_COL32(0x5C, 0xC8, 0x5C, 255) : name == "B" ? IM_COL32(0xF0, 0x5A, 0x5A, 255)
                           : name == "X" ? IM_COL32(0x4D, 0x9C, 0xFF, 255) : IM_COL32(0xF2, 0xC0, 0x3C, 255);
        dl->AddCircleFilled(ImVec2(x + r, y), r, IM_COL32(0x1E, 0x20, 0x24, 255));
        dl->AddCircle(ImVec2(x + r, y), r, ring, 0, px(1.6f));
        text(dl, gBold, px(12), x + r, y, ring, name, H::Center, V::Middle);
        return x + 2 * r;
    }
    ImU32 col = 0;
    if (name == "Cross") col = IM_COL32(0x6E, 0x8C, 0xFF, 255);
    if (name == "Circle") col = IM_COL32(0xFF, 0x5A, 0x5A, 255);
    if (name == "Square") col = IM_COL32(0xFF, 0x78, 0xC8, 255);
    if (name == "Triangle") col = IM_COL32(0x40, 0xD2, 0xAA, 255);
    if (col) {
        dl->AddCircleFilled(ImVec2(x + r, y), r, IM_COL32(0x1E, 0x20, 0x24, 255));
        dl->AddCircle(ImVec2(x + r, y), r, col, 0, px(1.6f));
        const float q = px(5.5f);
        if (name == "Cross") {
            dl->AddLine(ImVec2(x + r - q, y - q), ImVec2(x + r + q, y + q), col, px(1.8f));
            dl->AddLine(ImVec2(x + r + q, y - q), ImVec2(x + r - q, y + q), col, px(1.8f));
        } else if (name == "Circle") {
            dl->AddCircle(ImVec2(x + r, y), q, col, 0, px(1.6f));
        } else if (name == "Square") {
            dl->AddRect(ImVec2(x + r - q, y - q), ImVec2(x + r + q, y + q), col, 0, px(1.6f));
        } else {
            dl->AddTriangle(ImVec2(x + r, y - q - px(1)), ImVec2(x + r + q + px(1), y + q), ImVec2(x + r - q - px(1), y + q), col, px(1.6f));
        }
        return x + 2 * r;
    }
    const float w = textWidth(gBold, px(12), name) + px(16);
    dl->AddRectFilled(ImVec2(x, y - r + px(1)), ImVec2(x + w, y + r - px(1)), IM_COL32(0x1E, 0x20, 0x24, 255), r);
    dl->AddRect(ImVec2(x, y - r + px(1)), ImVec2(x + w, y + r - px(1)), T::kLabel, r, px(1));
    text(dl, gBold, px(12), x + w * 0.5f, y, T::kText, name, H::Center, V::Middle);
    return x + w;
}

void PerformanceView::drawHelp(const std::string& title, ImU32 color, const std::string& closeHint,
                               const std::vector<std::pair<std::vector<std::string>, std::string>>& rows) {
    gMedium = fonts_.medium ? fonts_.medium : ImGui::GetFont();
    gBold = fonts_.bold ? fonts_.bold : gMedium;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 vs = ImGui::GetMainViewport()->Size, vp = ImGui::GetMainViewport()->Pos;
    dl->AddRectFilled(vp, ImVec2(vp.x + vs.x, vp.y + vs.y), IM_COL32(8, 9, 11, 170));
    const float w = std::min(px(680), vs.x - px(40)), rowH = px(46);
    const float h = px(70) + rowH * static_cast<float>(rows.size()) + px(8);
    const ImVec2 a(vp.x + (vs.x - w) * 0.5f, vp.y + (vs.y - h) * 0.5f), b(a.x + w, a.y + h);
    dl->AddRectFilled(a, b, IM_COL32(0x1E, 0x20, 0x24, 248), px(10));
    dl->AddRect(a, b, T::kBorder, px(10), px(1));
    text(dl, gBold, px(18), a.x + px(22), a.y + px(30), color, title, H::Left, V::Middle);
    text(dl, gMedium, px(12), b.x - px(22), a.y + px(30), T::kDim, closeHint, H::Right, V::Middle);
    float y = a.y + px(70);
    for (const auto& [keys, what] : rows) {
        float x = a.x + px(24);
        for (const std::string& k : keys)
            x = buttonSign(dl, x, y + rowH * 0.3f, k) + px(8);
        text(dl, gMedium, px(14), a.x + px(200), y + rowH * 0.3f, T::kText, what, H::Left, V::Middle);
        y += rowH;
    }
}

int PerformanceView::nextRepeats(int repeats, int steps) {
    const auto at = std::find(kChainRepeats.begin(), kChainRepeats.end(), repeats);
    const int i = at == kChainRepeats.end() ? 0 : static_cast<int>(at - kChainRepeats.begin());
    return kChainRepeats[static_cast<std::size_t>(std::clamp(i + steps, 0, static_cast<int>(kChainRepeats.size()) - 1))];
}

// The chain strip of the session screen (see drawSession), at `at`, `w` by `h`;
// `cursor` the step under the controller's cursor (kChainSteps: the end), -1 none.
std::optional<PerformanceView::SessionAction> PerformanceView::drawChainStrip(ImDrawList* dl, const LiveState& live, ImVec2 at, float w, float h,
                                                                                int cursor) {
    std::optional<SessionAction> action;
    const int ch = live.channel;
    const auto c = static_cast<std::size_t>(ch);
    const LiveState::Chains& chains = live.chains[c];
    const int shownChain = std::clamp(shownChains_[c], 0, Engine::kChains - 1);
    const LiveState::Chain& chain = chains.list[static_cast<std::size_t>(shownChain)];
    const ImU32 chColor = channelColor(ch);
    const bool anyRuns = chains.at >= 0 && chains.playing >= 0;
    const bool runs = anyRuns && chains.playing == shownChain;  // the chain shown plays
    const bool nextHere = chains.next >= 0 && (chains.nextChain >= 0 ? chains.nextChain == shownChain : runs);
    const bool blink = std::fmod(time_, 0.8) < 0.45;
    if (gLook) {
        frame(dl, at, ImVec2(at.x + w, at.y + h), px(29), gLook == 1 ? kNeon : chColor);
    } else {
        dl->AddRectFilled(at, ImVec2(at.x + w, at.y + h), T::kPanel, px(8));
        dl->AddRectFilled(at, ImVec2(at.x + w, at.y + px(29)), T::kPanelHeader, px(8), ImDrawFlags_RoundCornersTop);
        dl->AddRect(at, ImVec2(at.x + w, at.y + h), T::kBorder, px(8), px(1));
    }
    const float hy = at.y + px(15);
    text(dl, gBold, px(11), at.x + px(12), hy, T::kText, "CHAIN", H::Left, V::Middle);
    const float titleX = at.x + px(16) + textWidth(gBold, px(11), "CHAIN");
    text(dl, gBold, px(11), titleX, hy, chColor, channelTitle(ch), H::Left, V::Middle);
    float afterTitle = titleX;
    {  // the chain shown: its letter and name
        const std::string& name = chainNames_[c][static_cast<std::size_t>(shownChain)];
        const std::string which = "\xC2\xB7  " + chainLetter(shownChain) + (name.empty() ? "" : "  " + name);
        const float wx = titleX + textWidth(gBold, px(11), channelTitle(ch)) + px(8);
        text(dl, gBold, px(11), wx, hy, T::kCyan, which, H::Left, V::Middle);
        afterTitle = wx + textWidth(gBold, px(11), which);
    }
    // CHAIN ON / OFF right after its name, then what plays.
    const float bw = px(92), bx = afterTitle + px(14);
    const ImVec2 ba(bx, at.y + px(5)), bb(bx + bw, at.y + px(25));
    ImGui::SetCursorScreenPos(ba);
    ImGui::PushID("chain");
    if (ImGui::InvisibleButton("##onoff", ImVec2(bw, bb.y - ba.y)))
        action = runs ? SessionAction{SessionAction::Kind::ChainStop, ch} : SessionAction{SessionAction::Kind::ChainGo, ch, cursor >= 0 && cursor < Engine::kChainSteps ? cursor : 0};
    const bool onHovered = ImGui::IsItemHovered();
    ImGui::SetItemTooltip(runs      ? "Stops the chain (the clip plays on)"
                          : anyRuns ? "Plays this chain instead, at the end of the turn"
                                    : "Plays the chain from its first step (or the step under the cursor)");
    dl->AddRectFilled(ba, bb, runs ? alpha(T::kGreen, 0.22f) : T::kControl, px(5));
    dl->AddRect(ba, bb, runs ? T::kGreen : onHovered ? T::kControlBorder : T::kBorder, px(5), px(1));
    if (runs)
        dl->AddRectFilled(ImVec2(ba.x + px(9), at.y + px(11)), ImVec2(ba.x + px(17), at.y + px(19)), T::kText, px(1));
    else
        dl->AddTriangleFilled(ImVec2(ba.x + px(9), at.y + px(10)), ImVec2(ba.x + px(9), at.y + px(20)), ImVec2(ba.x + px(17), at.y + px(15)), T::kGreen);
    text(dl, gBold, px(11), ba.x + px(23), hy, T::kText, runs ? "CHAIN ON" : "CHAIN OFF", H::Left, V::Middle);
    if (anyRuns) {  // what plays: this chain's step, or another chain's
        const int repeats = chains.list[static_cast<std::size_t>(chains.playing)].repeats[static_cast<std::size_t>(chains.at)];
        std::string state = (runs ? "" : "chain " + chainLetter(chains.playing) + "  \xC2\xB7  ") + "step " + std::to_string(chains.at + 1) +
                            "  \xC2\xB7  turn " + std::to_string(chains.turns + 1);
        if (repeats > 0)
            state += " of " + std::to_string(repeats);
        if (chains.next >= 0)
            state += "  \xC2\xB7  next: " +
                     (chains.nextChain >= 0 && chains.nextChain != chains.playing ? "chain " + chainLetter(chains.nextChain) + " " : std::string()) +
                     "step " + std::to_string(chains.next + 1);
        text(dl, gMedium, px(12), bx + bw + px(12), hy, T::kGreen, state, H::Left, V::Middle);
    }
    // The steps, an arrow between them, then the end.
    const float gap = px(22), endW = px(84);
    const float stepW = (w - px(24) - gap * static_cast<float>(Engine::kChainSteps) - endW) / static_cast<float>(Engine::kChainSteps);
    const float y0 = at.y + px(30), y1 = at.y + h - px(8);
    const ImGuiIO& io = ImGui::GetIO();
    // An empty step before the last that plays (or is silent) is a bar of silence.
    int lastFilled = -1;
    for (int q = 0; q < Engine::kChainSteps; ++q) {
        const int cq = chain.clip[static_cast<std::size_t>(q)];
        bool anyClip = false;
        for (int slot = 0; slot < Engine::kClipSlots && cq == Engine::kChainRandom; ++slot)
            anyClip = anyClip || live.clips[c * Engine::kClipSlots + static_cast<std::size_t>(slot)].sources != 0;
        if (cq == Engine::kChainSilence || anyClip ||
            (cq >= 0 && cq < Engine::kClipSlots && live.clips[c * Engine::kClipSlots + static_cast<std::size_t>(cq)].sources != 0))
            lastFilled = q;
    }
    for (int k = 0; k < Engine::kChainSteps; ++k) {
        const auto kk = static_cast<std::size_t>(k);
        const float x0 = at.x + px(12) + static_cast<float>(k) * (stepW + gap), x1 = x0 + stepW;
        const ImVec2 a(x0, y0), b(x1, y1);
        const int clipSlot = chain.clip[kk];
        const int repeats = chain.repeats[kk];
        ImGui::PushID(k);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton("##step", ImVec2(stepW, y1 - y0)))
            action = SessionAction{SessionAction::Kind::ChainCursor, ch, k};
        const bool hovered = ImGui::IsItemHovered();
        if (clipSlot >= 0 && chipDrag_ != k && ImGui::BeginDragDropSource()) {  // to another place in the chain
            const int payload[2] = {ch, k};
            ImGui::SetDragDropPayload("MIDIPAD_STEP", payload, sizeof payload);
            ImGui::Text("Step %d", k + 1);
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {  // a clip dragged from the grid: this step's; a step: swapped with it
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MIDIPAD_CLIP")) {
                const int* v = static_cast<const int*>(p->Data);
                if (v[0] == ch)
                    action = SessionAction{SessionAction::Kind::ChainSet, ch, k, v[1], clipSlot >= 0 ? repeats : 1};
            }
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MIDIPAD_STEP")) {
                const int* v = static_cast<const int*>(p->Data);
                if (v[0] == ch && v[1] != k) {
                    SessionAction drop{SessionAction::Kind::StepDrop, ch, k};
                    drop.fromSlot = v[1];
                    drop.onStep = true;
                    action = drop;
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            menuRequest_ = MenuRequest{MenuTarget{MenuTarget::Kind::Step, ch, k}, ImGui::GetIO().MousePos};
        // Its repeats, dragged up or down from the chip (a notch each 10 pixels), or typed after a double-click.
        const bool overChip = clipSlot >= 0 && io.MousePos.x >= x0 + stepW * 0.45f && io.MousePos.y < y0 + px(30);
        if (ImGui::IsItemActivated()) {
            chipDrag_ = overChip ? k : -1;
            chipStart_ = repeats;
            dragNotches_ = 0;
        }
        if (overChip && hovered)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        if (ImGui::IsItemActive() && chipDrag_ == k) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
            const int notches = static_cast<int>(-ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f).y / px(10));
            if (notches != dragNotches_) {
                dragNotches_ = notches;
                action = SessionAction{SessionAction::Kind::ChainSet, ch, k, clipSlot, nextRepeats(chipStart_, notches)};
            }
        }
        if (overChip && hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            action = SessionAction{SessionAction::Kind::RepeatsAsk, ch, k, clipSlot, repeats};
        if (hovered && io.MouseWheel != 0.0f) {  // over its number: the clip; over its chip: the repeats
            const int notch = io.MouseWheel > 0 ? 1 : -1;
            if (io.MousePos.x < x0 + stepW * 0.45f || clipSlot < 0)
                action = SessionAction{SessionAction::Kind::ChainSet, ch, k, std::clamp(clipSlot + notch, -1, Engine::kChainSilence),
                                       clipSlot >= 0 ? repeats : 1};
            else
                action = SessionAction{SessionAction::Kind::ChainSet, ch, k, clipSlot, nextRepeats(repeats, notch)};
        }
        ImGui::PopID();
        const bool playsNow = runs && chains.at == k;
        const bool isNext = nextHere && chains.next == k;
        if (clipSlot == Engine::kChainSilence) {  // a silence step: a rest, its bars
            constexpr ImU32 kRest = IM_COL32(0x78, 0x82, 0x96, 255);
            card(dl, a, b, kRest, [&] {
                const ImU32 ink = playsNow ? T::kText : T::kLabel;
                const float rx = x0 + px(24), ry = y0 + px(14), u = px(4);  // a quarter rest
                const ImVec2 rest[] = {{rx, ry}, {rx + u * 1.6f, ry + u * 2.0f}, {rx + u * 0.2f, ry + u * 3.6f}, {rx + u * 1.8f, ry + u * 5.8f},
                                       {rx + u * 0.4f, ry + u * 5.4f}, {rx + u * 1.2f, ry + u * 7.4f}};
                dl->AddPolyline(rest, 6, ink, px(2.2f));
                text(dl, gBold, px(11), x0 + px(12), y1 - px(10), T::kDim, "SILENCE", H::Left, V::Middle);
                const std::string label = playsNow && repeats > 0 ? std::to_string(chains.turns + 1) + "/" + std::to_string(repeats)
                                          : repeats == 0          ? "\xE2\x88\x9E"
                                                                  : "\xC3\x97" + std::to_string(repeats);
                const float size = repeats == 0 && !playsNow ? px(17) : px(13);
                const float tw = std::max(textWidth(gBold, size, label) + px(18), px(34));
                const ImVec2 ca(x1 - px(5) - tw, y0 + px(4)), cb(x1 - px(5), y0 + px(27));
                const ImU32 chip = playsNow ? T::kGreen : kRest;
                dl->AddRectFilled(ca, cb, alpha(chip, 0.22f), px(11));
                dl->AddRect(ca, cb, alpha(chip, 0.85f), px(11), px(1.2f));
                text(dl, gBold, size, (ca.x + cb.x) * 0.5f, (ca.y + cb.y) * 0.5f, T::kText, label, H::Center, V::Middle);
                if (repeats > 0)
                    text(dl, gMedium, px(11), x1 - px(10), y1 - px(12), T::kDim, repeats == 1 ? "1 bar" : std::to_string(repeats) + " bars", H::Right,
                         V::Middle);
                if (playsNow) {  // how far in its bar
                    const float p = std::clamp(live.clipProgress[c], 0.0f, 1.0f);
                    const ImVec2 ta(x0 + px(6), y1 - px(6.5f)), tb(x0 + stepW - px(6), y1 - px(3));
                    dl->AddRectFilled(ta, tb, IM_COL32(0, 0, 0, 170), px(2));
                    dl->AddRectFilled(ta, ImVec2(ta.x + (tb.x - ta.x) * p, tb.y), T::kGreen, px(2));
                }
            });
            const ImU32 outline = playsNow ? T::kGreen : isNext ? alpha(T::kGreen, blink ? 0.9f : 0.3f) : hovered ? T::kControlBorder : 0;
            if (outline)
                dl->AddRect(a, b, outline, px(gLook == 0 ? 6 : 4), px(playsNow || isNext ? 2.0f : 1.0f));
        } else if (clipSlot < 0) {
            // Empty: a dashed outline and a +; before the last step that plays, a bar of silence.
            if (gLook == 0) {  // an empty card, as the grid's
                emptyCard(dl, a, b);
                if (hovered)
                    dl->AddRect(a, b, T::kControlBorder, px(6), px(1));
            } else {
                const ImU32 dash = hovered ? T::kControlBorder : IM_COL32(0x4A, 0x4F, 0x57, 255);
                for (float t = 0; t < stepW; t += px(8)) {
                    dl->AddLine(ImVec2(x0 + t, y0), ImVec2(std::min(x0 + t + px(4), x1), y0), dash, px(1));
                    dl->AddLine(ImVec2(x0 + t, y1), ImVec2(std::min(x0 + t + px(4), x1), y1), dash, px(1));
                }
                for (float t = 0; t < y1 - y0; t += px(8)) {
                    dl->AddLine(ImVec2(x0, y0 + t), ImVec2(x0, std::min(y0 + t + px(4), y1)), dash, px(1));
                    dl->AddLine(ImVec2(x1, y0 + t), ImVec2(x1, std::min(y0 + t + px(4), y1)), dash, px(1));
                }
            }
            const bool bar = k < lastFilled;
            text(dl, gBold, px(16), (x0 + x1) * 0.5f, (y0 + y1) * 0.5f - (bar ? px(6) : 0.0f), IM_COL32(0x5A, 0x5F, 0x67, 255), "+", H::Center,
                 V::Middle);
            if (bar)
                text(dl, gMedium, px(11), (x0 + x1) * 0.5f, y1 - px(14), playsNow ? T::kGreen : IM_COL32(0x6A, 0x70, 0x78, 255), "1 bar", H::Center,
                     V::Middle);
            if (playsNow) {  // its bar of silence, playing
                const float p = std::clamp(live.clipProgress[c], 0.0f, 1.0f);
                const ImVec2 ta(x0 + px(6), y1 - px(6.5f)), tb(x1 - px(6), y1 - px(3));
                dl->AddRectFilled(ta, tb, IM_COL32(0, 0, 0, 170), px(2));
                dl->AddRectFilled(ta, ImVec2(ta.x + (tb.x - ta.x) * p, tb.y), T::kGreen, px(2));
                dl->AddRect(a, b, T::kGreen, px(gLook == 0 ? 6 : 4), px(2.0f));
            }
        } else {
            // A random step: R, and while it plays the clip it picked.
            const bool random = clipSlot == Engine::kChainRandom;
            const int shown = random ? (playsNow ? chains.clipNow : -1) : clipSlot;
            static const LiveState::Clip kNone{};
            const LiveState::Clip& clip = shown >= 0 ? live.clips[c * Engine::kClipSlots + static_cast<std::size_t>(shown)] : kNone;
            const ImU32 outline = playsNow ? T::kGreen : isNext ? alpha(T::kGreen, blink ? 0.9f : 0.3f) : hovered ? T::kControlBorder : 0;
            card(
                dl, a, b, random ? T::kViolet : chColor, [&] {  // a card filled with its colour, or a screen; its state around it
            if (gLook != 0)
                dl->AddRectFilled(ImVec2(x0 + px(2), y0 + px(6)), ImVec2(x0 + px(5), y1 - px(6)), chColor, px(1));
            const ImU32 kViolet = T::kViolet;
            if (random) {
                text(dl, gBold, px(26), x0 + px(12), y0 + px(19), kViolet, "R", H::Left, V::Middle);
                text(dl, gBold, px(11), x0 + px(12), y1 - px(10), T::kDim,
                     shown >= 0 ? "CLIP " + std::to_string(shown + 1) : std::string("RANDOM"), H::Left, V::Middle);
                if (shown < 0) {  // two dice, for any clip
                    const float dx = x0 + px(44), dy = y0 + px(40), ds = px(16);
                    for (int d = 0; d < 2; ++d) {
                        const float ox = dx + static_cast<float>(d) * px(22), oy = dy + static_cast<float>(d) * px(6);
                        dl->AddRect(ImVec2(ox, oy), ImVec2(ox + ds, oy + ds), alpha(kViolet, 0.8f), px(3), px(1.3f));
                        const int pips = d == 0 ? 3 : 5;
                        static constexpr float kPip[6][2] = {{0.27f, 0.27f}, {0.73f, 0.73f}, {0.5f, 0.5f}, {0.73f, 0.27f}, {0.27f, 0.73f}, {0, 0}};
                        static constexpr int kThree[3] = {0, 2, 1}, kFive[5] = {0, 1, 2, 3, 4};
                        for (int q = 0; q < pips; ++q) {
                            const auto* pp = kPip[pips == 3 ? kThree[q] : kFive[q]];
                            dl->AddCircleFilled(ImVec2(ox + ds * pp[0], oy + ds * pp[1]), px(1.4f), kViolet);
                        }
                    }
                }
            } else {
                text(dl, gBold, px(26), x0 + px(12), y0 + px(19), clip.sources ? T::kText : T::kDim, std::to_string(clipSlot + 1), H::Left, V::Middle);
                text(dl, gBold, px(11), x0 + px(12), y1 - px(10), T::kDim, clip.sources ? "CLIP" : "EMPTY", H::Left, V::Middle);
            }
            // A sketch of the clip: its notes, its liveliest curve.
            const float sx0 = x0 + px(38), sx1 = x1 - px(8), sy0 = y0 + px(31), sy1 = y1 - px(10);
            if (clip.noteCount > 0 && sx1 > sx0) {
                int lo = 127, hi = 0;
                for (int i = 0; i < clip.noteCount; ++i) {
                    lo = std::min<int>(lo, clip.notes[static_cast<std::size_t>(i)][2]);
                    hi = std::max<int>(hi, clip.notes[static_cast<std::size_t>(i)][2]);
                }
                for (int i = 0; i < clip.noteCount; ++i) {
                    const auto& n = clip.notes[static_cast<std::size_t>(i)];
                    const float nx0 = sx0 + (sx1 - sx0) * static_cast<float>(n[0]) / 255.0f;
                    const float nx1 = std::max(sx0 + (sx1 - sx0) * static_cast<float>(n[1]) / 255.0f, nx0 + px(2));
                    const float t = hi > lo ? static_cast<float>(n[2] - lo) / static_cast<float>(hi - lo) : 0.5f;
                    const float ny = sy1 - px(2) - t * (sy1 - sy0 - px(2));
                    dl->AddRectFilled(ImVec2(nx0, ny), ImVec2(nx1, ny + px(1.8f)), IM_COL32(0xDC, 0xDE, 0xE2, 200));
                }
            }
            for (int m = 0; m < 4 && sx1 > sx0; ++m) {
                if (!(clip.sources & ~(1u << static_cast<int>(LoopSource::Notes))))
                    break;
                bool any = false;
                for (auto v : clip.curves[static_cast<std::size_t>(m)])
                    any = any || v != 0;
                if (!any)
                    continue;
                ImVec2 pts[LiveState::Clip::kCurvePoints];
                for (int i = 0; i < LiveState::Clip::kCurvePoints; ++i) {
                    const float t = static_cast<float>(i) / static_cast<float>(LiveState::Clip::kCurvePoints - 1);
                    const float v = static_cast<float>(clip.curves[static_cast<std::size_t>(m)][static_cast<std::size_t>(i)]) / 255.0f;
                    pts[i] = ImVec2(sx0 + t * (sx1 - sx0), sy1 - v * (sy1 - sy0));
                }
                dl->AddPolyline(pts, LiveState::Clip::kCurvePoints, alpha(chColor, 0.85f), px(1.4f));
                break;
            }
            // Its repeats (playing: the turn), top right.
            const std::string label = playsNow && repeats > 0 ? std::to_string(chains.turns + 1) + "/" + std::to_string(repeats)
                                      : repeats == 0          ? "\xE2\x88\x9E"
                                                              : "\xC3\x97" + std::to_string(repeats);
            const ImU32 chip = playsNow ? T::kGreen : chColor;
            const float size = repeats == 0 && !playsNow ? px(17) : px(13);  // the infinity sign reads small
            const float tw = std::max(textWidth(gBold, size, label) + px(18), px(34));
            const ImVec2 ca(x1 - px(5) - tw, y0 + px(4)), cb(x1 - px(5), y0 + px(27));
            dl->AddRectFilled(ca, cb, alpha(chip, 0.22f), px(11));
            dl->AddRect(ca, cb, alpha(chip, 0.85f), px(11), px(1.2f));
            text(dl, gBold, size, (ca.x + cb.x) * 0.5f, (ca.y + cb.y) * 0.5f, T::kText, label, H::Center, V::Middle);
            if (playsNow) {  // how far in its turn
                const float p = std::clamp(live.clipProgress[c], 0.0f, 1.0f);
                const ImVec2 ta(x0 + px(6), y1 - px(6.5f)), tb(x0 + stepW - px(6), y1 - px(3));  // a dark track under it
                dl->AddRectFilled(ta, tb, IM_COL32(0, 0, 0, 170), px(2));
                dl->AddRectFilled(ta, ImVec2(ta.x + (tb.x - ta.x) * p, tb.y), T::kGreen, px(2));
                dl->AddTriangleFilled(ImVec2(x1 - px(16), y1 - px(18)), ImVec2(x1 - px(16), y1 - px(8)), ImVec2(x1 - px(8), y1 - px(13)), T::kGreen);
            }
            }, playsNow ? 0.40f : 0.20f);
            if (outline)
                dl->AddRect(a, b, outline, px(gLook == 0 ? 6 : 4), px(playsNow || isNext ? 2.0f : 1.0f));
        }
        if (cursor == k)
            sessionCursorBox_ = {a, b};
        if (cursor == k)
            dl->AddRect(ImVec2(x0 - px(3), y0 - px(3)), ImVec2(x1 + px(3), y1 + px(3)), T::kCyan, px(8), px(2.5f));
        // The arrow to the next step (or the end).
        const float ax0 = x1 + px(4), ax1 = x1 + gap - px(4), ay = (y0 + y1) * 0.5f;
        dl->AddLine(ImVec2(ax0, ay), ImVec2(ax1 - px(3), ay), T::kLabel, px(1.6f));
        dl->AddTriangleFilled(ImVec2(ax1, ay), ImVec2(ax1 - px(6), ay - px(4)), ImVec2(ax1 - px(6), ay + px(4)), T::kLabel);
    }
    // Between two steps (or before the first, after the last): a step dragged
    // there moves there, a clip dragged from the grid goes in there; a cyan bar shows where.
    for (int g = 0; g <= Engine::kChainSteps; ++g) {
        const float gx0 = g == 0 ? at.x + px(2) : at.x + px(12) + static_cast<float>(g - 1) * (stepW + gap) + stepW;
        const float gx1 = g == 0 ? at.x + px(12) : gx0 + gap;
        ImGui::PushID(100 + g);
        ImGui::SetCursorScreenPos(ImVec2(gx0, y0));
        ImGui::InvisibleButton("##gap", ImVec2(std::max(gx1 - gx0, 1.0f), y1 - y0));
        if (ImGui::BeginDragDropTarget()) {
            const ImGuiDragDropFlags flags = ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect;
            const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MIDIPAD_STEP", flags);
            const bool step = p != nullptr;
            if (!p)
                p = ImGui::AcceptDragDropPayload("MIDIPAD_CLIP", flags);
            if (p && static_cast<const int*>(p->Data)[0] == ch) {
                const float mid = (gx0 + gx1) * 0.5f;
                dl->AddRectFilled(ImVec2(mid - px(2), y0), ImVec2(mid + px(2), y1), T::kCyan, px(2));
                if (p->IsDelivery()) {
                    SessionAction drop{step ? SessionAction::Kind::StepDrop : SessionAction::Kind::ClipInsert, ch, g};
                    (step ? drop.fromSlot : drop.clip) = static_cast<const int*>(p->Data)[1];
                    action = drop;
                }
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::PopID();
    }
    // The CHAIN cell: the chain shown, its letter between two arrows (or the
    // wheel) that show another; a dot per chain (green: playing, cyan: shown,
    // grey: has steps); what comes after its last step. A click plays or
    // stops it; a right-click opens its menu.
    const float ex0 = at.x + px(12) + static_cast<float>(Engine::kChainSteps) * (stepW + gap), ex1 = ex0 + endW;
    const float cx = (ex0 + ex1) * 0.5f;
    ImGui::SetCursorScreenPos(ImVec2(ex0, y0));
    const bool cellClicked = ImGui::InvisibleButton("##chaincell", ImVec2(endW, y1 - y0));
    const bool endHovered = ImGui::IsItemHovered();
    // The letter left, the arrows stacked right of it, the dots and the then under them.
    const float letterX = ex0 + (endW - px(22)) * 0.5f, letterY = y0 + (y1 - y0) * 0.42f, arrowX = ex1 - px(14);
    if (cellClicked) {
        if (io.MousePos.x > arrowX - px(10))
            action = SessionAction{SessionAction::Kind::ChainShow, ch,
                                   (shownChain + (io.MousePos.y < letterY ? Engine::kChains - 1 : 1)) % Engine::kChains};
        else
            action = runs ? SessionAction{SessionAction::Kind::ChainStop, ch} : SessionAction{SessionAction::Kind::ChainGo, ch, 0};
    }
    if (endHovered && io.MouseWheel != 0.0f)
        action = SessionAction{SessionAction::Kind::ChainShow, ch, (shownChain + (io.MouseWheel > 0 ? Engine::kChains - 1 : 1)) % Engine::kChains};
    if (endHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        menuRequest_ = MenuRequest{MenuTarget{MenuTarget::Kind::Chain, ch, shownChain}, io.MousePos};
    ImGui::PopID();
    card(dl, ImVec2(ex0, y0), ImVec2(ex1, y1), runs ? T::kGreen : kScreenOff, [] {});
    if (runs || endHovered)
        dl->AddRect(ImVec2(ex0, y0), ImVec2(ex1, y1), runs ? T::kGreen : T::kControlBorder, px(gLook == 0 ? 6 : 4), px(runs ? 2.0f : 1.0f));
    text(dl, gBold, px(11), letterX, y0 + px(8), T::kDim, "CHAIN", H::Center, V::Middle);
    const ImU32 arrowColor = endHovered ? T::kCyan : alpha(T::kCyan, 0.6f);
    dl->AddTriangleFilled(ImVec2(arrowX - px(5), letterY - px(4)), ImVec2(arrowX + px(5), letterY - px(4)), ImVec2(arrowX, letterY - px(10)), arrowColor);
    dl->AddTriangleFilled(ImVec2(arrowX - px(5), letterY + px(4)), ImVec2(arrowX + px(5), letterY + px(4)), ImVec2(arrowX, letterY + px(10)), arrowColor);
    text(dl, gBold, px(22), letterX, letterY, chain.empty() ? T::kDim : T::kText, chainLetter(shownChain), H::Center, V::Middle);
    for (int n = 0; n < Engine::kChains; ++n) {
        const float dx = cx + (static_cast<float>(n) - 3.5f) * px(8);
        const bool plays = anyRuns && chains.playing == n;
        const ImU32 dot = plays ? T::kGreen : n == shownChain ? T::kCyan : !chains.list[static_cast<std::size_t>(n)].empty() ? T::kLabel
                                                                                                                         : IM_COL32(0x3C, 0x40, 0x46, 255);
        dl->AddCircleFilled(ImVec2(dx, y1 - px(17)), px(2.5f), dot);
    }
    {  // then: a round arrow (back to step 1), a square (stop) or another chain's letter
        const int then = chain.then;
        const float ty = y1 - px(7);
        const float tw = textWidth(gMedium, px(8.5f), "then"), tx = cx - (tw + px(13)) * 0.5f;  // the word and its icon, centred
        const float ix = tx + tw + px(8);
        text(dl, gMedium, px(11), tx, ty, T::kDim, "then", H::Left, V::Middle);
        if (then == Engine::kThenLoop) {
            dl->PathArcTo(ImVec2(ix, ty), px(4.5f), 0.7f, 5.8f, 16);
            dl->PathStroke(T::kLabel, px(1.5f));
            const ImVec2 tip(ix + px(4.5f) * std::cos(0.7f), ty + px(4.5f) * std::sin(0.7f));
            dl->AddTriangleFilled(ImVec2(tip.x - px(3), tip.y - px(1)), ImVec2(tip.x + px(2.5f), tip.y - px(2)), ImVec2(tip.x, tip.y + px(3)), T::kLabel);
        } else if (then == Engine::kThenStop) {
            dl->AddRectFilled(ImVec2(ix - px(3.5f), ty - px(3.5f)), ImVec2(ix + px(3.5f), ty + px(3.5f)), T::kLabel, px(1));
        } else {
            text(dl, gBold, px(11), ix, ty, T::kCyan, chainLetter(then), H::Center, V::Middle);
        }
    }
    if (cursor == Engine::kChainSteps)
        sessionCursorBox_ = {ImVec2(ex0, y0), ImVec2(ex1, y1)};
    if (cursor == Engine::kChainSteps)
        dl->AddRect(ImVec2(ex0 - px(3), y0 - px(3)), ImVec2(ex1 + px(3), y1 + px(3)), T::kCyan, px(8), px(2.5f));
    return action;
}

// --- The song screen ---------------------------------------------------------

// The beat under `x`, on a timeline from `x0` with bars `barW` wide: on the
// beats where they are wide enough (Shift: always), else on the bars.
static int snappedBeat(float x, float x0, float barW, int beatsPerBar, int bars) {
    beatsPerBar = std::max(beatsPerBar, 1);
    const float beatW = barW / static_cast<float>(beatsPerBar);
    const int unit = ImGui::GetIO().KeyShift || beatW >= px(5) ? 1 : beatsPerBar;
    const int beat = static_cast<int>(std::floor((x - x0) / (beatW * static_cast<float>(unit)))) * unit;
    return std::clamp(beat, 0, std::max(bars * beatsPerBar - unit, 0));
}

// The beat nearest `x` on such a timeline, on the same grid: where a right edge dragged there ends.
static int snappedEnd(float x, float x0, float barW, int beatsPerBar) {
    beatsPerBar = std::max(beatsPerBar, 1);
    const float beatW = barW / static_cast<float>(beatsPerBar);
    const int unit = ImGui::GetIO().KeyShift || beatW >= px(5) ? 1 : beatsPerBar;
    return static_cast<int>(std::lround((x - x0) / (beatW * static_cast<float>(unit)))) * unit;
}

// An item's right edge dragged to `x` (from `x0`, bars `barW` wide; it starts `start` bars in):
// a silence's beats (BeatsTo), or a clip's or chain's repeats (RepeatsTo) on its length `once` (in bars).
static std::optional<PerformanceView::SongAction> edgeDragged(const midipad::SongItem& it, int row, int col, int item, double start, double once,
                                                              float x, float x0, float barW, int beatsPerBar) {
    using A = PerformanceView::SongAction;
    const int bpb = std::max(beatsPerBar, 1);
    if (it.kind == midipad::SongItem::Kind::Rest) {
        const int beats = std::clamp(snappedEnd(x, x0, barW, bpb) - static_cast<int>(std::lround(start * bpb)), 1, midipad::kMaxRestBeats);
        ImGui::SetTooltip("%s", PerformanceView::restText(beats, bpb).c_str());
        if (beats != it.beats)
            return A{A::Kind::BeatsTo, row, col, item, beats};
        return std::nullopt;
    }
    if (once <= 0)
        return std::nullopt;
    const int repeats = std::clamp(static_cast<int>(std::lround(((x - x0) / barW - start) / once)), 1, midipad::kMaxSongRepeats);
    ImGui::SetTooltip("\xC3\x97%d", repeats);
    if (repeats != it.repeats)
        return A{A::Kind::RepeatsTo, row, col, item, repeats};
    return std::nullopt;
}

// "bar 3", or "bar 3.2" on its second beat.
static std::string barBeatText(int beat, int beatsPerBar) {
    beatsPerBar = std::max(beatsPerBar, 1);
    const int b = beat / beatsPerBar, rest = beat % beatsPerBar;
    return "bar " + std::to_string(b + 1) + (rest > 0 ? "." + std::to_string(rest + 1) : "");
}

double PerformanceView::songItemBeats(const LiveState& live, int channel, const midipad::SongItem& item, bool* open) {
    const auto c = static_cast<std::size_t>(std::clamp(channel, 0, kChannelCount - 1));
    const auto i = static_cast<std::size_t>(std::clamp(item.index, 0, Engine::kChains - 1));
    const bool chain = item.kind == midipad::SongItem::Kind::Chain;
    if (open)
        *open = chain && ((live.chainOpen[c] >> i) & 1u);
    if (item.kind == midipad::SongItem::Kind::Rest)
        return std::clamp(item.beats, 1, midipad::kMaxRestBeats);
    const double one = chain ? live.chainBeats[c][i] : live.clipBeats[c][std::min<std::size_t>(i, Engine::kClipSlots - 1)];
    return one * std::clamp(item.repeats, 1, midipad::kMaxSongRepeats);
}

// Where each item of a channel's cell starts, in bars into the section.
std::vector<double> PerformanceView::songItemBars(const LiveState& live, int channel, const std::vector<midipad::SongItem>& items) {
    auto starts = midipad::songItemStarts(items, live.beatsPerBar, [&](const midipad::SongItem& it) { return songItemBeats(live, channel, it); });
    for (double& v : starts)
        v /= std::max(live.beatsPerBar, 1);
    return starts;
}

std::string PerformanceView::restText(int beats, int beatsPerBar) {
    beatsPerBar = std::max(beatsPerBar, 1);
    const int bars = beats / beatsPerBar, rest = beats % beatsPerBar;
    std::string s;
    if (bars > 0)
        s = std::to_string(bars) + (bars == 1 ? " bar" : " bars");
    if (rest > 0)
        s += (s.empty() ? "" : " ") + std::to_string(rest) + (rest == 1 ? " beat" : " beats");
    return s;
}

int PerformanceView::songSectionBars(const LiveState& live, const midipad::SongSection& section) {
    return midipad::sectionBarsOf(section, live.beatsPerBar,
                                  [&live](int channel, const midipad::SongItem& item) { return songItemBeats(live, channel, item); });
}

std::vector<int> PerformanceView::songChannels(const LiveState& live, const Song& song) {
    std::vector<int> out;
    for (int ch = 0; ch < kChannelCount; ++ch) {
        const auto c = static_cast<std::size_t>(ch);
        bool used = std::any_of(live.clipBeats[c].begin(), live.clipBeats[c].end(), [](double b) { return b > 0; }) ||
                    std::any_of(live.chains[c].list.begin(), live.chains[c].list.end(), [](const LiveState::Chain& k) { return !k.empty(); });
        for (const SongSection& sec : song.sections)
            used = used || !sec.cells[c].empty();
        if (used)
            out.push_back(ch);
    }
    return out;
}

std::optional<PerformanceView::SongAction> PerformanceView::drawSong(const LiveState& live, const midipad::Song& song, const SongCursor& cursor) {
    using midipad::SongItem;
    using midipad::SongSection;
    gMedium = fonts_.medium ? fonts_.medium : ImGui::GetFont();
    gBold = fonts_.bold ? fonts_.bold : gMedium;
    gCondensed = fonts_.condensed ? fonts_.condensed : gBold;
    time_ = ImGui::GetTime();
    std::optional<SongAction> action;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x, height = ImGui::GetContentRegionAvail().y;
    constexpr int kColumns = 8;
    // Sections have no colour of their own: only the channels do.
    constexpr ImU32 kSectionGrey = IM_COL32(0x78, 0x82, 0x96, 255);
    const int sections = static_cast<int>(song.sections.size());
    const double bar = std::max(live.beatsPerBar, 1);
    // The channels in use, eight at a time, each column and lane its usual size.
    const std::vector<int> shown = songChannels(live, song);
    const int shownCount = static_cast<int>(shown.size());
    if (cursor.col >= 0)
        if (const auto it = std::find(shown.begin(), shown.end(), cursor.col); it != shown.end())
            songFirst_ = static_cast<int>(it - shown.begin()) / kColumns * kColumns;
    songFirst_ = std::clamp(songFirst_, 0, std::max(0, (shownCount - 1) / kColumns * kColumns));
    const int count = std::min(kColumns, shownCount - songFirst_);
    auto channelAt = [&](int k) { return shown[static_cast<std::size_t>(songFirst_ + k)]; };
    // Where each section starts, in bars, and the whole song's length.
    std::vector<int> barsOf(static_cast<std::size_t>(sections)), startOf(static_cast<std::size_t>(sections) + 1, 0);
    auto repeatsOf = [&](int s) { return std::clamp(song.sections[static_cast<std::size_t>(s)].repeats, 1, midipad::kMaxSectionRepeats); };
    for (int s = 0; s < sections; ++s) {
        barsOf[static_cast<std::size_t>(s)] = songSectionBars(live, song.sections[static_cast<std::size_t>(s)]);
        startOf[static_cast<std::size_t>(s) + 1] = startOf[static_cast<std::size_t>(s)] + barsOf[static_cast<std::size_t>(s)] * repeatsOf(s);  // each time it plays
    }
    const int totalBars = std::max(startOf.back(), 1);
    const double secondsPerBar = bar * 60.0 / std::max(live.tempo, 1.0);
    auto clock = [](double seconds) {
        const int s = static_cast<int>(std::lround(std::max(seconds, 0.0)));
        char buf[16];
        std::snprintf(buf, sizeof buf, "%d:%02d", s / 60, s % 60);
        return std::string(buf);
    };
    const bool playing = live.song.playing && live.song.section >= 0 && live.song.section < sections;
    const double playBars = playing ? startOf[static_cast<std::size_t>(live.song.section)] +
                                          static_cast<double>(live.song.pass * barsOf[static_cast<std::size_t>(live.song.section)]) + std::max(live.song.beat, 0.0) / bar
                                    : 0.0;
    auto itemLabel = [&](int ch, const SongItem& it) {
        if (it.kind == SongItem::Kind::Rest)
            return "Silence  " + restText(it.beats, live.beatsPerBar);
        if (it.kind == SongItem::Kind::Clip)
            return clipLabel(ch, it.index);
        const std::string& name = chainNames_[static_cast<std::size_t>(ch)][static_cast<std::size_t>(it.index)];
        return "Chain " + chainLetter(it.index) + (name.empty() ? "" : " " + name);
    };

    // --- The whole song, at scale ---
    // As high as its lanes; with the grid folded, everything the grid leaves,
    // its lanes taller.
    const float editorH = px(172), foldedGridH = px(32) + px(10), rulerH = px(16);
    const float laneH = songGridFolded_ ? std::clamp((height - editorH - foldedGridH - px(12) - px(80) - rulerH - px(12)) / static_cast<float>(std::max(count, 1)) - px(2),
                                                     px(16), px(60))
                                        : px(16);
    const float topH = songGridFolded_ ? height - editorH - foldedGridH - px(12)
                                       : px(80) + rulerH + static_cast<float>(std::max(count, 1)) * (laneH + px(2)) + px(12);
    if (gLook) {
        frame(dl, origin, ImVec2(origin.x + width, origin.y + topH), px(38), gLook == 1 ? kNeon : kSongScreen);
    } else {
        dl->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + topH), T::kPanel, px(8));
        dl->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + px(38)), T::kPanelHeader, px(8), ImDrawFlags_RoundCornersTop);
        dl->AddRect(origin, ImVec2(origin.x + width, origin.y + topH), T::kBorder, px(8), px(1));
    }
    // The song at scale on a card (a screen in a phosphor look).
    card(dl, ImVec2(origin.x + px(8), origin.y + px(38)), ImVec2(origin.x + width - px(8), origin.y + topH - px(6)), kSongScreen, [] {});
    const float hy = origin.y + px(19);
    text(dl, gBold, px(16.5f), origin.x + px(12), hy, T::kText, "SONG", H::Left, V::Middle);
    std::string summary = std::to_string(sections) + (sections == 1 ? " section" : " sections") + "  \xC2\xB7  " + std::to_string(startOf.back()) +
                          " bars  \xC2\xB7  " + clock(startOf.back() * secondsPerBar);
    text(dl, gMedium, px(15.75f), origin.x + px(72), hy, T::kDim, summary, H::Left, V::Middle);
    // Loop the section (Play and Stop are the top bar's).
    const float lw = px(160), by0 = origin.y + px(5), by1 = origin.y + px(33);
    const float loopX = origin.x + width - px(10) - lw;
    ImGui::PushID("song");
    ImGui::SetCursorScreenPos(ImVec2(loopX, by0));
    // A part looped (dragged on the ruler): the button says which bars, a click ends it.
    const bool ranged = songLoopFrom_ >= 0 && songLoopTo_ > songLoopFrom_;
    if (ImGui::InvisibleButton("##loop", ImVec2(lw, by1 - by0)))
        action = ranged ? SongAction{SongAction::Kind::LoopRange, -1, -1, 0, -1} : SongAction{SongAction::Kind::Loop, 0, -1, 0, live.song.loop ? 0 : 1};
    ImGui::SetItemTooltip(ranged ? "The part looped; a click ends the loop" : "The section playing plays again and again");
    const bool loopLit = ranged || live.song.loop;
    dl->AddRectFilled(ImVec2(loopX, by0), ImVec2(loopX + lw, by1), loopLit ? alpha(T::kCyan, 0.2f) : T::kControl, px(5));
    dl->AddRect(ImVec2(loopX, by0), ImVec2(loopX + lw, by1), loopLit ? T::kCyan : T::kBorder, px(5), px(1));
    auto loopAt = [&](int b) { return std::to_string(b / static_cast<int>(bar) + 1) + "." + std::to_string(b % static_cast<int>(bar) + 1); };
    const std::string loopText = ranged ? "LOOP " + loopAt(songLoopFrom_) + "\xE2\x80\x93" + loopAt(songLoopTo_) : std::string("LOOP SECTION");
    text(dl, gBold, px(14.25f), loopX + lw * 0.5f, hy, loopLit ? T::kText : T::kLabel, loopText, H::Center, V::Middle);
    // Loop the song: after its last section, its first again.
    const float songX = loopX - px(8) - lw;
    ImGui::SetCursorScreenPos(ImVec2(songX, by0));
    if (ImGui::InvisibleButton("##loopsong", ImVec2(lw, by1 - by0)))
        action = SongAction{SongAction::Kind::LoopSong, 0, -1, 0, song.loop ? 0 : 1};
    ImGui::SetItemTooltip("After its last section, the song plays again from its first");
    dl->AddRectFilled(ImVec2(songX, by0), ImVec2(songX + lw, by1), song.loop ? alpha(T::kCyan, 0.2f) : T::kControl, px(5));
    dl->AddRect(ImVec2(songX, by0), ImVec2(songX + lw, by1), song.loop ? T::kCyan : T::kBorder, px(5), px(1));
    text(dl, gBold, px(14.25f), songX + lw * 0.5f, hy, song.loop ? T::kText : T::kLabel, "LOOP SONG", H::Center, V::Middle);
    // Follow: the rows keep the section playing in view.
    const float fw = px(96), followX = songX - px(8) - fw;
    ImGui::SetCursorScreenPos(ImVec2(followX, by0));
    if (ImGui::InvisibleButton("##follow", ImVec2(fw, by1 - by0)))
        songFollow_ = !songFollow_;
    ImGui::SetItemTooltip("The rows follow the section playing");
    dl->AddRectFilled(ImVec2(followX, by0), ImVec2(followX + fw, by1), songFollow_ ? alpha(T::kGreen, 0.18f) : T::kControl, px(5));
    dl->AddRect(ImVec2(followX, by0), ImVec2(followX + fw, by1), songFollow_ ? T::kGreen : T::kBorder, px(5), px(1));
    text(dl, gBold, px(14.25f), followX + fw * 0.5f, hy, songFollow_ ? T::kGreen : T::kLabel, "FOLLOW", H::Center, V::Middle);
    if (playing) {
        const SongSection& sec = song.sections[static_cast<std::size_t>(live.song.section)];
        std::string state = (sec.name.empty() ? "SECTION " + std::to_string(live.song.section + 1) : sec.name);
        if (live.song.beat < 0)
            state += "  \xC2\xB7  on the next bar";
        else
            state += "  \xC2\xB7  bar " + std::to_string(static_cast<int>(live.song.beat / bar) + 1) + " of " +
                     std::to_string(barsOf[static_cast<std::size_t>(live.song.section)]) +
                     (repeatsOf(live.song.section) > 1 ? "  \xC2\xB7  " + std::to_string(live.song.pass + 1) + "/" + std::to_string(repeatsOf(live.song.section)) : "");
        state += "  \xC2\xB7  " + clock(playBars * secondsPerBar) + " / " + clock(startOf.back() * secondsPerBar);
        text(dl, gMedium, px(15.75f), followX - px(10), hy, T::kGreen, fit(gMedium, px(15.75f), state, followX - px(20) - (origin.x + px(72) + textWidth(gMedium, px(15.75f), summary))), H::Right, V::Middle);
    }
    // The sections, at scale; a lane per channel shown, where it plays.
    const float sx0 = origin.x + px(100), sx1 = origin.x + width - px(12), ry0 = origin.y + px(43), sy0 = ry0 + rulerH + px(2), sy1 = sy0 + px(28);
    auto xOf = [&](double bars) { return sx0 + static_cast<float>(bars / totalBars) * (sx1 - sx0); };
    for (int s = 0; s < sections; ++s) {
        const SongSection& sec = song.sections[static_cast<std::size_t>(s)];
        const ImVec2 a(xOf(startOf[static_cast<std::size_t>(s)]) + px(1), sy0), b(xOf(startOf[static_cast<std::size_t>(s) + 1]) - px(1), sy1);
        const bool now = playing && live.song.section == s;
        dl->AddRectFilled(a, b, IM_COL32(0x2A, 0x2D, 0x33, 255), px(4));
        dl->AddRect(a, b, now ? T::kGreen : s == cursor.row ? T::kCyan : IM_COL32(0x4A, 0x4F, 0x57, 255), px(4), px(now || s == cursor.row ? 2.0f : 1.0f));
        const std::string name = sec.name.empty() ? "SECTION " + std::to_string(s + 1) : sec.name;
        const std::string times = repeatsOf(s) > 1 ? " \xC3\x97" + std::to_string(repeatsOf(s)) : std::string();
        // Played several times: a line where each time starts again.
        for (int k = 1; k < repeatsOf(s); ++k) {
            const float rx = xOf(startOf[static_cast<std::size_t>(s)] + static_cast<double>(k * barsOf[static_cast<std::size_t>(s)]));
            dl->AddLine(ImVec2(rx, sy0 + px(4)), ImVec2(rx, sy1 - px(4)), IM_COL32(0x6A, 0x70, 0x78, 255), px(1));
        }
        const std::string label = fitFirst(gBold, px(13.5f), {name + "  " + std::to_string(barsOf[static_cast<std::size_t>(s)]) + times, name + times, name, std::to_string(s + 1)},
                                           b.x - a.x - px(8));
        if (textWidth(gBold, px(13.5f), label) <= b.x - a.x - px(8))
            text(dl, gBold, px(13.5f), a.x + px(5), (sy0 + sy1) * 0.5f, T::kText, label, H::Left, V::Middle);
        if (ImGui::IsMouseHoveringRect(a, b) && label != name + "  " + std::to_string(barsOf[static_cast<std::size_t>(s)]) + times)
            ImGui::SetTooltip("%s  \xC2\xB7  %d bars%s", name.c_str(), barsOf[static_cast<std::size_t>(s)], times.c_str());
        ImGui::PushID(s);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton("##sec", ImVec2(std::max(b.x - a.x, 1.0f), sy1 - sy0)))
            action = SongAction{SongAction::Kind::Cursor, s, -1};
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            action = SongAction{SongAction::Kind::Play, s};
        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))  // its menu, as on its row
            menuRequest_ = MenuRequest{MenuTarget{MenuTarget::Kind::Section, 0, s}, io.MousePos};
        // Its right edge dragged: its length, on the scale it had when grabbed.
        const bool onEdge = io.MousePos.x >= b.x - px(5);
        if (ImGui::IsItemHovered() && onEdge && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (ImGui::IsItemActivated()) {
            secEdge_ = onEdge ? s : -1;
            secEdgeBars_ = barsOf[static_cast<std::size_t>(s)];
            secEdgeX_ = io.MousePos.x;
            secEdgePerBar_ = std::max((sx1 - sx0) / static_cast<float>(totalBars), 1.0f) * static_cast<float>(repeatsOf(s));  // a bar: each time it plays
        }
        if (ImGui::IsItemActive() && secEdge_ == s) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            const int target = std::clamp(secEdgeBars_ + static_cast<int>(std::lround((io.MousePos.x - secEdgeX_) / secEdgePerBar_)), 1, midipad::kMaxSectionBars);
            ImGui::SetTooltip("%s: %d %s", sec.name.empty() ? ("SECTION " + std::to_string(s + 1)).c_str() : sec.name.c_str(), target, target == 1 ? "bar" : "bars");
            if (target != barsOf[static_cast<std::size_t>(s)])
                action = SongAction{SongAction::Kind::Bars, s, -1, 0, target - barsOf[static_cast<std::size_t>(s)]};
        }
        ImGui::PopID();
    }
    // The bars along the top. A click sets where Play starts (a right-click: back
    // to the cursor's section); a drag loops what it covers, by the beat; the
    // loop's edges are dragged to stretch or shrink it, on either side.
    {
        dl->AddRectFilled(ImVec2(sx0, ry0), ImVec2(sx1, ry0 + rulerH), IM_COL32(0x19, 0x1A, 0x1D, 255), px(3));
        const float perBar = (sx1 - sx0) / static_cast<float>(totalBars);
        int every = 1;
        while (static_cast<float>(every) * perBar < px(30))
            every *= 2;
        for (int b2 = 0; b2 < totalBars; b2 += every) {
            const float x = xOf(b2);
            dl->AddLine(ImVec2(x, ry0 + px(8)), ImVec2(x, ry0 + rulerH), IM_COL32(0x8A, 0x90, 0x98, 255), px(1));
            text(dl, gMedium, px(10.5f), x + px(3), ry0 + px(7), T::kLabel, std::to_string(b2 + 1), H::Left, V::Middle);
        }
        const int totalBeats = totalBars * static_cast<int>(bar);
        auto beatAtX = [&](float mx) {
            return std::clamp(static_cast<int>(std::lround(static_cast<double>((mx - sx0) / std::max(sx1 - sx0, 1.0f)) * totalBeats)), 0, totalBeats);
        };
        auto xOfBeat = [&](double b) { return xOf(b / bar); };
        const bool looped = songLoopFrom_ >= 0 && songLoopTo_ > songLoopFrom_;
        const float la = looped ? xOfBeat(songLoopFrom_) : 0.0f, lb = looped ? xOfBeat(songLoopTo_) : 0.0f;
        const float mx = io.MousePos.x;
        ImGui::SetCursorScreenPos(ImVec2(sx0 - px(4), ry0));
        ImGui::InvisibleButton("##ruler", ImVec2(std::max(sx1 - sx0, 1.0f) + px(8), rulerH), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        // Its edges: grabbed a little either side; inside it, the whole loop moves.
        const float edge = px(8);
        const bool overStart = looped && std::abs(mx - la) <= edge && (std::abs(mx - la) <= std::abs(mx - lb) || lb - la < edge * 2);
        const bool overEnd = looped && !overStart && std::abs(mx - lb) <= edge;
        const bool overInside = looped && !overStart && !overEnd && mx > la && mx < lb;
        if (ImGui::IsItemHovered() && (overStart || overEnd))
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        else if (ImGui::IsItemHovered() && overInside)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        else
            ImGui::SetItemTooltip("Bars: where Play starts, and the loop");
        if (ImGui::IsItemActivated() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            rulerGrab_ = overEnd ? 2 : overStart ? 1 : overInside ? 3 : 0;  // 0: a new loop (or a click), 1: its start, 2: its end, 3: all of it
            rulerGrabX_ = mx;
        }
        int from = songLoopFrom_, to = songLoopTo_;  // the loop shown: as it is, or as dragged (on release too)
        const bool dragged = rulerGrab_ >= 0 && std::abs(mx - rulerGrabX_) > px(3);
        const bool grabbing = ImGui::IsItemActive() || ImGui::IsItemDeactivated();
        if (grabbing && rulerGrab_ >= 0 && (dragged || rulerGrab_ == 1 || rulerGrab_ == 2)) {
            ImGui::SetMouseCursor(rulerGrab_ == 3 ? ImGuiMouseCursor_Hand : ImGuiMouseCursor_ResizeEW);
            const int at = beatAtX(mx);
            if (rulerGrab_ == 0) {
                from = std::min(beatAtX(rulerGrabX_), at);
                to = std::max(std::max(beatAtX(rulerGrabX_), at), from + 1);
            } else if (rulerGrab_ == 1) {
                from = std::min(at, songLoopTo_ - 1);
            } else if (rulerGrab_ == 2) {
                to = std::max(at, songLoopFrom_ + 1);
            } else {  // moved, its length kept, inside the song
                const int length = songLoopTo_ - songLoopFrom_;
                from = std::clamp(songLoopFrom_ + at - beatAtX(rulerGrabX_), 0, std::max(totalBeats - length, 0));
                to = from + length;
            }
            auto barBeat = [&](int b) { return std::to_string(b / static_cast<int>(bar) + 1) + "." + std::to_string(b % static_cast<int>(bar) + 1); };
            ImGui::SetTooltip("Loop %s \xE2\x86\x92 %s  (%d beats)", barBeat(from).c_str(), barBeat(to).c_str(), to - from);
        }
        if (ImGui::IsItemDeactivated() && rulerGrab_ >= 0) {
            if ((rulerGrab_ > 0 && (dragged || rulerGrab_ != 3)) || (rulerGrab_ == 0 && dragged))
                action = SongAction{SongAction::Kind::LoopRange, from, -1, 0, to};
            else
                action = SongAction{SongAction::Kind::StartAt, 0, -1, 0,
                                    std::clamp(static_cast<int>((rulerGrabX_ - sx0) / std::max(perBar, 0.01f)), 0, totalBars - 1)};
            rulerGrab_ = -1;
        }
        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            action = SongAction{SongAction::Kind::StartAt, 0, -1, 0, -1};
        if (from >= 0 && to > from) {  // the loop: a band on the bars, its edges as handles, a tint over the lanes (below)
            const float a2 = xOfBeat(from), b2 = xOfBeat(to);
            dl->AddRectFilled(ImVec2(a2, ry0 + px(1)), ImVec2(b2, ry0 + rulerH - px(1)), alpha(T::kCyan, 0.28f), px(3));
            dl->AddRect(ImVec2(a2, ry0 + px(1)), ImVec2(b2, ry0 + rulerH - px(1)), T::kCyan, px(3), px(1.2f));
            for (int k = 0; k < 2; ++k) {  // its handles: bright under the mouse or held
                const float hx = k == 0 ? a2 : b2;
                const bool hot = (k == 0 ? overStart : overEnd) || rulerGrab_ == k + 1;
                dl->AddRectFilled(ImVec2(hx - px(3), ry0 - px(2)), ImVec2(hx + px(3), ry0 + rulerH + px(2)), hot ? T::kText : T::kCyan, px(2));
                for (int g = -1; g <= 1; ++g)
                    dl->AddLine(ImVec2(hx - px(1.5f), ry0 + rulerH * 0.5f + static_cast<float>(g) * px(3)),
                                ImVec2(hx + px(1.5f), ry0 + rulerH * 0.5f + static_cast<float>(g) * px(3)), IM_COL32(0x16, 0x18, 0x1A, 255), px(1));
            }
            songLoopShownA_ = a2;
            songLoopShownB_ = b2;
        } else {
            songLoopShownA_ = songLoopShownB_ = -1;
        }
        if (songStartBar_ >= 0 && songStartBar_ < totalBars) {  // where Play starts
            const float x = xOf(songStartBar_);
            dl->AddTriangleFilled(ImVec2(x - px(6), ry0), ImVec2(x + px(6), ry0), ImVec2(x, ry0 + px(9)), T::kGreen);
        }
    }
    // Under the sections, the ones the rows below show (when they do not all fit).
    if (!songGridFolded_ && songVisible_ > 0 && songVisible_ < sections + 1 && sections > 0) {
        const int first = std::clamp(songScroll_, 0, sections - 1), last = std::clamp(songScroll_ + songVisible_ - 1, first, sections - 1);
        dl->AddRectFilled(ImVec2(xOf(startOf[static_cast<std::size_t>(first)]) + px(1), sy1 + px(1)),
                          ImVec2(xOf(startOf[static_cast<std::size_t>(last) + 1]) - px(1), sy1 + px(4)), alpha(T::kCyan, 0.8f), px(2));
    }
    const float ly0 = sy1 + px(7);
    for (int k = 0; k < count; ++k) {
        const int ch = channelAt(k);
        const auto c = static_cast<std::size_t>(ch);
        const float y = ly0 + static_cast<float>(k) * (laneH + px(2));
        const ImU32 chColor = channelColor(ch);
        {  // a click on a lane: that channel's cell in the section there
            ImGui::PushID(7000 + ch);
            ImGui::SetCursorScreenPos(ImVec2(sx0, y));
            if (ImGui::InvisibleButton("##lane", ImVec2(std::max(sx1 - sx0, 1.0f), laneH)) && sections > 0) {
                const double at = static_cast<double>((io.MousePos.x - sx0) / std::max(sx1 - sx0, 1.0f)) * totalBars;
                int s2 = 0;
                while (s2 + 1 < sections && startOf[static_cast<std::size_t>(s2) + 1] <= at)
                    ++s2;
                action = SongAction{SongAction::Kind::Cursor, s2, ch};
            }
            ImGui::PopID();
        }
        text(dl, gBold, px(12.5f), origin.x + px(12), y + laneH * 0.5f, chColor, fit(gBold, px(12.5f), channelTitle(ch), px(84)), H::Left, V::Middle);
        dl->AddRectFilled(ImVec2(sx0, y), ImVec2(sx1, y + laneH), IM_COL32(0, 0, 0, 70), px(2));
        for (int s = 0; s < sections; ++s)
          for (int pass = 0; pass < repeatsOf(s); ++pass) {  // each time it plays
            const auto& items = song.sections[static_cast<std::size_t>(s)].cells[c];
            const double from = startOf[static_cast<std::size_t>(s)] + static_cast<double>(pass * barsOf[static_cast<std::size_t>(s)]);
            const double end = from + barsOf[static_cast<std::size_t>(s)];
            const auto st = songItemBars(live, ch, items);
            for (std::size_t i = 0; i < items.size(); ++i) {
                if (items[i].kind == SongItem::Kind::Rest)
                    continue;  // a silence: nothing plays
                bool open = false;
                const double at = from + st[i];
                const double next = i + 1 < items.size() ? from + st[i + 1] : end;
                const double played = std::min(at + songItemBeats(live, ch, items[i], &open) / bar, std::min(next, end));
                const ImU32 col = chColor;  // clips and chains alike
                if (played > at)
                    dl->AddRectFilled(ImVec2(xOf(at) + px(0.5f), y), ImVec2(std::max(xOf(played) - px(0.5f), xOf(at) + px(2)), y + laneH), alpha(col, 0.85f), px(2));
                if ((items[i].loop || open) && next > played)  // on until the next item: hollow
                    dl->AddRect(ImVec2(xOf(played), y + px(0.5f)), ImVec2(xOf(std::min(next, end)) - px(0.5f), y + laneH - px(0.5f)), alpha(col, 0.6f), px(2), px(1));
            }
        }
    }
    if (songLoopShownA_ >= 0)  // the part looped, over the lanes
        dl->AddRectFilled(ImVec2(songLoopShownA_, sy0), ImVec2(songLoopShownB_, ly0 + static_cast<float>(std::max(count, 1)) * (laneH + px(2))), alpha(T::kCyan, 0.08f));
    if (playing) {
        const float x = xOf(playBars);
        dl->AddLine(ImVec2(x, sy0 - px(3)), ImVec2(x, ly0 + static_cast<float>(std::max(count, 1)) * (laneH + px(2))), T::kGreen, px(1.6f));
        dl->AddTriangleFilled(ImVec2(x - px(5), sy0 - px(6)), ImVec2(x + px(5), sy0 - px(6)), ImVec2(x, sy0), T::kGreen);
    }

    // --- The sections, a row each; a column per channel ---
    const float gy0 = origin.y + topH + px(6), gy1 = songGridFolded_ ? gy0 + foldedGridH : origin.y + height - editorH - px(6);
    const float nameW = px(132), headH = px(32), chipH = 0.0f, rowH = px(48), gap = px(5);
    if (gLook) {
        frame(dl, ImVec2(origin.x, gy0), ImVec2(origin.x + width, gy1), headH, gLook == 1 ? kNeon : kSongScreen);
    } else {
        dl->AddRectFilled(ImVec2(origin.x, gy0), ImVec2(origin.x + width, gy1), T::kPanel, px(8));
        dl->AddRectFilled(ImVec2(origin.x, gy0), ImVec2(origin.x + width, gy0 + headH), T::kPanelHeader, px(8), ImDrawFlags_RoundCornersTop);
        dl->AddRect(ImVec2(origin.x, gy0), ImVec2(origin.x + width, gy1), T::kBorder, px(8), px(1));
    }
    // Right of the sections' names, the times each plays in a row; then the channels.
    const float timesW = px(46), tx0 = origin.x + px(8) + nameW + gap;
    const float cx0 = tx0 + timesW + gap, colW = (origin.x + width - px(8) - cx0 - gap * (kColumns - 1)) / kColumns;
    text(dl, gBold, px(11), tx0 + timesW * 0.5f, gy0 + px(18), T::kDim, "TIMES", H::Center, V::Middle);
    for (int k = 0; k < count; ++k) {
        const int ch = channelAt(k);
        const float x = cx0 + static_cast<float>(k) * (colW + gap);
        text(dl, gBold, px(15), x + px(4), gy0 + px(18), channelColor(ch), fit(gBold, px(15), channelTitle(ch), colW - px(34)), H::Left, V::Middle);
        // Its header: a double-click renames the channel, a right-click opens its menu.
        ImGui::PushID(ch);
        // Right of its name, the button opening the palette of its clips and chains.
        const ImVec2 pa(x + colW - px(24), gy0 + px(9)), pb(x + colW - px(6), gy0 + px(27));
        ImGui::SetCursorScreenPos(pa);
        if (ImGui::InvisibleButton("##palettebutton", ImVec2(pb.x - pa.x, pb.y - pa.y)))
            paletteChannel_ = paletteChannel_ == ch ? -1 : ch;
        const bool open = paletteChannel_ == ch;
        dl->AddRectFilled(pa, pb, alpha(channelColor(ch), open ? 0.45f : ImGui::IsItemHovered() ? 0.3f : 0.15f), px(4));
        const float tx = (pa.x + pb.x) * 0.5f, ty = (pa.y + pb.y) * 0.5f;
        if (open)
            dl->AddTriangleFilled(ImVec2(tx - px(4), ty + px(2)), ImVec2(tx + px(4), ty + px(2)), ImVec2(tx, ty - px(3)), T::kText);
        else
            dl->AddTriangleFilled(ImVec2(tx - px(4), ty - px(2)), ImVec2(tx + px(4), ty - px(2)), ImVec2(tx, ty + px(3)), T::kText);
        ImGui::SetItemTooltip("Clips and chains of %s", channelTitle(ch).c_str());
        ImGui::SetCursorScreenPos(ImVec2(x, gy0));
        ImGui::InvisibleButton("##songhead", ImVec2(colW, headH));
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            renameRequest_ = ch;
        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            menuRequest_ = MenuRequest{MenuTarget{MenuTarget::Kind::Channel, ch, 1}, ImGui::GetIO().MousePos};
        ImGui::PopID();
    }
    {  // the rows folded away (the song at scale then takes their room), or shown again
        const ImVec2 fa(origin.x + px(10), gy0 + px(7)), fb(fa.x + px(22), fa.y + px(22));
        ImGui::SetCursorScreenPos(fa);
        if (ImGui::InvisibleButton("##foldgrid", ImVec2(fb.x - fa.x, fb.y - fa.y)))
            songGridFolded_ = !songGridFolded_;
        const bool hov = ImGui::IsItemHovered();
        ImGui::SetItemTooltip(songGridFolded_ ? "Show the sections' rows" : "Fold the sections' rows: the song at scale gets their room");
        dl->AddRectFilled(fa, fb, hov ? T::kControlBorder : T::kControl, px(4));
        const float tx = (fa.x + fb.x) * 0.5f, ty = (fa.y + fb.y) * 0.5f;
        if (songGridFolded_)
            dl->AddTriangleFilled(ImVec2(tx - px(4), ty - px(2)), ImVec2(tx + px(4), ty - px(2)), ImVec2(tx, ty + px(3)), T::kText);
        else
            dl->AddTriangleFilled(ImVec2(tx - px(4), ty + px(2)), ImVec2(tx + px(4), ty + px(2)), ImVec2(tx, ty - px(3)), T::kText);
    }
    if (shownCount > kColumns) {  // more than eight: the other page's channels
        const int otherFirst = songFirst_ == 0 ? kColumns : 0, otherLast = songFirst_ == 0 ? shownCount - 1 : kColumns - 1;
        const std::string range = std::to_string(shown[static_cast<std::size_t>(otherFirst)] + 1) + "\xE2\x80\x93" +
                                  std::to_string(shown[static_cast<std::size_t>(otherLast)] + 1);
        const std::string other = songFirst_ == 0 ? "Channels " + range + " \xE2\x80\xBA" : "\xE2\x80\xB9 Channels " + range;
        const float tw = textWidth(gMedium, px(14.25f), other);
        const ImVec2 a(origin.x + px(38), gy0 + px(7));
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton("##page", ImVec2(tw + px(6), px(22))))
            action = SongAction{SongAction::Kind::Cursor, std::max(cursor.row, 0), shown[static_cast<std::size_t>(otherFirst)]};
        text(dl, gMedium, px(14.25f), a.x, gy0 + px(18), ImGui::IsItemHovered() ? T::kText : T::kDim, other, H::Left, V::Middle);
    } else if (shownCount > 0) {
        text(dl, gMedium, px(14.25f), origin.x + px(38), gy0 + px(18), T::kDim, std::to_string(shownCount) + (shownCount == 1 ? " channel" : " channels"),
             H::Left, V::Middle);
    }
    // The palette open under a channel's name: its clips (1-8) and chains (A-H, outlined), to drag
    // into its cells. Its chips are submitted here, before the rows, so they keep the mouse over the
    // cells; it is drawn after them, on top. A click elsewhere, or a drop, closes it.
    struct PaletteChip {
        ImVec2 a, b;
        int n;
        bool has;
    };
    std::vector<PaletteChip> paletteChips;
    ImVec2 palA{}, palB{};
    if (const auto it = std::find(shown.begin(), shown.end(), paletteChannel_); paletteChannel_ >= 0 && it != shown.end() &&
                                                                            (it - shown.begin()) / kColumns == songFirst_ / kColumns) {
        const int ch = paletteChannel_;
        const auto c = static_cast<std::size_t>(ch);
        const float x = cx0 + static_cast<float>((it - shown.begin()) % kColumns) * (colW + gap);
        const float chipW = px(18), step = px(21), labelW = px(48);
        const float w = labelW + step * 8 + px(6), h = px(52);
        palA = ImVec2(std::min(x, origin.x + width - w - px(4)), gy0 + headH + px(2));
        palB = ImVec2(palA.x + w, palA.y + h);
        for (int n = 0; n < 16; ++n) {
            const bool chain = n >= 8;
            const bool has = chain ? !live.chains[c].list[static_cast<std::size_t>(n - 8)].empty()
                                   : live.clips[c * Engine::kClipSlots + static_cast<std::size_t>(n)].sources != 0;
            const ImVec2 a(palA.x + labelW + step * static_cast<float>(n % 8), palA.y + px(6) + (chain ? px(22) : 0.0f)), b(a.x + chipW, a.y + px(18));
            paletteChips.push_back({a, b, n, has});
            if (!has)
                continue;
            ImGui::PushID(5000 + n);
            ImGui::SetCursorScreenPos(a);
            ImGui::InvisibleButton("##palettechip", ImVec2(chipW, b.y - a.y));
            const std::string label = chain ? chainLetter(n - 8) : std::to_string(n + 1);
            if (ImGui::IsItemHovered() && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const std::string& name = chain ? chainNames_[c][static_cast<std::size_t>(n - 8)] : clipNames_[c][static_cast<std::size_t>(n)];
                ImGui::SetTooltip("%s %s%s%s", chain ? "Chain" : "Clip", label.c_str(), name.empty() ? "" : "  ", name.c_str());
            }
            if (ImGui::BeginDragDropSource()) {
                const int payload[3] = {ch, chain ? 1 : 0, chain ? n - 8 : n};
                ImGui::SetDragDropPayload("MIDIPAD_SONGNEW", payload, sizeof payload);
                ImGui::Text("%s %s", chain ? "Chain" : "Clip", label.c_str());
                ImGui::EndDragDropSource();
            }
            ImGui::PopID();
        }
        // A click elsewhere (but on its button), or Escape, closes it.
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            paletteChannel_ = -1;
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsMouseHoveringRect(palA, palB) &&
            !ImGui::IsMouseHoveringRect(ImVec2(x + colW - px(24), gy0 + px(9)), ImVec2(x + colW - px(6), gy0 + px(27))))
            paletteChannel_ = -1;
    } else {
        paletteChannel_ = -1;
    }
    const int visible = songGridFolded_ ? 0 : std::max(static_cast<int>((gy1 - gy0 - headH - chipH - px(11)) / (rowH + px(4))), 1);
    if (cursor.row != songCursorSeen_) {
        if (cursor.row < songScroll_)
            songScroll_ = cursor.row;
        if (cursor.row >= songScroll_ + visible)
            songScroll_ = cursor.row - visible + 1;
        songCursorSeen_ = cursor.row;
    }
    if (songFollow_ && playing && live.song.section != songFollowSeen_ && visible > 0) {
        const int r = live.song.section;
        if (r < songScroll_)
            songScroll_ = r;
        if (r >= songScroll_ + visible)
            songScroll_ = r - visible + 1;
        songFollowSeen_ = r;
    }
    if (!playing)
        songFollowSeen_ = -1;
    songScroll_ = std::clamp(songScroll_, 0, std::max(sections + 1 - visible, 0));
    songVisible_ = visible;
    const ImVec2 clipA(origin.x, gy0 + headH + chipH), clipB(origin.x + width, gy1 - px(4));
    if (ImGui::IsMouseHoveringRect(clipA, clipB) && io.MouseWheel != 0.0f && !io.KeyCtrl && !(io.MousePos.x >= tx0 && io.MousePos.x <= tx0 + timesW))
        songScroll_ = std::clamp(songScroll_ - (io.MouseWheel > 0 ? 1 : -1), 0, std::max(sections + 1 - visible, 0));
    // Rows not all shown: a bar on the right (dragged, or clicked beside its thumb),
    // a fade at the bottom while more are below; the wheel and the cursor move them too.
    if (!songGridFolded_ && sections + 1 > visible) {
        const int total = sections + 1;
        const ImVec2 ta(origin.x + width - px(9), clipA.y + px(4)), tb(origin.x + width - px(3), clipB.y - px(2));
        const float span = (tb.y - ta.y) / static_cast<float>(total);
        ImGui::SetCursorScreenPos(ta);
        ImGui::InvisibleButton("##songrowsbar", ImVec2(tb.x - ta.x, tb.y - ta.y));
        if (ImGui::IsItemActive())
            songScroll_ = std::clamp(static_cast<int>((io.MousePos.y - ta.y) / span - static_cast<float>(visible) * 0.5f + 0.5f), 0, total - visible);
        dl->AddRectFilled(ta, tb, IM_COL32(0x22, 0x24, 0x28, 255), px(3));
        const float t0 = ta.y + span * static_cast<float>(songScroll_), t1 = t0 + span * static_cast<float>(visible);
        dl->AddRectFilled(ImVec2(ta.x + px(1), t0 + px(1)), ImVec2(tb.x - px(1), std::min(t1, tb.y) - px(1)),
                          ImGui::IsItemHovered() || ImGui::IsItemActive() ? IM_COL32(0x9A, 0xA0, 0xAC, 255) : IM_COL32(0x6A, 0x70, 0x7A, 255), px(2));
        if (songScroll_ + visible < total)
            songFadeY_ = clipB.y;
        else
            songFadeY_ = -1;
    } else {
        songFadeY_ = -1;
    }
    dl->PushClipRect(clipA, clipB, true);
    struct Frame {
        ImVec2 a, b;
        ImU32 color = 0;
    };
    std::optional<Frame> cursorFrame;  // drawn over every row: the next one would cover its bottom
    for (int r = songScroll_; r <= sections && r < songScroll_ + visible; ++r) {
        const float y = gy0 + headH + chipH + px(5) + static_cast<float>(r - songScroll_) * (rowH + px(4));  // room for the cursor's frame
        const ImVec2 na(origin.x + px(8), y), nb(origin.x + px(8) + nameW, y + rowH);
        ImGui::PushID(r);
        if (r == sections) {  // + section
            const ImU32 dash = IM_COL32(0x5A, 0x5F, 0x67, 255);
            for (float t = 0; t < nameW; t += px(8))
                dl->AddLine(ImVec2(na.x + t, na.y), ImVec2(std::min(na.x + t + px(4), nb.x), na.y), dash, px(1));
            for (float t = 0; t < nameW; t += px(8))
                dl->AddLine(ImVec2(na.x + t, na.y + px(36)), ImVec2(std::min(na.x + t + px(4), nb.x), na.y + px(36)), dash, px(1));
            text(dl, gMedium, px(15.75f), (na.x + nb.x) * 0.5f, na.y + px(18), T::kLabel, "+ section", H::Center, V::Middle);
            ImGui::SetCursorScreenPos(na);
            if (ImGui::InvisibleButton("##add", ImVec2(nameW, px(36))))
                ImGui::OpenPopup("##addsection");
            if (ImGui::BeginPopup("##addsection")) {
                if (ImGui::Selectable("An empty section"))
                    action = SongAction{SongAction::Kind::AddSection, r};
                bool any = false;
                for (int k = 0; k < Engine::kClipSlots; ++k) {
                    bool holds = false;
                    for (int ch = 0; ch < kChannelCount && !holds; ++ch)
                        holds = live.clips[static_cast<std::size_t>(ch * Engine::kClipSlots + k)].sources != 0;
                    if (!holds)
                        continue;
                    if (!any) {
                        ImGui::Separator();
                        ImGui::TextDisabled("The clips of a row");
                        any = true;
                    }
                    const std::string& rn = rowNames_[static_cast<std::size_t>(k)];
                    if (ImGui::Selectable(("Row " + std::to_string(k + 1) + (rn.empty() ? "" : "  " + rn)).c_str()))
                        action = SongAction{SongAction::Kind::AddFromRow, r, -1, 0, k};
                }
                ImGui::EndPopup();
            }
            if (ImGui::BeginDragDropTarget()) {  // a section dropped here: last
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MIDIPAD_SECTION")) {
                    SongAction drop{SongAction::Kind::SectionMove, sections, -1, *static_cast<const int*>(p->Data)};
                    drop.copy = io.KeyCtrl;
                    action = drop;
                }
                ImGui::EndDragDropTarget();
            }
            if (cursor.row == r) {
                cursorFrame = {ImVec2(na.x - px(3), na.y - px(3)), ImVec2(nb.x + px(3), na.y + px(39)), T::kCyan};
                sessionCursorBox_ = {na, ImVec2(nb.x, na.y + px(36))};
            }
            ImGui::PopID();
            break;
        }
        const SongSection& sec = song.sections[static_cast<std::size_t>(r)];
        const int bars = barsOf[static_cast<std::size_t>(r)];
        const bool now = playing && live.song.section == r;
        // Its name, length, and a play sign.
        card(dl, na, nb, kSectionGrey, [] {});  // a card, or a grey screen
        if (now)
            dl->AddRect(na, nb, T::kGreen, px(gLook == 0 ? 6 : 4), px(2));
        text(dl, gBold, px(15), na.x + px(12), na.y + px(15), T::kText, fit(gBold, px(15), sec.name.empty() ? "SECTION " + std::to_string(r + 1) : sec.name, nameW - px(36)),
             H::Left, V::Middle);
        for (int gx = 0; gx < 2; ++gx)  // the grip
            for (int gy = -1; gy <= 1; ++gy)
                dl->AddCircleFilled(ImVec2(na.x + px(4.5f) + static_cast<float>(gx) * px(3.5f), (na.y + nb.y) * 0.5f + static_cast<float>(gy) * px(4.5f)), px(1.1f),
                                    IM_COL32(0x6A, 0x70, 0x78, 255));
        text(dl, gMedium, px(13.5f), na.x + px(12), na.y + px(34), T::kLabel,
             std::to_string(bars) + (bars == 1 ? " bar" : " bars") + (sec.fit ? "  \xC2\xB7  = longest" : ""),
             H::Left, V::Middle);
        const ImVec2 pc(nb.x - px(16), na.y + px(15));
        ImGui::SetCursorScreenPos(ImVec2(na.x, na.y));
        const bool nameClicked = ImGui::InvisibleButton("##name", ImVec2(nameW, rowH));
        const bool nameHovered = ImGui::IsItemHovered();
        // Dragged up or down: its length (a bar each 12 pixels); double-clicked: its name, or (on its bars) its length typed.
        // Its grip, left of its name: dragged, the section goes elsewhere (copied with Ctrl).
        const bool onGrip = io.MousePos.x < na.x + px(11);
        if (ImGui::IsItemActivated()) {
            songDragAxis_ = 0;
            dragNotches_ = 0;
            sectionGrip_ = onGrip;
        }
        if (nameHovered && onGrip && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (sectionGrip_ && ImGui::BeginDragDropSource()) {
            songDragAxis_ = 3;
            const int payload = r;
            ImGui::SetDragDropPayload("MIDIPAD_SECTION", &payload, sizeof payload);
            ImGui::TextUnformatted(sec.name.empty() ? ("SECTION " + std::to_string(r + 1)).c_str() : sec.name.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {  // a section dropped here: before this one (upper half) or after it
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MIDIPAD_SECTION",
                                                                      ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
                const bool before = io.MousePos.y < (na.y + nb.y) * 0.5f;
                const float ly = before ? na.y - px(2.5f) : nb.y + px(2.5f);
                dl->AddRectFilled(ImVec2(na.x, ly - px(1.5f)), ImVec2(origin.x + width - px(8), ly + px(1.5f)), T::kCyan, px(1));
                if (p->IsDelivery()) {
                    SongAction drop{SongAction::Kind::SectionMove, before ? r : r + 1, -1, *static_cast<const int*>(p->Data)};
                    drop.copy = io.KeyCtrl;
                    action = drop;
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::IsItemActive() && !sectionGrip_ && ImGui::IsMouseDragging(ImGuiMouseButton_Left, px(5))) {
            const ImVec2 d = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
            if (songDragAxis_ == 0)
                songDragAxis_ = std::abs(d.y) > std::abs(d.x) ? 2 : 1;
            if (songDragAxis_ == 2) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
                const int notches = static_cast<int>(-d.y / px(12));
                if (notches != dragNotches_) {
                    action = SongAction{SongAction::Kind::Bars, r, -1, 0, notches - dragNotches_};
                    dragNotches_ = notches;
                }
            }
        }
        if (nameHovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && io.MousePos.x < nb.x - px(30))
            action = SongAction{io.MousePos.y > na.y + rowH * 0.5f ? SongAction::Kind::BarsAsk : SongAction::Kind::Rename, r, -1};
        if (nameClicked && songDragAxis_ != 2 && songDragAxis_ != 3)
            action = io.MousePos.x > pc.x - px(12) && io.MousePos.y < pc.y + px(12)
                         ? (now ? SongAction{SongAction::Kind::Stop} : SongAction{SongAction::Kind::Play, r})
                         : SongAction{SongAction::Kind::Cursor, r, -1};
        if (nameHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            menuRequest_ = MenuRequest{MenuTarget{MenuTarget::Kind::Section, 0, r}, io.MousePos};
        if (nameHovered && io.MouseWheel != 0.0f && io.KeyCtrl)
            action = SongAction{SongAction::Kind::Bars, r, -1, 0, io.MouseWheel > 0 ? 1 : -1};
        if (now)
            dl->AddRectFilled(ImVec2(pc.x - px(5), pc.y - px(5)), ImVec2(pc.x + px(5), pc.y + px(5)), T::kGreen, px(1));
        else
            dl->AddTriangleFilled(ImVec2(pc.x - px(4), pc.y - px(6)), ImVec2(pc.x - px(4), pc.y + px(6)), ImVec2(pc.x + px(6), pc.y),
                                  nameHovered ? T::kGreen : alpha(T::kGreen, 0.55f));
        if (cursor.row == r && cursor.col == -1) {
            cursorFrame = {ImVec2(na.x - px(3), na.y - px(3)), ImVec2(nb.x + px(3), nb.y + px(3)), T::kCyan};
            sessionCursorBox_ = {na, nb};
        }
        // The times it plays in a row: dragged up or down (one each 12 points), the
        // wheel, or typed after a double-click; its card as tall as the row's others.
        {
            const int times = std::clamp(sec.repeats, 1, midipad::kMaxSectionRepeats);
            const ImVec2 ta(tx0, y), tb(tx0 + timesW, y + rowH);
            ImGui::SetCursorScreenPos(ta);
            const bool clicked = ImGui::InvisibleButton("##times", ImVec2(timesW, rowH));
            const bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
            if (ImGui::IsItemActivated())
                timesNotches_ = 0;
            if (hov || held)
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
            if (hov && !held)
                ImGui::SetTooltip("Played %d %s in a row", times, times == 1 ? "time" : "times");
            if (held && ImGui::IsMouseDragging(ImGuiMouseButton_Left, px(3))) {
                const int notches = static_cast<int>(-ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f).y / px(12));
                if (notches != timesNotches_) {
                    action = SongAction{SongAction::Kind::Times, r, -1, 0, notches - timesNotches_};
                    timesNotches_ = notches;
                }
            } else if (clicked && timesNotches_ == 0) {
                action = SongAction{SongAction::Kind::Cursor, r, -2};
            }
            if (hov && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                action = SongAction{SongAction::Kind::TimesAsk, r};
            if (hov && io.MouseWheel != 0.0f && !io.KeyCtrl)
                action = SongAction{SongAction::Kind::Times, r, -1, 0, io.MouseWheel > 0 ? 1 : -1};
            const bool more = times > 1;
            card(dl, ta, tb, kSectionGrey, [] {});  // as the name's
            if (more)
                dl->AddRectFilled(ImVec2(ta.x + px(1), ta.y + px(1)), ImVec2(tb.x - px(1), tb.y - px(1)), alpha(T::kCyan, 0.14f), px(gLook == 0 ? 6 : 4));
            if (more || hov)
                dl->AddRect(ta, tb, alpha(T::kCyan, more ? 0.85f : 0.4f), px(gLook == 0 ? 6 : 4), px(1.2f));
            const float cxm = (ta.x + tb.x) * 0.5f, cym = (ta.y + tb.y) * 0.5f;
            text(dl, gBold, px(16), cxm, cym, more ? T::kText : T::kDim, "\xC3\x97" + std::to_string(times), H::Center, V::Middle);
            const ImU32 arrows = hov || held ? T::kLabel : IM_COL32(0x5A, 0x5F, 0x67, 255);  // more above, fewer below
            dl->AddTriangleFilled(ImVec2(cxm - px(4), ta.y + px(8)), ImVec2(cxm + px(4), ta.y + px(8)), ImVec2(cxm, ta.y + px(4)), arrows);
            dl->AddTriangleFilled(ImVec2(cxm - px(4), tb.y - px(8)), ImVec2(cxm + px(4), tb.y - px(8)), ImVec2(cxm, tb.y - px(4)), arrows);
            if (cursor.row == r && cursor.col == -2) {
                cursorFrame = {ImVec2(ta.x - px(3), ta.y - px(3)), ImVec2(tb.x + px(3), tb.y + px(3)), T::kCyan};
                sessionCursorBox_ = {ta, tb};
            }
        }
        // Its cells: each item at scale in the section, hollow on to the next while it loops; red where the section cuts it.
        for (int k = 0; k < count; ++k) {
            const int ch = channelAt(k);
            const auto c = static_cast<std::size_t>(ch);
            const float x = cx0 + static_cast<float>(k) * (colW + gap);
            const ImVec2 a(x, y), b(x + colW, y + rowH);
            const auto& items = sec.cells[c];
            const bool here = cursor.row == r && cursor.col == ch;
            if (items.empty()) {
                if (gLook == 0)
                    emptyCard(dl, a, b);
                else
                    dl->AddRectFilled(a, b, IM_COL32(0x26, 0x29, 0x2E, 255), px(6));
            } else {  // a card or a screen in the channel's colour
                card(dl, a, b, channelColor(ch), [] {});
                if (now)
                    dl->AddRect(a, b, alpha(T::kGreen, 0.8f), px(gLook == 0 ? 6 : 4), px(1));
            }
            const float ix0 = a.x + px(6), ix1 = b.x - px(6), barW = (ix1 - ix0) / static_cast<float>(bars);
            const ImU32 chColor = channelColor(ch);
            const auto st = songItemBars(live, ch, items);
            struct Box {
                int item;
                float x0, x1;
                bool rest;
            };
            std::vector<Box> boxes;  // where each item is, for the mouse
            for (std::size_t i = 0; i < items.size(); ++i) {
                const SongItem& it = items[i];
                bool open = false;
                const double len = songItemBeats(live, ch, it, &open) / bar;
                const double next = i + 1 < items.size() ? st[i + 1] : bars;
                const double end = std::min(st[i] + len, std::min(next, static_cast<double>(bars)));
                const ImU32 col = chColor;
                const float x0 = ix0 + static_cast<float>(st[i]) * barW, x1 = std::max(ix0 + static_cast<float>(end) * barW, x0 + px(3));
                if (st[i] >= bars)
                    continue;
                boxes.push_back({static_cast<int>(i), x0, x1, it.kind == SongItem::Kind::Rest});
                if (it.kind == SongItem::Kind::Rest) {  // a silence: a faint outline
                    dl->AddRect(ImVec2(x0 + px(0.5f), a.y + px(7)), ImVec2(x1 - px(0.5f), b.y - px(7)), IM_COL32(0x5A, 0x5F, 0x67, 255), px(3), px(1));
                    continue;
                }
                dl->AddRectFilled(ImVec2(x0 + px(0.5f), a.y + px(7)), ImVec2(x1 - px(0.5f), b.y - px(7)), alpha(col, 0.3f), px(3));
                dl->AddRect(ImVec2(x0 + px(0.5f), a.y + px(7)), ImVec2(x1 - px(0.5f), b.y - px(7)), col, px(3), px(1));
                if ((it.loop || open) && next > end)
                    dl->AddLine(ImVec2(x1, (a.y + b.y) * 0.5f), ImVec2(ix0 + static_cast<float>(std::min(next, static_cast<double>(bars))) * barW - px(1), (a.y + b.y) * 0.5f),
                                alpha(col, 0.7f), px(1.5f));
                if (st[i] + len > bars + 1e-6 && next >= bars)
                    dl->AddLine(ImVec2(ix1 + px(2), a.y + px(4)), ImVec2(ix1 + px(2), b.y - px(4)), T::kRed, px(2));
                // Its label, shorter as the block narrows ("Clip 3 ×4", "C3 ×4", "C3"), never cut.
                const bool isClip = it.kind == SongItem::Kind::Clip;
                const std::string times = it.repeats > 1 ? " \xC3\x97" + std::to_string(it.repeats) : std::string();
                const std::string code = isClip ? "C" + std::to_string(it.index + 1) : chainLetter(it.index);
                const std::string long_ = (isClip ? clipLabel(ch, it.index) : "Chain " + chainLetter(it.index)) + times;
                const std::string label = fitFirst(gBold, px(13.5f), {long_, code + times, code}, x1 - x0 - px(6));
                if (textWidth(gBold, px(13.5f), label) <= x1 - x0 - px(6))
                    text(dl, gBold, px(13.5f), x0 + px(5), (a.y + b.y) * 0.5f, T::kText, label, H::Left, V::Middle);
            }
            if (now && !items.empty()) {  // the playhead in the section
                const float px_ = ix0 + static_cast<float>(std::clamp(live.song.beat / bar, 0.0, static_cast<double>(bars))) * barW;
                dl->AddLine(ImVec2(px_, a.y + px(3)), ImVec2(px_, b.y - px(3)), T::kGreen, px(1.3f));
            }
            ImGui::PushID(ch);
            ImGui::SetCursorScreenPos(a);
            if (ImGui::InvisibleButton("##cell", ImVec2(colW, rowH)))
                action = SongAction{SongAction::Kind::EditCell, r, ch};
            // The item under the mouse, and whether on its right edge (its repeats, dragged sideways).
            const bool cellHovered = ImGui::IsItemHovered();
            int under = -1;
            bool edge = false;
            for (const Box& box : boxes)
                if (io.MousePos.x >= box.x0 && io.MousePos.x <= box.x1 + px(2)) {
                    under = box.item;
                    edge = io.MousePos.x >= box.x1 - px(5);
                }
            if (cellHovered && edge && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (ImGui::IsItemActivated()) {
                edgeRow_ = r;
                edgeCol_ = ch;
                edgeItem_ = edge ? under : -1;
                grabItem_ = edge ? -1 : under;
            }
            const bool mine = edgeRow_ == r && edgeCol_ == ch;
            if (ImGui::IsItemActive() && mine && edgeItem_ >= 0 && edgeItem_ < static_cast<int>(items.size())) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                SongItem one = items[static_cast<std::size_t>(edgeItem_)];
                one.repeats = 1;
                if (auto set = edgeDragged(items[static_cast<std::size_t>(edgeItem_)], r, ch, edgeItem_, st[static_cast<std::size_t>(edgeItem_)],
                                           songItemBeats(live, ch, one) / bar, io.MousePos.x, ix0, barW, live.beatsPerBar))
                    action = set;
            }
            if (mine && grabItem_ >= 0 && grabItem_ < static_cast<int>(items.size()) && ImGui::BeginDragDropSource()) {
                const int payload[3] = {r, ch, grabItem_};
                ImGui::SetDragDropPayload("MIDIPAD_SONGITEM", payload, sizeof payload);
                const SongItem& it = items[static_cast<std::size_t>(grabItem_)];
                ImGui::TextUnformatted(it.kind == SongItem::Kind::Rest ? "Silence" : it.kind == SongItem::Kind::Clip ? clipLabel(ch, it.index).c_str()
                                                                                                                     : ("Chain " + chainLetter(it.index)).c_str());
                ImGui::EndDragDropSource();
            }
            // Dropped here: a clip or chain of the channel (from the chips), or an item of the channel, on the bar under the mouse.
            if (ImGui::BeginDragDropTarget()) {
                const ImGuiDragDropFlags flags = ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect;
                const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MIDIPAD_SONGNEW", flags);
                const bool fresh = p != nullptr;
                if (!p)
                    p = ImGui::AcceptDragDropPayload("MIDIPAD_SONGITEM", flags);
                const int* v = p ? static_cast<const int*>(p->Data) : nullptr;
                if (v && (fresh ? v[0] : v[1]) == ch) {
                    const int bpb = std::max(live.beatsPerBar, 1);
                    const int at = snappedBeat(io.MousePos.x, ix0, barW, bpb, bars);
                    dashedRect(dl, a, b, T::kCyan, px(2));
                    const float bx = ix0 + static_cast<float>(at) * barW / static_cast<float>(bpb);
                    dl->AddRectFilled(ImVec2(bx - px(1), a.y + px(4)), ImVec2(bx + px(1), b.y - px(4)), T::kCyan);
                    text(dl, gMedium, px(10.5f), b.x - px(6), a.y + px(9), T::kCyan, barBeatText(at, bpb), H::Right, V::Middle);
                    if (p->IsDelivery()) {
                        if (fresh)
                            paletteChannel_ = -1;
                        SongAction drop{fresh ? SongAction::Kind::DropNew : SongAction::Kind::DropItem, r, ch, fresh ? v[1] * 8 + v[2] : v[2], at + 1};
                        drop.fromRow = fresh ? -1 : v[0];
                        drop.copy = io.KeyCtrl;
                        action = drop;
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (cellHovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))  // a new item, after the last
                action = SongAction{SongAction::Kind::AddItem, r, ch};
            if (ImGui::IsItemHovered() && items.empty())
                text(dl, gBold, px(18), (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, T::kDim, "+", H::Center, V::Middle);
            if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                menuRequest_ = MenuRequest{MenuTarget{MenuTarget::Kind::SongCell, ch, r}, io.MousePos};
            ImGui::PopID();
            if (here) {
                cursorFrame = {ImVec2(a.x - px(3), a.y - px(3)), ImVec2(b.x + px(3), b.y + px(3)), cursor.editing ? alpha(T::kCyan, 0.5f) : T::kCyan};
                if (!cursor.editing)
                    sessionCursorBox_ = {a, b};
            }
        }
        ImGui::PopID();
    }
    if (cursorFrame)
        dl->AddRect(cursorFrame->a, cursorFrame->b, cursorFrame->color, px(8), px(2.5f));
    if (songFadeY_ >= 0)  // more rows below: the last fades out
        for (int k = 0; k < 8; ++k)
            dl->AddRectFilled(ImVec2(clipA.x, songFadeY_ - px(3) * static_cast<float>(k + 1)), ImVec2(clipB.x - px(12), songFadeY_ - px(3) * static_cast<float>(k)),
                              IM_COL32(0x2E, 0x31, 0x36, 200 - k * 24));
    dl->PopClipRect();
    // The palette, on top of all (the cell editor below too, when the rows are
    // folded): drawn as the screen ends.
    auto drawPalette = [&, dl] {
        if (paletteChips.empty())
            return;
        const ImU32 col = channelColor(paletteChannel_);
        dl->AddRectFilled(palA, palB, IM_COL32(0x23, 0x26, 0x2B, 255), px(6));
        dl->AddRect(palA, palB, IM_COL32(0x3A, 0x3E, 0x45, 255), px(6), px(1));
        text(dl, gMedium, px(11), palA.x + px(8), palA.y + px(15), T::kLabel, "Clips", H::Left, V::Middle);
        text(dl, gMedium, px(11), palA.x + px(8), palA.y + px(37), T::kLabel, "Chains", H::Left, V::Middle);
        for (const PaletteChip& chip : paletteChips) {
            const bool chain = chip.n >= 8;
            if (!chip.has) {
                dl->AddCircleFilled(ImVec2((chip.a.x + chip.b.x) * 0.5f, (chip.a.y + chip.b.y) * 0.5f), px(1.5f), IM_COL32(0x5A, 0x5F, 0x67, 255));
                continue;
            }
            const bool hovered = ImGui::IsMouseHoveringRect(chip.a, chip.b);
            dl->AddRectFilled(chip.a, chip.b, alpha(col, chain ? (hovered ? 0.3f : 0.12f) : (hovered ? 0.7f : 0.45f)), px(4));
            if (chain)
                dl->AddRect(chip.a, chip.b, col, px(4), px(1));
            text(dl, gBold, px(11), (chip.a.x + chip.b.x) * 0.5f, (chip.a.y + chip.b.y) * 0.5f, T::kText,
                 chain ? chainLetter(chip.n - 8) : std::to_string(chip.n + 1), H::Center, V::Middle);
        }
    };
    struct AtEnd {
        std::function<void()> run;
        ~AtEnd() { run(); }
    } paletteOnTop{drawPalette};

    // --- The editor of the cell under the cursor ---
    const float ey0 = origin.y + height - editorH, ey1 = origin.y + height;
    if (gLook) {
        // Its frame alone (no rule under a title while no cell is chosen); the cyan one while editing.
        const bool chosen = cursor.col >= 0 && cursor.row < sections;
        frame(dl, ImVec2(origin.x, ey0), ImVec2(origin.x + width, ey1), chosen ? px(37) : 0.0f, gLook == 1 ? kNeon : kSongScreen);
        if (cursor.editing)
            dl->AddRect(ImVec2(origin.x, ey0), ImVec2(origin.x + width, ey1), T::kCyan, px(8), px(2.0f));
    } else {
        dl->AddRectFilled(ImVec2(origin.x, ey0), ImVec2(origin.x + width, ey1), T::kPanel, px(8));
        dl->AddRectFilled(ImVec2(origin.x, ey0), ImVec2(origin.x + width, ey0 + px(37)), T::kPanelHeader, px(8), ImDrawFlags_RoundCornersTop);
        dl->AddRect(ImVec2(origin.x, ey0), ImVec2(origin.x + width, ey1), cursor.editing ? T::kCyan : T::kBorder, px(8), px(cursor.editing ? 2.0f : 1.0f));
    }
    if (cursor.col < 0 || cursor.row >= sections) {  // no cell chosen: an empty editor
        ImGui::PopID();
        return action;
    }
    const int r = cursor.row, ch = cursor.col;
    const SongSection& sec = song.sections[static_cast<std::size_t>(r)];
    const auto& items = sec.cells[static_cast<std::size_t>(ch)];
    const int bars = barsOf[static_cast<std::size_t>(r)];
    const ImU32 chColor = channelColor(ch);
    {
        const std::string title = (sec.name.empty() ? "SECTION " + std::to_string(r + 1) : sec.name);
        text(dl, gBold, px(16.5f), origin.x + px(12), ey0 + px(19), T::kText, title, H::Left, V::Middle);
        text(dl, gBold, px(16.5f), origin.x + px(20) + textWidth(gBold, px(16.5f), title), ey0 + px(19), chColor,
             "\xC2\xB7  " + channelTitle(ch) + "  \xC2\xB7  " + std::to_string(bars) + " bars", H::Left, V::Middle);
        double used = 0;
        const auto st = songItemBars(live, ch, items);
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (items[i].kind == SongItem::Kind::Rest)
                continue;  // silence
            const double next = i + 1 < items.size() ? st[i + 1] : bars;
            used += std::max(std::min(songItemBeats(live, ch, items[i]) / bar, next - st[i]), 0.0);
        }
        char buf[64];
        std::snprintf(buf, sizeof buf, "%.1f of %d bars played", std::min(used, static_cast<double>(bars)), bars);
        text(dl, gMedium, px(15), origin.x + width - px(12), ey0 + px(19), T::kDim, buf, H::Right, V::Middle);
    }
    card(dl, ImVec2(origin.x + px(8), ey0 + px(37)), ImVec2(origin.x + width - px(8), ey1 - px(8)), kSongScreen, [] {});  // the cell's timeline, on a card or a screen
    const float ex0 = origin.x + px(14), ex1 = origin.x + width - px(60), barW = (ex1 - ex0) / static_cast<float>(bars);
    const float ry = ey0 + px(42);
    const int every = bars <= 16 ? 1 : bars <= 32 ? 2 : bars <= 64 ? 4 : 8;
    for (int k = 0; k <= bars; ++k) {
        const float x = ex0 + static_cast<float>(k) * barW;
        dl->AddLine(ImVec2(x, ry), ImVec2(x, ry + px(k % every == 0 ? 7 : 4)), T::kDim, px(1));
        if (k < bars && k % every == 0)
            text(dl, gMedium, px(12.75f), x + px(3), ry + px(14), T::kDim, std::to_string(k + 1), H::Left, V::Middle);
    }
    const float iy0 = ry + px(27), iy1 = ey1 - px(14);
    struct ItemBox {
        int item;
        float x0, x1;
    };
    std::vector<ItemBox> itemBoxes;  // the items, for a rectangle drawn over them
    float lastEnd = ex0;
    const auto starts = songItemBars(live, ch, items);
    for (std::size_t i = 0; i < items.size(); ++i) {
        const SongItem& it = items[i];
        bool open = false;
        const double len = songItemBeats(live, ch, it, &open) / bar;
        const double at = starts[i];
        const double next = i + 1 < items.size() ? std::max(starts[i + 1], at) : bars;
        const double end = std::min(at + std::max(len, 0.25), std::min(next, static_cast<double>(bars)));
        const bool selected = cursor.editing && (cursor.item == static_cast<int>(i) ||
                                                 std::find(selectedItems_.begin(), selectedItems_.end(), static_cast<int>(i)) != selectedItems_.end());
        const bool rest = it.kind == SongItem::Kind::Rest;
        const ImU32 col = rest ? IM_COL32(0x7E, 0x84, 0x8C, 255) : chColor;
        const float x0 = ex0 + static_cast<float>(std::min(at, static_cast<double>(bars))) * barW, x1 = std::max(ex0 + static_cast<float>(end) * barW, x0 + px(10));
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetCursorScreenPos(ImVec2(x0, iy0));
        if (ImGui::InvisibleButton("##item", ImVec2(x1 - x0, iy1 - iy0)))
            action = SongAction{io.KeyShift ? SongAction::Kind::ItemToggle : SongAction::Kind::ItemSelect, r, ch, static_cast<int>(i)};
        itemBoxes.push_back({static_cast<int>(i), x0, x1});
        const bool hovered = ImGui::IsItemHovered();
        // By its right edge: its repeats (a silence: its length). Dragged sideways: to another bar;
        // up or down: its repeats (a silence: its beats).
        const bool onEdge = io.MousePos.x >= x1 - px(6);
        if (hovered && onEdge && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (ImGui::IsItemActivated()) {
            songDragAxis_ = 0;
            dragNotches_ = 0;
            editorEdge_ = onEdge ? static_cast<int>(i) : -1;
        }
        if (ImGui::IsItemActive() && editorEdge_ == static_cast<int>(i)) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            SongItem one = it;
            one.repeats = 1;
            if (auto set = edgeDragged(it, r, ch, static_cast<int>(i), at, songItemBeats(live, ch, one) / bar, io.MousePos.x, ex0, barW, live.beatsPerBar))
                action = set;
        } else if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, px(5))) {
            const ImVec2 d = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
            if (songDragAxis_ == 0)
                songDragAxis_ = std::abs(d.x) >= std::abs(d.y) ? 1 : 2;
            if (songDragAxis_ == 1) {
                const int bpb = std::max(live.beatsPerBar, 1);
                const float beatW = barW / static_cast<float>(bpb);
                const int unit = io.KeyShift || beatW >= px(5) ? 1 : bpb;
                songDragBars_ = static_cast<int>(std::lround(d.x / (beatW * static_cast<float>(unit)))) * unit;
            } else {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
                const int notches = static_cast<int>(-d.y / px(12));
                if (notches != dragNotches_) {
                    action = SongAction{SongAction::Kind::ItemRepeats, r, ch, static_cast<int>(i), notches - dragNotches_};
                    dragNotches_ = notches;
                }
            }
        }
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            action = SongAction{SongAction::Kind::RepeatsAsk, r, ch, static_cast<int>(i)};
        if (ImGui::IsItemDeactivated() && songDragBars_ != 0) {
            action = SongAction{SongAction::Kind::ItemMove, r, ch, static_cast<int>(i),
                                std::max(static_cast<int>(std::lround(at * std::max(live.beatsPerBar, 1))) + songDragBars_, 0)};
            songDragBars_ = 0;
        }
        const float shift = ImGui::IsItemActive() ? static_cast<float>(songDragBars_) * barW / static_cast<float>(std::max(live.beatsPerBar, 1)) : 0.0f;
        if (hovered && io.MouseWheel != 0.0f) {
            const int notch = io.MouseWheel > 0 ? 1 : -1;
            action = io.MousePos.x < x0 + (x1 - x0) * 0.5f ? SongAction{SongAction::Kind::ItemContent, r, ch, static_cast<int>(i), notch}
                                                          : SongAction{SongAction::Kind::ItemRepeats, r, ch, static_cast<int>(i), notch};
        }
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            menuRequest_ = MenuRequest{MenuTarget{MenuTarget::Kind::SongItem, ch, r, 0, static_cast<int>(i)}, io.MousePos};
        ImGui::PopID();
        const ImVec2 a(x0 + shift + px(1), iy0), b(x1 + shift - px(1), iy1);
        if (rest) {  // a silence: dashed
            for (float t = a.x; t < b.x; t += px(8)) {
                dl->AddLine(ImVec2(t, a.y), ImVec2(std::min(t + px(4), b.x), a.y), col, px(1));
                dl->AddLine(ImVec2(t, b.y), ImVec2(std::min(t + px(4), b.x), b.y), col, px(1));
            }
            for (float t = a.y; t < b.y; t += px(8)) {
                dl->AddLine(ImVec2(a.x, t), ImVec2(a.x, std::min(t + px(4), b.y)), col, px(1));
                dl->AddLine(ImVec2(b.x, t), ImVec2(b.x, std::min(t + px(4), b.y)), col, px(1));
            }
            if (selected)
                dl->AddRect(a, b, T::kCyan, px(5), px(2.5f));
        } else {
            dl->AddRectFilled(a, b, alpha(col, 0.22f), px(5));
            dl->AddRect(a, b, selected ? T::kCyan : col, px(5), px(selected ? 2.5f : 1.2f));
        }
        if (selected)
            sessionCursorBox_ = {a, b};
        // Its name, shorter as the block narrows; under it, where it starts (its length is its width).
        {
            const std::string times = it.repeats > 1 && !rest ? " \xC3\x97" + std::to_string(it.repeats) : std::string();
            const std::string code = rest ? "\xE2\x80\x93" : it.kind == SongItem::Kind::Clip ? "C" + std::to_string(it.index + 1) : chainLetter(it.index);
            const std::string label = rest ? fitFirst(gBold, px(15.75f), {itemLabel(ch, it), "Silence", restText(it.beats, live.beatsPerBar), code}, b.x - a.x - px(12))
                                           : fitFirst(gBold, px(15.75f), {itemLabel(ch, it) + " " + times, code + times, code}, b.x - a.x - px(12));
            text(dl, gBold, px(15.75f), a.x + px(8), a.y + px(19), rest ? T::kLabel : T::kText, label, H::Left, V::Middle);
        }
        const std::string start = it.after && i > 0 ? "after" : barBeatText(it.bar * std::max(live.beatsPerBar, 1) + it.beat, live.beatsPerBar);
        const std::string sub = start + (open ? "  \xE2\x88\x9E" : "");
        if (textWidth(gMedium, px(13.5f), sub) <= b.x - a.x - px(12))
            text(dl, gMedium, px(13.5f), a.x + px(8), a.y + px(42), T::kLabel, sub, H::Left, V::Middle);
        if (len <= 0)
            text(dl, gMedium, px(13.5f), a.x + px(8), a.y + px(62), T::kRed, "empty", H::Left, V::Middle);
        if ((it.loop || open) && next > end) {  // on to the next item
            const float lx1 = ex0 + static_cast<float>(std::min(next, static_cast<double>(bars))) * barW - px(2);
            dl->AddLine(ImVec2(b.x, (a.y + b.y) * 0.5f), ImVec2(lx1 + shift, (a.y + b.y) * 0.5f), alpha(col, 0.8f), px(2));
            text(dl, gMedium, px(12.75f), b.x + px(5), (a.y + b.y) * 0.5f - px(12), alpha(col, 0.9f), "loop", H::Left, V::Middle);
        }
        lastEnd = std::max(lastEnd, x1);
    }
    {  // + : a new item after the last
        const bool selected = cursor.editing && cursor.item == static_cast<int>(items.size());
        const float ax0 = std::min(lastEnd + px(6), ex1 + px(4)), ax1 = ax0 + px(42);
        const ImU32 dash = selected ? T::kCyan : IM_COL32(0x5A, 0x5F, 0x67, 255);
        dl->AddRect(ImVec2(ax0, iy0), ImVec2(ax1, iy1), dash, px(5), px(selected ? 2.5f : 1.0f));
        if (selected)
            sessionCursorBox_ = {ImVec2(ax0, iy0), ImVec2(ax1, iy1)};
        text(dl, gBold, px(24), (ax0 + ax1) * 0.5f, (iy0 + iy1) * 0.5f, selected ? T::kCyan : T::kDim, "+", H::Center, V::Middle);
        ImGui::SetCursorScreenPos(ImVec2(ax0, iy0));
        if (ImGui::InvisibleButton("##additem", ImVec2(ax1 - ax0, iy1 - iy0)))
            action = SongAction{SongAction::Kind::AddItem, r, ch};
        ImGui::SetItemTooltip("Add a clip, a chain of the channel or a silence after the last item");
    }
    // The timeline off its items (submitted after them, so they keep the mouse): a double-click
    // adds an item on that bar; a clip or chain of the channel, or an item of it, dropped there goes on that bar.
    {
        const int bpb = std::max(live.beatsPerBar, 1);
        const int at = snappedBeat(io.MousePos.x, ex0, barW, bpb, bars);
        ImGui::SetCursorScreenPos(ImVec2(ex0, iy0));
        ImGui::InvisibleButton("##timeline", ImVec2(std::max(ex1 - ex0, 1.0f), iy1 - iy0));
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            action = SongAction{SongAction::Kind::AddItem, r, ch, 0, at + 1};
        if (ImGui::IsItemActivated()) {  // off the items: a rectangle that selects them
            band_ = 2;
            selBandFrom_ = io.MousePos;
            bandDrawn_ = false;
        }
        if (band_ == 2) {
            const ImVec2 m = io.MousePos;
            bandDrawn_ = bandDrawn_ || std::abs(m.x - selBandFrom_.x) > px(5) || std::abs(m.y - selBandFrom_.y) > px(5);
            const float lo = std::min(m.x, selBandFrom_.x), hi = std::max(m.x, selBandFrom_.x);
            if (bandDrawn_) {
                const ImVec2 ba(lo, std::min(m.y, selBandFrom_.y)), bb(hi, std::max(m.y, selBandFrom_.y));
                dl->AddRectFilled(ba, bb, alpha(T::kCyan, 0.08f));
                dl->AddRect(ba, bb, alpha(T::kCyan, 0.8f), 0.0f, px(1));
            }
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                if (bandDrawn_) {
                    std::vector<int> picked;
                    for (const ItemBox& box : itemBoxes)
                        if (box.x0 <= hi && box.x1 >= lo)
                            picked.push_back(box.item);
                    itemBand_ = std::move(picked);
                }
                band_ = 0;
            }
        }
        if (ImGui::BeginDragDropTarget()) {
            const ImGuiDragDropFlags flags = ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect;
            const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MIDIPAD_SONGNEW", flags);
            const bool fresh = p != nullptr;
            if (!p)
                p = ImGui::AcceptDragDropPayload("MIDIPAD_SONGITEM", flags);
            const int* v = p ? static_cast<const int*>(p->Data) : nullptr;
            if (v && (fresh ? v[0] : v[1]) == ch) {
                const float bx = ex0 + static_cast<float>(at) * barW / static_cast<float>(bpb);
                dl->AddRectFilled(ImVec2(bx - px(1.5f), iy0), ImVec2(bx + px(1.5f), iy1), T::kCyan);
                text(dl, gMedium, px(12), bx + px(6), iy0 + px(10), T::kCyan, barBeatText(at, bpb), H::Left, V::Middle);
                if (p->IsDelivery()) {
                    if (fresh)
                        paletteChannel_ = -1;
                    SongAction drop{fresh ? SongAction::Kind::DropNew : SongAction::Kind::DropItem, r, ch, fresh ? v[1] * 8 + v[2] : v[2], at + 1};
                    drop.fromRow = fresh ? -1 : v[0];
                    drop.copy = io.KeyCtrl;
                    action = drop;
                }
            }
            ImGui::EndDragDropTarget();
        }
    }
    if (playing && live.song.section == r && live.song.beat >= 0) {
        const float x = ex0 + static_cast<float>(std::min(live.song.beat / bar, static_cast<double>(bars))) * barW;
        dl->AddLine(ImVec2(x, ry), ImVec2(x, iy1 + px(2)), T::kGreen, px(1.6f));
    }
    ImGui::PopID();
    return action;
}

void PerformanceView::drawNoteEditor(const Mapping& mapping, const LiveState& live, float w, float h) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float laneH = px(176);  // the velocity / chance lane under the roll
    h = std::max(h - laneH, px(120));
    editing_ = true;
    escapeTaken_ = false;
    editorClip_ = false;
    drawPianoRoll(mapping, live, at.x, at.y, w, h);
    editing_ = false;
    // Under the roll, a scrollbar: its thumb the part of the loop shown. Drag
    // it, or click beside it to go there.
    const float barY = at.y + h + px(4), barH = px(8);
    if (editorClip_) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float x0 = rollGx0_, bw = std::max(rollAx1_ - rollGx0_, 1.0f), span = 1.0f / viewZoom_;
        ImGui::SetCursorScreenPos(ImVec2(x0, barY - px(2)));
        ImGui::InvisibleButton("##rollscroll", ImVec2(bw, barH + px(4)));
        const float mouseX = ImGui::GetIO().MousePos.x;
        if (ImGui::IsItemActivated()) {
            const float tx0 = x0 + viewStart_ * bw;
            scrollGrab_ = mouseX >= tx0 && mouseX <= tx0 + span * bw ? mouseX - tx0 : span * bw * 0.5f;
        }
        if (ImGui::IsItemActive())
            viewStart_ = std::clamp((mouseX - scrollGrab_ - x0) / bw, 0.0f, 1.0f - span);
        const float tx0 = x0 + viewStart_ * bw, tx1 = tx0 + span * bw;
        dl->AddRectFilled(ImVec2(x0, barY), ImVec2(x0 + bw, barY + barH), IM_COL32(0x1E, 0x20, 0x24, 255), px(4));
        dl->AddRect(ImVec2(x0, barY), ImVec2(x0 + bw, barY + barH), IM_COL32(0x3A, 0x3E, 0x45, 255), px(4), px(1));
        const ImU32 thumb = viewZoom_ <= 1.0f ? IM_COL32(0x4E, 0x53, 0x5C, 255)
                            : ImGui::IsItemActive() || ImGui::IsItemHovered() ? IM_COL32(0x9A, 0xA0, 0xAC, 255)
                                                                              : IM_COL32(0x78, 0x7E, 0x8A, 255);
        dl->AddRectFilled(ImVec2(tx0 + 1, barY + 1), ImVec2(tx1 - 1, barY + barH - 1), thumb, px(3));
        drawNoteLane(live, at.x, barY + barH + px(8), laneH - px(14));
    }
    ImGui::SetCursorScreenPos(ImVec2(at.x, barY + barH + px(2) + (editorClip_ ? laneH - px(6) : 0.0f)));
    ImGui::Dummy(ImVec2(w, 0));
}

// The lane of the note editor: a stem per note, at its start, as high as its
// velocity (VELOCITY) or its chance (CHANCE). Dragged up or down, a stem sets
// its note, or every note selected with it (each keeping its difference);
// double-clicked, its value is typed.
void PerformanceView::drawNoteLane(const LiveState& live, float x, float y, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const bool chance = laneMode_ == 1;
    // The tabs.
    for (int k = 0; k < 2; ++k) {
        const ImVec2 a(x + static_cast<float>(k) * px(92), y), b(a.x + px(86), y + px(18));
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(k);
        if (ImGui::InvisibleButton("##lanetab", ImVec2(b.x - a.x, b.y - a.y)))
            laneMode_ = k;
        const bool on = laneMode_ == k, hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        dl->AddRectFilled(a, b, on ? alpha(T::kGreen, 0.3f) : hovered ? IM_COL32(0x3A, 0x3E, 0x45, 255) : IM_COL32(0x2C, 0x30, 0x36, 255), px(4));
        dl->AddRect(a, b, on ? T::kGreen : IM_COL32(0x4A, 0x4F, 0x57, 255), px(4), px(1));
        text(dl, gBold, px(11.5f), (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, T::kText, k == 0 ? "VELOCITY" : "CHANCE", H::Center, V::Middle);
    }
    const float gx0 = rollGx0_, gx1 = rollAx1_, ly0 = y + px(24), ly1 = y + h;
    if (gx1 <= gx0 || ly1 <= ly0 + px(10))
        return;
    dl->AddRectFilled(ImVec2(gx0, ly0), ImVec2(gx1, ly1), IM_COL32(0x14, 0x16, 0x19, 255), px(3));
    for (int k = 1; k < 4; ++k)
        dl->AddLine(ImVec2(gx0, ly0 + (ly1 - ly0) * static_cast<float>(k) / 4), ImVec2(gx1, ly0 + (ly1 - ly0) * static_cast<float>(k) / 4), IM_COL32(0x22, 0x25, 0x2A, 255));
    auto xAt = [&](int sample) { return gx0 + (gx1 - gx0) * (static_cast<float>(sample) / rollShown_ - rollFrom_) * rollZoom_; };
    const int top = chance ? 100 : 127, low = 1;
    auto yOf = [&](int v) { return ly1 - (ly1 - ly0 - px(4)) * static_cast<float>(v) / static_cast<float>(top); };
    auto valueAt = [&](float my) { return std::clamp(static_cast<int>(std::lround((ly1 - my) / (ly1 - ly0 - px(4)) * static_cast<float>(top))), low, top); };
    auto valueOf = [&](const NoteInterval& n) { return chance ? static_cast<int>(n.chance) : static_cast<int>(n.velocity); };
    // The lane's button: the stem under the mouse, grabbed.
    ImGui::SetCursorScreenPos(ImVec2(gx0, ly0));
    ImGui::InvisibleButton("##lane", ImVec2(gx1 - gx0, ly1 - ly0));
    const bool laneHovered = ImGui::IsItemHovered();
    int near = -1;
    float nearDist = px(6);
    std::vector<float> stemX(static_cast<std::size_t>(live.noteLoopCount), -1.0f);
    for (int i = 0; i < live.noteLoopCount; ++i) {
        const NoteInterval& n = live.noteLoop[static_cast<std::size_t>(i)];
        float sx = xAt(n.start);
        if (sx < gx0 - px(2) || sx > gx1)
            continue;
        int same = 0;  // notes starting together: side by side
        for (int k = 0; k < i; ++k)
            same += live.noteLoop[static_cast<std::size_t>(k)].start == n.start;
        sx += static_cast<float>(same) * px(6) + px(3);  // a chord's stems apart
        stemX[static_cast<std::size_t>(i)] = sx;
        if (const float d = std::abs(io.MousePos.x - sx); laneHovered && d < nearDist) {
            nearDist = d;
            near = i;
        }
    }
    if (ImGui::IsItemActivated() && near >= 0) {
        laneGrab_ = near;
        laneDelta_ = 0;
        laneDrag_.clear();
        const NoteInterval& g = live.noteLoop[static_cast<std::size_t>(near)];
        const bool inSelection = selected(g);
        for (int i = 0; i < live.noteLoopCount; ++i) {
            const NoteInterval& n = live.noteLoop[static_cast<std::size_t>(i)];
            if (i == near || (inSelection && selected(n)))
                laneDrag_.push_back({{n.start, n.note}, valueOf(n)});
        }
    }
    const bool dragging = ImGui::IsItemActive() && laneGrab_ >= 0 && laneGrab_ < live.noteLoopCount;
    if (dragging) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        laneDelta_ = valueAt(io.MousePos.y) - valueOf(live.noteLoop[static_cast<std::size_t>(laneGrab_)]);
    }
    auto shown = [&](const NoteInterval& n) {  // its value, as being dragged
        if (dragging)
            for (const auto& [ref, v] : laneDrag_)
                if (ref.start == n.start && ref.note == n.note)
                    return std::clamp(v + laneDelta_, low, top);
        return valueOf(n);
    };
    float lastLabelX = -1e9f;
    for (int i = 0; i < live.noteLoopCount; ++i) {
        const float sx = stemX[static_cast<std::size_t>(i)];
        if (sx < 0)
            continue;
        const NoteInterval& n = live.noteLoop[static_cast<std::size_t>(i)];
        const int v = shown(n);
        // Selected (or under the mouse, or held): bold and violet, its value shown; the others thin and grey.
        const bool sel = selected(n), hot = i == near || i == laneGrab_;
        const ImU32 col = sel ? IM_COL32(0xB0, 0x8C, 0xFF, 255) : hot ? T::kText : chance && v < 100 ? alpha(T::kCyan, 0.8f) : IM_COL32(0x8A, 0x90, 0x98, 255);
        const float ty = yOf(v);
        dl->AddLine(ImVec2(sx, ly1), ImVec2(sx, ty), col, sel || hot ? px(3.2f) : px(1.6f));
        dl->AddCircleFilled(ImVec2(sx, ty), sel || hot ? px(4.5f) : px(3), col);
        if ((sel || hot || (chance && v < 100)) && (hot || sx - lastLabelX > px(26))) {  // a chord's stems: one value, not one over the other
            text(dl, gBold, px(11.5f), sx + px(6), ty - px(8), sel || hot ? T::kText : T::kCyan, std::to_string(v) + (chance ? "%" : ""), H::Left, V::Middle);
            lastLabelX = sx;
        }
    }
    // The note of the stem under the mouse (or held) lights in the roll, next frame.
    laneHot_.reset();
    if (const int hotI = dragging ? laneGrab_ : near; hotI >= 0 && hotI < live.noteLoopCount)
        laneHot_ = LoopNoteRef{live.noteLoop[static_cast<std::size_t>(hotI)].start, live.noteLoop[static_cast<std::size_t>(hotI)].note};
    if (near >= 0 && !dragging) {
        const NoteInterval& n = live.noteLoop[static_cast<std::size_t>(near)];
        ImGui::SetTooltip(chance ? "Chance %d%%" : "Velocity %d", valueOf(n));
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            NoteValueAsk ask{{}, chance, valueOf(n)};
            for (int i = 0; i < live.noteLoopCount; ++i) {
                const NoteInterval& o = live.noteLoop[static_cast<std::size_t>(i)];
                if (i == near || (selected(n) && selected(o)))
                    ask.notes.push_back({o.start, o.note});
            }
            noteValueAsk_ = std::move(ask);
        }
    }
    if (dragging)
        ImGui::SetTooltip(chance ? "Chance %d%%" : "Velocity %d", shown(live.noteLoop[static_cast<std::size_t>(laneGrab_)]));
    if (ImGui::IsItemDeactivated() && laneGrab_ >= 0) {  // let go: the values set
        if (laneDelta_ != 0 && !laneDrag_.empty()) {
            NoteEdit edit;
            for (const auto& [ref, v] : laneDrag_) {
                edit.notes.push_back(ref);
                (chance ? edit.chances : edit.velocities).push_back(std::clamp(v + laneDelta_, low, top));
                (chance ? edit.velocities : edit.chances).push_back(-1);
            }
            noteEdit_ = std::move(edit);
        }
        laneGrab_ = -1;
        laneDrag_.clear();
    }
}

bool PerformanceView::selected(const NoteInterval& n) const {
    for (const LoopNoteRef& r : selection_)
        if (r.start == n.start && r.note == n.note)
            return true;
    return false;
}

// A block without a title bar, like the piano roll's.
void plainBlock(ImDrawList* dl, float x, float y, float w, float h) {
    if (gLook) {
        frame(dl, ImVec2(x, y), ImVec2(x + w, y + h), 0, kNeon);
        return;
    }
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), T::kPanel, px(8));
    dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), T::kBorder, px(8), px(1));
}

// The tonality, for every channel: its name over an octave of keys, the
// scale's notes lit, the root brighter. A click opens the menu choosing it.
void PerformanceView::drawScale(const std::optional<Key>& key, float x, float y, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    plainBlock(dl, x, y, w, h);
    const ImVec2 a(x + px(10), y + px(10)), b(x + w - px(10), y + h - px(10));
    if (b.y - a.y < px(30))
        return;
    std::array<bool, 12> inScale{};
    if (key)
        for (int pc : scalePitchClasses(*key))
            inScale[static_cast<std::size_t>(((pc % 12) + 12) % 12)] = true;
    const int root = key ? key->root : -1;
    screen(dl, a, b, T::kBlue, [&] {
        text(dl, gBold, px(13), (a.x + b.x) * 0.5f, a.y + px(13), key ? T::kIce : T::kDim,
             key ? keyName(*key) : "no scale", H::Center, V::Middle);
        const float kx0 = a.x + px(8), kx1 = b.x - px(8), ky0 = a.y + px(26), ky1 = b.y - px(7);
        const float ww = (kx1 - kx0) / 7.0f;
        static constexpr int kWhites[] = {0, 2, 4, 5, 7, 9, 11};
        static constexpr const char* kNames[] = {"C", "D", "E", "F", "G", "A", "B"};
        for (int i = 0; i < 7; ++i) {
            const int pc = kWhites[i];
            const bool on = inScale[static_cast<std::size_t>(pc)];
            const ImU32 fill = on ? (pc == root ? T::kIce : T::kBlue) : IM_COL32(0x3C, 0x42, 0x4C, 255);
            dl->AddRectFilled(ImVec2(kx0 + static_cast<float>(i) * ww + 1, ky0), ImVec2(kx0 + static_cast<float>(i + 1) * ww - 1, ky1), fill, px(2));
            text(dl, gBold, px(9), kx0 + (static_cast<float>(i) + 0.5f) * ww, ky1 - px(7), on ? IM_COL32(0x10, 0x12, 0x16, 255) : T::kDim,
                 kNames[i], H::Center, V::Middle);
        }
        static constexpr std::pair<int, int> kBlacks[] = {{1, 0}, {3, 1}, {6, 3}, {8, 4}, {10, 5}};  // pitch, white key before it
        for (auto [pc, before] : kBlacks) {
            const bool on = inScale[static_cast<std::size_t>(pc)];
            const float bx = kx0 + static_cast<float>(before + 1) * ww;
            const ImVec2 ba(bx - ww * 0.32f, ky0), bb(bx + ww * 0.32f, ky0 + (ky1 - ky0) * 0.58f);
            dl->AddRectFilled(ba, bb, on ? (pc == root ? T::kIce : T::kBlue) : IM_COL32(0x18, 0x1A, 0x1E, 255), px(2));
            dl->AddRect(ba, bb, IM_COL32(0x0A, 0x0A, 0x0C, 255), px(2), px(1));
        }
    });
    if (hoverButton("##scale", a, b))
        click("scale");
}

// What a lane's loop plays on: its CC, or the Velocity / Transpose its axis is set to.
constexpr int kLaneVelocity = -1, kLaneTranspose = -2, kLaneAftertouch = -3, kLaneDirections = -4;
static int laneTarget(const AxisBinding& axis, int cc) {
    if (axis.enabled && axis.mode == AxisMode::Velocity)
        return kLaneVelocity;
    if (axis.enabled && axis.mode == AxisMode::Transpose)
        return kLaneTranspose;
    if (axis.enabled && axis.mode == AxisMode::Aftertouch)
        return kLaneAftertouch;
    return cc;
}

// A channel's title: its number and name, or CHANNEL and its number.
std::string PerformanceView::channelTitle(int channel) const {
    const std::string& name = channelNames_[static_cast<std::size_t>(std::clamp(channel, 0, kChannelCount - 1))];
    return name.empty() ? "CHANNEL " + std::to_string(channel + 1) : std::to_string(channel + 1) + "  " + name;
}

// The active channel, large, and its name. Its arrows (or the wheel over it)
// go to the previous or next channel; a click in the middle or a right-click
// opens its menu (previous, next, rename).
void PerformanceView::drawChannel(const LiveState& live, float x, float y, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    plainBlock(dl, x, y, w, h);
    const ImVec2 a(x + px(10), y + px(10)), b(x + w - px(10), y + h - px(10));
    if (b.y - a.y < px(30))
        return;
    const std::string& name = channelNames_[static_cast<std::size_t>(std::clamp(live.channel, 0, kChannelCount - 1))];
    const bool hovered = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(a, b);
    screen(dl, a, b, accent_, [&] {
        text(dl, gBold, px(10), a.x + px(9), a.y + px(10), alpha(accent_, 0.7f), "CHANNEL", H::Left, V::Middle);
        const float cx = (a.x + b.x) * 0.5f, midY = (a.y + b.y) * 0.5f + (name.empty() ? px(3) : -px(5));
        const std::string number = std::to_string(live.channel + 1);
        const float size = std::min(px(64), (b.y - a.y) * (name.empty() ? 0.72f : 0.6f));
        for (float r : {px(3), px(1.5f)})  // glow
            for (auto [dx, dy] : {std::pair{-r, 0.0f}, {r, 0.0f}, {0.0f, -r}, {0.0f, r}})
                text(dl, gBold, size, cx + dx, midY + dy, alpha(accent_, 0.18f), number, H::Center, V::Middle);
        text(dl, gBold, size, cx, midY, accent_, number, H::Center, V::Middle);
        if (!name.empty())
            text(dl, gBold, px(16), cx, b.y - px(15), mix(accent_, T::kText, 0.3f), fit(gBold, px(16), name, b.x - a.x - px(50)), H::Center, V::Middle);
        // The arrows: faint, lit while the mouse is over the block.
        const float ay = (a.y + b.y) * 0.5f + px(3), s = px(7);
        const ImU32 col = alpha(accent_, hovered ? 1.0f : 0.3f);
        dl->AddTriangleFilled(ImVec2(a.x + px(10), ay), ImVec2(a.x + px(10) + s, ay - s * 1.3f), ImVec2(a.x + px(10) + s, ay + s * 1.3f), col);
        dl->AddTriangleFilled(ImVec2(b.x - px(10), ay), ImVec2(b.x - px(10) - s, ay - s * 1.3f), ImVec2(b.x - px(10) - s, ay + s * 1.3f), col);
    });
    const MenuTarget target{MenuTarget::Kind::ChannelBlock, live.channel};
    if (gFocusItems)
        focusTargets_.push_back({"##channelblock", target});
    if (hoverButton("##channelblock", a, b)) {
        const float mx = ImGui::GetIO().MousePos.x, third = (b.x - a.x) / 3.0f;
        if (mx < a.x + third)
            channelRequest_ = (live.channel + kChannelCount - 1) % kChannelCount;
        else if (mx > b.x - third)
            channelRequest_ = (live.channel + 1) % kChannelCount;
        else
            menuRequest_ = MenuRequest{target, ImGui::GetIO().MousePos};
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            menuRequest_ = MenuRequest{target, ImGui::GetIO().MousePos};
        const float wheel = ImGui::GetIO().MouseWheel;
        if (wheel != 0.0f)
            channelRequest_ = (live.channel + (wheel > 0 ? 1 : kChannelCount - 1)) % kChannelCount;
    }
}

void PerformanceView::trackFrozenPositions(const LiveState& live) {
    const auto channel = static_cast<std::size_t>(std::clamp(live.channel, 0, 15));
    const bool sameChannel = live.channel == lastChannel_;
    std::uint8_t& known = frozenKnown_[channel];
    for (int a = 0; a < 4; ++a) {  // the stick axes
        const auto bit = static_cast<std::uint8_t>(1u << a);
        if (!(live.frozenAxes & bit)) {
            known = static_cast<std::uint8_t>(known & ~bit);
            continue;
        }
        // Just frozen, or frozen before this view saw it: the stick is there now.
        if (!(known & bit) || (sameChannel && !(lastFrozen_ & bit))) {
            frozenAt_[channel][static_cast<std::size_t>(a)] = stickPosition(live, static_cast<Axis>(a));
            known = static_cast<std::uint8_t>(known | bit);
        }
    }
    lastChannel_ = live.channel;
    lastFrozen_ = live.frozenAxes;
}

void PerformanceView::drawStick(int index, const Mapping& m, const LiveState& live, float x, float y, float w,
                                float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const Axis ax = index == 0 ? Axis::LeftX : Axis::RightX;
    const Axis ay = index == 0 ? Axis::LeftY : Axis::RightY;
    const ImU32 accent = index == 0 ? accent_ : mix(accent_, T::kText, 0.35f);  // the channel's colour
    const auto& bx = m.axes[static_cast<std::size_t>(ax)];
    const auto& by = m.axes[static_cast<std::size_t>(ay)];
    const auto axisBits = static_cast<std::uint8_t>((1u << static_cast<unsigned>(ax)) | (1u << static_cast<unsigned>(ay)));
    const bool frozen = live.frozenAxes & axisBits;
    const ImU32 color = frozen ? T::kIce : accent;

    const float top = panel(dl, x, y, w, h, index == 0 ? "LEFT STICK" : "RIGHT STICK", live.connected && (bx.enabled || by.enabled));
    const ScreenBox s = screenBox(x, top, w, h);

    const float sx = smooth(index * 4 + 0, stickPosition(live, ax), 18.0f);
    const float sy = smooth(index * 4 + 1, stickPosition(live, ay), 18.0f);
    screen(dl, s.a, s.b, accent, [&] {
        const ImVec2 c((s.a.x + s.b.x) * 0.5f, (s.a.y + s.b.y) * 0.5f);
        const float rw = (s.b.x - s.a.x) * 0.5f, rh = (s.b.y - s.a.y) * 0.5f;
        dl->AddLine(ImVec2(s.a.x, c.y), ImVec2(s.b.x, c.y), alpha(accent, 0.12f));
        dl->AddLine(ImVec2(c.x, s.a.y), ImVec2(c.x, s.b.y), alpha(accent, 0.12f));
        dl->AddCircle(c, rh * 0.8f, alpha(accent, 0.10f), 48);
        auto place = [&](float px_, float py_, float& radius) {
            const float deflection = std::min(1.0f, std::sqrt(px_ * px_ + py_ * py_));
            radius = rh * (0.20f + 0.12f * deflection);
            return ImVec2(c.x + px_ * (rw - radius * 1.4f), c.y + py_ * (rh - radius * 1.4f));
        };
        float r = 0;
        const ImVec2 pos = place(sx, sy, r);
        bool away = false;
        if (frozen) {
            // The spot where it froze stays marked, in the stick's color, until it thaws.
            const auto& at = frozenAt_[static_cast<std::size_t>(std::clamp(live.channel, 0, 15))];
            const bool fx = live.frozenAxes & (1u << static_cast<unsigned>(ax));
            const bool fy = live.frozenAxes & (1u << static_cast<unsigned>(ay));
            const float gx = fx ? at[static_cast<std::size_t>(ax)] : sx;
            const float gy = fy ? at[static_cast<std::size_t>(ay)] : sy;
            float gr = 0;
            const ImVec2 g = place(gx, gy, gr);
            if (fx)
                dl->AddLine(ImVec2(g.x, s.a.y), ImVec2(g.x, s.b.y), alpha(accent, 0.6f), px(1.2f));
            if (fy)
                dl->AddLine(ImVec2(s.a.x, g.y), ImVec2(s.b.x, g.y), alpha(accent, 0.6f), px(1.2f));
            ghost(dl, g, gr, accent, 1.0f + std::abs(gx) * 0.35f, 1.0f + std::abs(gy) * 0.35f);
            away = std::abs(gx - sx) > 0.06f || std::abs(gy - sy) > 0.06f;
        }
        blob(dl, pos, r, color, time_ * (frozen ? 0.2 : 1.0), 1.0f + std::abs(sx) * 0.35f, 1.0f + std::abs(sy) * 0.35f);
        if (frozen)
            badge(dl, gBold, px(12), c.x, s.b.y - px(30), px(22), away ? "FROZEN  \xC2\xB7  find the spot" : "FROZEN",
                  T::kIce, alpha(T::kIce, 0.16f), T::kIce);
    });
    if (live.stretchHeld)
        shiftModeBadge(dl, s.a, s.b, live.stickShapes[static_cast<std::size_t>(index)], accent);
    if (hoverButton(index == 0 ? "##stickL" : "##stickR", s.a, s.b))
        click(index == 0 ? "axes:left_x,left_y" : "axes:right_x,right_y");

    // What the axes send: their CCs, as chips (ice blue while frozen).
    const float midiY = s.b.y + px(18);
    section(dl, x, w, midiY, "MIDI");
    const float chipTop = midiY + px(12), chipH = px(20);
    const float cw = (w - px(30)) * 0.5f;
    auto axisChip = [&](float cx0, const AxisBinding& b, Axis a, const char* name) {
        const std::string label = std::string(name) + "  " + axisTarget(b, live) + (b.invert ? "  inv" : "");
        badge(dl, gCondensed, px(13), cx0 + cw * 0.5f, chipTop, chipH, label, T::kText, alpha(frozen ? T::kIce : accent, 0.22f),
              b.enabled ? (frozen ? T::kIce : accent) : T::kDim);
        const std::string spec = "axis:" + std::string(toString(a));
        if (hoverButton(("##" + spec).c_str(), ImVec2(cx0, chipTop - px(2)), ImVec2(cx0 + cw, chipTop + chipH + px(2))))
            click(spec);
    };
    axisChip(x + px(12), bx, ax, "X");
    axisChip(x + px(18) + cw, by, ay, "Y");

    // Freeze: which button freezes these axes, and whether they are frozen.
    const auto button = freezeButton(m, axisBits);
    const float fy = chipTop + chipH + px(8), fh = px(28);
    if (fy + fh > y + h - px(10))
        return;
    row(dl, x + px(12), fy, w - px(24), fh, frozen ? alpha(T::kIce, 0.18f) : T::kRow, frozen ? T::kIce : T::kRowBorder);
    const ImVec2 dot(x + px(28), fy + fh * 0.5f);
    if (frozen)
        dl->AddCircleFilled(dot, px(5.5f), T::kIce);
    else
        dl->AddCircle(dot, px(5.5f), T::kIce, 0, px(2));
    text(dl, gBold, px(13), x + px(42), fy + fh * 0.5f, T::kText, button ? label(*button) : "no freeze button", H::Left, V::Middle);
    text(dl, frozen ? gBold : gMedium, px(12), x + w - px(22), fy + fh * 0.5f, frozen ? T::kIce : T::kLabel,
         frozen ? "frozen" : "free", H::Right, V::Middle);
    if (button && hoverButton(index == 0 ? "##freezeL" : "##freezeR", ImVec2(x + px(12), fy), ImVec2(x + w - px(12), fy + fh)))
        click("button:" + std::string(toString(*button)));

    // Loop: the movement a Loop record button captured from this stick.
    const float loopY = s.b.y + loopOffset();
    if (y + h - px(10) - (loopY + px(10)) < px(28))
        return;
    const LiveState::Loop& loop = live.loops[static_cast<std::size_t>(index)];
    const LoopBinding& lb = m.loops[static_cast<std::size_t>(index)];
    const LaneLook lanes[2] = {
        {&loop.lanes[0], Engine::trackOf(index, 0), accent, "X", bx.enabled, bx.invert, false, laneTarget(bx, loopCc(lb, bx, 0)), lb.steps[0]},
        {&loop.lanes[1], Engine::trackOf(index, 1), mix(accent, T::kText, 0.5f), "Y", by.enabled, by.invert, false, laneTarget(by, loopCc(lb, by, 1)), lb.steps[1]}};
    drawLoopPanel(dl, x, w, loopY, y + h - px(10), loop.status, lb.playback, lanes, 2, accent, artFor(live.channel, index),
                  "REC", index == 0 ? "##loopL" : "##loopR", index == 0 ? "loop:0" : "loop:1", index);
}

// A LOOP panel: its header (state, playback), and a lane per axis loop, each
// across the whole box on its own time scale.
void PerformanceView::drawLoopPanel(ImDrawList* dl, float x, float w, float loopY, float bottom, const LoopStatus& st,
                                    LoopPlayback playback, const LaneLook* lanes, int laneCount, ImU32 color, int art,
                                    const char* waitStatus, const char* id, const std::string& spec, int lockSource) {
    const bool recording = st.state == LoopStatus::State::Recording;
    const bool playing = st.state == LoopStatus::State::Playing;
    std::uint16_t tracks = 0;
    for (int k = 0; k < laneCount; ++k)
        tracks = static_cast<std::uint16_t>(tracks | (1u << lanes[k].track));

    // Header: LOOP ——— status. Each lane shows its own length.
    const float size = px(11);
    text(dl, gBold, size, x + px(12), loopY, T::kDim, "LOOP", H::Left, V::Middle);
    std::string status;
    ImU32 statusColor = T::kDim;
    if (recording) {
        int recorded = 0;  // the longest lane recording, not one already playing
        for (int k = 0; k < laneCount; ++k)
            if (lanes[k].lane->status.state == LoopStatus::State::Recording)
                recorded = std::max(recorded, lanes[k].lane->status.length);
        char secondsText[24];
        std::snprintf(secondsText, sizeof secondsText, "REC  %.1f s", static_cast<double>(recorded) / Engine::kLoopRateHz);
        status = secondsText;
        statusColor = T::kRed;
    } else if (st.waiting) {
        status = waitStatus;
        statusColor = T::kRed;
    } else if (playing) {
        status = playback == LoopPlayback::Forward    ? "FWD"
                 : playback == LoopPlayback::Reverse  ? "REV"
                 : playback == LoopPlayback::Envelope ? "ENV"
                                                      : "B&F";
        statusColor = color;
    }
    const float statusX = x + w - px(12) - textWidth(gBold, px(10), status);
    if (!status.empty())
        text(dl, gBold, px(10), statusX, loopY, statusColor, status, H::Left, V::Middle);
    const float iconX = statusX - px(9);
    if (recording || st.waiting) {
        dl->AddCircleFilled(ImVec2(iconX, loopY), px(3.5f), alpha(T::kRed, recording ? 1.0f : 0.6f));
    } else if (playing) {
        auto arrow = [&](float cx, bool left) {
            const float s2 = px(3.5f);
            if (left)
                dl->AddTriangleFilled(ImVec2(cx - s2, loopY), ImVec2(cx + s2, loopY - s2 * 1.2f), ImVec2(cx + s2, loopY + s2 * 1.2f), color);
            else
                dl->AddTriangleFilled(ImVec2(cx + s2, loopY), ImVec2(cx - s2, loopY - s2 * 1.2f), ImVec2(cx - s2, loopY + s2 * 1.2f), color);
        };
        if (playback == LoopPlayback::BackAndForth) {
            arrow(iconX - px(4), true);
            arrow(iconX + px(3), false);
        } else {
            arrow(iconX, playback == LoopPlayback::Reverse);
        }
    }
    const float ruleEnd = status.empty() ? x + w - px(12) : iconX - px(playback == LoopPlayback::BackAndForth && playing ? 14 : 10);
    float ruleStart = x + px(16) + textWidth(gBold, size, "LOOP");
    if (st.locked) {
        drawLock(dl, ruleStart - px(1), loopY - px(0.5f), px(11), color);
        ruleStart += px(14);
    }
    if (ruleEnd > ruleStart)
        dl->AddLine(ImVec2(ruleStart, loopY), ImVec2(ruleEnd, loopY), IM_COL32(0x40, 0x44, 0x4B, 255), px(1));

    // Empty, one box with its idle animation; otherwise a box per lane, its
    // border telling its state.
    const ImVec2 ga(x + px(12), loopY + px(10)), gb(x + w - px(12), bottom);
    if (!recording && !playing && !st.waiting) {
        idleArt(dl, art, ga, gb, time_);
    }
    std::array<std::pair<ImVec2, ImVec2>, 4> laneBoxes{};
    laneClearHovered_.reset();
    if (recording || playing || st.waiting) {
        const float gap = px(4);
        const float laneH = (gb.y - ga.y - gap * static_cast<float>(laneCount - 1)) / static_cast<float>(std::max(laneCount, 1));
        for (int k = 0; k < laneCount; ++k) {
            const float top = ga.y + (laneH + gap) * static_cast<float>(k);
            const ImVec2 la(ga.x, top), lb(gb.x, top + laneH);
            laneBoxes[static_cast<std::size_t>(k)] = {la, lb};
            const LoopStatus& ls = lanes[k].lane->status;
            dl->AddRectFilled(la, lb, kGraph, px(4));
            const bool lanePlays = ls.state == LoopStatus::State::Playing;
            if (ls.locked && lanePlays)
                drawLockedBorder(dl, la, lb, lanes[k].color, px(4));
            else
                dl->AddRect(la, lb,
                            ls.state == LoopStatus::State::Recording ? T::kRed
                            : ls.waiting && lanes[k].enabled         ? alpha(T::kRed, 0.5f)
                            : lanePlays                              ? alpha(lanes[k].color, 0.45f)
                                                                     : IM_COL32(0x2A, 0x2D, 0x32, 255),
                            px(4), px(1.3f));
            drawLane(dl, la, lb, lanes[k]);
        }
    }
    // Shift / Ctrl + wheel over the header: every lane.
    stretchWheel(tracks, ImVec2(ga.x, loopY - px(6)), ImVec2(gb.x, ga.y));
    const bool hasLanes = recording || playing || st.waiting;
    gNoFocus = hasLanes;  // the edit cursor goes to its lanes instead
    const bool panelClicked = hoverButton(id, ImVec2(ga.x, loopY - px(6)), gb);
    gNoFocus = false;
    if (panelClicked) {
        if (laneClearHovered_)  // a lane's x
            clearRequest_ = laneClearHovered_;
        else
            click(spec);
    }
    // A right-click: the menu of a lane's axis, on the header of all of them.
    const ImVec2 ha(ga.x, loopY - px(6)), hb(gb.x, hasLanes ? ga.y : gb.y);  // empty: the whole panel
    menuOnRightClick(MenuTarget{MenuTarget::Kind::Panel, 0, 0, lockSource, -1, spec}, playing, st.locked, &ha, &hb);
    if (hasLanes)
        for (int k = 0; k < laneCount; ++k) {
            const LoopStatus& ls = lanes[k].lane->status;
            const auto& [la, lb] = laneBoxes[static_cast<std::size_t>(k)];
            const MenuTarget target{MenuTarget::Kind::Lane, 0, 0, Engine::sourceOfTrack(lanes[k].track), Engine::axisOfTrack(lanes[k].track), spec};
            menuOnRightClick(target, ls.state == LoopStatus::State::Playing, ls.locked, &la, &lb);
            if (focusable("##lane" + std::to_string(lanes[k].track), la, lb, target))
                click(spec);
        }
}

// One axis loop in its lane: its curve over its whole length (in steps, the
// staircase it plays, the recorded curve faint behind), the playhead, its
// name and CC, its length, stretch and amplitude. Shift / Ctrl + wheel over it
// stretches or amplifies it alone.
void PerformanceView::drawLane(ImDrawList* dl, ImVec2 a, ImVec2 b, const LaneLook& look) {
    const LiveState::Lane& lane = *look.lane;
    const LoopStatus& st = lane.status;
    const bool recording = st.state == LoopStatus::State::Recording;
    const bool playing = st.state == LoopStatus::State::Playing;
    const auto bit = static_cast<std::uint16_t>(1u << look.track);
    const float midY = (a.y + b.y) * 0.5f;
    const float small = std::min(px(10), (b.y - a.y) * 0.32f);
    const float nameY = a.y + std::min(px(10), (b.y - a.y) * 0.3f);
    if (st.state == LoopStatus::State::Empty || lane.points < 2) {
        // Its name, and why it holds nothing.
        text(dl, gBold, small, a.x + px(7), nameY, look.enabled ? alpha(look.color, 0.6f) : T::kDim, look.name, H::Left, V::Middle);
        const char* why = !look.enabled ? "not enabled  \xC2\xB7  not recorded" : st.waiting ? "ready" : "no loop";
        text(dl, gMedium, small, (a.x + b.x) * 0.5f, midY, st.waiting && look.enabled ? alpha(T::kRed, 0.7f) : T::kDim, why, H::Center,
             V::Middle);
        return;
    }
    const float seconds = static_cast<float>(st.length) / Engine::kLoopRateHz;
    const float lx0 = a.x + px(6);
    // Over the whole lane whatever its length, even while it records (the newest at the right).
    const float lx1 = b.x - px(6);
    const float ly0 = a.y + px(4), ly1 = b.y - px(4);
    // Around its middle, with another amplitude; on the grid's levels, in steps.
    float lo = 1, hi = 0;
    for (int i = 0; i < lane.points; ++i)
        if (lane.on[static_cast<std::size_t>(i)]) {
            lo = std::min(lo, static_cast<float>(lane.v[static_cast<std::size_t>(i)]) / 255.0f);
            hi = std::max(hi, static_cast<float>(lane.v[static_cast<std::size_t>(i)]) / 255.0f);
        }
    const float centre = lo <= hi ? (lo + hi) * 0.5f : 0.5f;
    // Its amplitude, times what the loop modulating it gives now.
    const bool modulated = playing && st.modSource >= 0;
    const float amp = playing ? static_cast<float>(st.amplitude) / 100.0f * (modulated ? st.modFactor : 1.0f) : 1.0f;
    const bool steps = playing && lane.stepSamples > 0;
    const float levels = static_cast<float>(std::clamp(look.steps.levels, 2, 128) - 1);
    const float offset = playing ? static_cast<float>(st.offset) / 100.0f : 0.0f;
    // `shifted`: with its offset (not the faint curve as recorded).
    auto value = [&](int i, float scale, bool stepped, bool shifted = true) {
        float v = Engine::shapeAmplitude(static_cast<float>(lane.v[static_cast<std::size_t>(i)]) / 255.0f, centre, scale);
        if (shifted)
            v = Engine::shapeOffset(v, offset);
        if (stepped)
            v = std::round(v * levels) / levels;
        // What the loop sends: a finger's Y the other way up, an inverted axis upside down.
        if (look.flip)
            v = 1.0f - v;
        return look.invert ? 1.0f - v : v;
    };
    auto yOf = [&](float v) { return ly1 - v * (ly1 - ly0); };
    auto xOfPoint = [&](int i) { return lx0 + (lx1 - lx0) * static_cast<float>(i) / static_cast<float>(lane.points - 1); };
    auto polyline = [&](float scale, ImU32 col, float thickness, bool shifted = true) {  // broken where a finger was lifted
        for (int i = 1; i < lane.points; ++i)
            if (lane.on[static_cast<std::size_t>(i)] && lane.on[static_cast<std::size_t>(i - 1)])
                dl->AddLine(ImVec2(xOfPoint(i - 1), yOf(value(i - 1, scale, false, shifted))), ImVec2(xOfPoint(i), yOf(value(i, scale, false, shifted))),
                            col, thickness);
    };
    const int lastSample = std::max(st.length - 1, 1);
    auto pointOf = [&](int sample) { return std::clamp(static_cast<int>(std::lround(static_cast<float>(sample) / static_cast<float>(lastSample) *
                                                                                    static_cast<float>(lane.points - 1))),
                                                       0, lane.points - 1); };
    auto xOfSample = [&](int sample) { return lx0 + (lx1 - lx0) * static_cast<float>(sample) / static_cast<float>(lastSample); };
    if (steps) {
        // The grid, where its steps leave room; the curve as recorded; the staircase played.
        const int step = lane.stepSamples;
        if (xOfSample(step) - lx0 >= px(5))
            for (int s = step; s < st.length; s += step)
                dl->AddLine(ImVec2(xOfSample(s), a.y + px(2)), ImVec2(xOfSample(s), b.y - px(2)), IM_COL32(255, 255, 255, 18), px(1));
        polyline(1.0f, alpha(look.color, 0.22f), px(1.3f), false);
        float previous = -1;
        for (int s = 0; s < st.length; s += step) {
            const int i = pointOf(s);
            if (!lane.on[static_cast<std::size_t>(i)]) {
                previous = -1;
                continue;
            }
            const float y = yOf(value(i, amp, true));
            const float x0 = xOfSample(s), x1 = xOfSample(std::min(s + step, lastSample));
            if (previous >= 0)
                dl->AddLine(ImVec2(x0, previous), ImVec2(x0, y), look.color, px(1.8f));
            dl->AddLine(ImVec2(x0, y), ImVec2(x1, y), look.color, px(1.8f));
            previous = y;
        }
    } else {
        if (amp != 1.0f || offset != 0.0f)
            polyline(1.0f, alpha(look.color, 0.22f), px(1.3f), false);
        polyline(amp, look.color, px(1.8f));
    }
    if (modulated) {  // the band the loop modulating it leaves it now, dashed in that loop's colour
        const ImU32 tone = alpha(trackColor(st.modSource), 0.8f);
        for (float v : {lo, hi}) {
            float e = Engine::shapeOffset(Engine::shapeAmplitude(v, centre, amp), offset);
            if (look.flip)
                e = 1.0f - e;
            const float y = yOf(look.invert ? 1.0f - e : e);
            for (float x = lx0; x < lx1; x += px(7))
                dl->AddLine(ImVec2(x, y), ImVec2(std::min(x + px(4), lx1), y), tone, px(1.2f));
        }
    }
    if (recording) {
        dl->AddLine(ImVec2(lx1, a.y + px(2)), ImVec2(lx1, b.y - px(2)), alpha(T::kRed, 0.8f), px(1.3f));
    } else if (playing) {
        const float hx = xOfSample(std::clamp(st.position, 0, lastSample));
        dl->AddLine(ImVec2(hx, a.y + px(2)), ImVec2(hx, b.y - px(2)), IM_COL32(255, 255, 255, 170), px(1.3f));
        int i = pointOf(st.position);
        if (steps)
            i = pointOf(st.position / lane.stepSamples * lane.stepSamples);
        if (lane.on[static_cast<std::size_t>(i)]) {
            const ImVec2 p(hx, yOf(value(i, amp, steps)));
            dl->AddCircleFilled(p, px(3), look.color);
            dl->AddCircle(p, px(3), IM_COL32_WHITE, 0, px(1));
        }
    }
    // Its name, top left; its length (and stretch, amplitude), top right; its CC, bottom right.
    text(dl, gBold, small, a.x + px(7), nameY, look.color, look.name, H::Left, V::Middle);
    if (st.locked) {
        drawLock(dl, a.x + px(11) + textWidth(gBold, small, look.name), nameY - px(0.5f), small, look.color);
    } else if (playing && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseHoveringRect(a, b)) {
        // The lane under the mouse: an x by its name clears it alone.
        const float r = std::max(small * 0.55f, px(5));
        const ImVec2 xc(a.x + px(14) + textWidth(gBold, small, look.name) + r, nameY);
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const bool over = std::hypot(mouse.x - xc.x, mouse.y - xc.y) <= r + px(2);
        dl->AddCircleFilled(xc, r, over ? IM_COL32(0x8A, 0x2A, 0x32, 255) : IM_COL32(0x46, 0x1E, 0x22, 255));
        dl->AddCircle(xc, r, T::kRed, 0, px(1));
        const float q = r * 0.45f;
        dl->AddLine(ImVec2(xc.x - q, xc.y - q), ImVec2(xc.x + q, xc.y + q), T::kText, px(1.4f));
        dl->AddLine(ImVec2(xc.x + q, xc.y - q), ImVec2(xc.x - q, xc.y + q), T::kText, px(1.4f));
        if (over) {
            laneClearHovered_ = LockRequest{Engine::sourceOfTrack(look.track), Engine::axisOfTrack(look.track)};
            ImGui::SetTooltip("Clear %s's loop", look.name);
        }
    }
    // A modulation: bottom left, the loop modulating it (and how deep), else the ones it modulates.
    if (playing && b.y - a.y >= px(30) && (st.modSource >= 0 || st.modTargets != 0)) {
        const bool target = st.modSource >= 0;
        std::string badge;
        int first = -1, count = 0;
        if (target) {
            badge = std::string(trackShortName(st.modSource)) + " \xE2\x80\xBA AMP " + std::to_string(st.modDepth) + "%";
        } else {
            for (int t = 0; t < Engine::kNoteTrack; ++t)
                if ((st.modTargets >> t) & 1u) {
                    badge += (count++ ? " \xC2\xB7 " : "\xE2\x80\xBA ") + std::string(trackShortName(t));
                    first = first < 0 ? t : first;
                }
            if (textWidth(gBold, small, badge) > (b.x - a.x) * 0.55f)  // no room: how many
                badge = "\xE2\x80\xBA " + std::to_string(count) + " loops";
        }
        const ImU32 tone = trackColor(target ? st.modSource : first);
        const float bw = textWidth(gBold, small, badge) + px(10);
        const ImVec2 pa(a.x + px(4), b.y - small - px(7)), pb(a.x + px(4) + bw, b.y - px(3));
        dl->AddRectFilled(pa, pb, IM_COL32(0x14, 0x16, 0x19, 220), px(6));
        dl->AddRect(pa, pb, alpha(tone, 0.8f), px(6), px(1));
        text(dl, gBold, small, (pa.x + pb.x) * 0.5f, (pa.y + pb.y) * 0.5f, mix(tone, T::kText, 0.4f), badge, H::Center, V::Middle);
    }
    if (b.y - a.y >= px(30)) {
        std::string cc = look.cc == kLaneVelocity ? "VEL" : look.cc == kLaneTranspose ? "TR" : look.cc == kLaneAftertouch ? "AT" : look.cc == kLaneDirections ? "" : "CC " + std::to_string(look.cc);
        if (playing && st.modTargets != 0 && !st.modSendsCc)
            cc = "MOD";  // it only modulates
        const float ccW = textWidth(gCondensed, small, cc) + px(10);
        const ImVec2 pa(b.x - px(4) - ccW, b.y - small - px(7)), pb(b.x - px(4), b.y - px(3));
        dl->AddRectFilled(pa, pb, IM_COL32(0x14, 0x16, 0x19, 200), px(6));
        dl->AddRect(pa, pb, alpha(look.color, 0.7f), px(6), px(1));
        text(dl, gCondensed, small, (pa.x + pb.x) * 0.5f, (pa.y + pb.y) * 0.5f, T::kText, cc, H::Center, V::Middle);
    }
    if (playing) {
        const std::string length = st.beats > 0 ? beatsText(st.beats, beatsPerBar_) : durationText(seconds * Engine::stretchFactor(st.stretch));
        const float chipY = nameY;
        float right = drawChip(dl, b.x - px(4), chipY, length, look.color) - px(4);
        // The stretch and the amplitude too, where they fit right of its name (and its lock or x).
        const float limit = a.x + px(7) + textWidth(gBold, small, look.name) + px(24);
        auto fits = [&](const std::string& label) { return right - (textWidth(gBold, px(10), label) + px(10)) >= limit; };
        if (b.y - a.y >= px(34)) {
            if (st.stretch != 0 && fits(stretchText(st.stretch)))
                right = drawStretchChip(dl, right, chipY, st.stretch, look.color) - px(4);
            if (st.amplitude != 100 && fits("AMP " + std::to_string(st.amplitude) + "%"))
                drawAmplitudeChip(dl, right, chipY, st.amplitude, look.color);
        }
        drawStretchGauge(dl, a, b, bit, st.stretch, look.color);
        drawAmplitudeGauge(dl, a, b, bit, st.amplitude, look.color);
        drawOffsetGauge(dl, a, b, bit, st.offset, look.color);
    } else if (recording) {  // how long it is so far
        drawChip(dl, b.x - px(4), nameY, durationText(seconds), T::kRed);
    }
    stretchWheel(bit, a, b);
}

void PerformanceView::drawTriggers(const Mapping& m, const LiveState& live, float x, float y, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& bl = m.axes[static_cast<std::size_t>(Axis::LeftTrigger)];
    const auto& br = m.axes[static_cast<std::size_t>(Axis::RightTrigger)];
    const auto& dl2 = m.buttons[static_cast<std::size_t>(Button::LeftTrigger)];
    const auto& dr2 = m.buttons[static_cast<std::size_t>(Button::RightTrigger)];
    const float top = panel(dl, x, y, w, h, "TRIGGERS", live.connected && (bl.enabled || br.enabled || dl2.isSet() || dr2.isSet()));
    const ScreenBox s = screenBox(x, top, w, h);
    const float vl = smooth(8, axisPosition01(live, Axis::LeftTrigger), 20.0f);
    const float vr = smooth(9, axisPosition01(live, Axis::RightTrigger), 20.0f);
    const bool soundL = live.isSounding(Engine::slotOf(Button::LeftTrigger));
    const bool soundR = live.isSounding(Engine::slotOf(Button::RightTrigger));

    screen(dl, s.a, s.b, accent_, [&] {
        const float W = s.b.x - s.a.x, Hh = s.b.y - s.a.y;
        const float base = s.b.y - Hh * 0.12f, travel = Hh * 0.72f;
        const float ty = base - travel * Engine::kTriggerPress;
        for (float dx = s.a.x; dx < s.b.x; dx += px(9))
            dl->AddLine(ImVec2(dx, ty), ImVec2(dx + px(5), ty), alpha(accent_, 0.55f), px(1.2f));
        auto envelope = [&](float x0, float x1, float v, bool on, const char* name) {
            const float peak = base - travel * v;
            const ImVec2 pts[] = {{x0, base}, {x0 + (x1 - x0) * 0.25f, peak}, {x0 + (x1 - x0) * 0.6f, peak}, {x1, base}};
            const ImU32 col = on ? accent_ : IM_COL32(0xA9, 0xA1, 0xA6, 255);
            dl->AddConvexPolyFilled(pts, 4, alpha(col, 0.20f + 0.25f * v));
            dl->AddPolyline(pts, 4, col, px(2.2f));
            text(dl, gBold, px(13), (x0 + x1) * 0.5f, s.a.y + px(8), on ? T::kText : T::kLabel, name, H::Center);
        };
        envelope(s.a.x + W * 0.04f, s.a.x + W * 0.48f, vl, soundL, label(Button::LeftTrigger).c_str());
        envelope(s.a.x + W * 0.52f, s.a.x + W * 0.96f, vr, soundR, label(Button::RightTrigger).c_str());
    });
    if (hoverButton("##triggers", s.a, s.b))
        click("axes:left_trigger,right_trigger");

    // Per trigger: the CC it sends, and what it plays as a button (lit while it sounds).
    float rowY = s.b.y + px(18);
    section(dl, x, w, rowY, "MIDI");
    rowY += px(12);
    const ImU32 pinkLight = mix(accent_, T::kText, 0.5f);
    auto triggerRow = [&](float ry, Axis a, Button b, const AxisBinding& ab, const TriggerBinding& t, bool on) {
        const float rh = px(28), midY = ry + rh * 0.5f;
        text(dl, gBold, px(12), x + px(12), midY, T::kLabel, label(a == Axis::LeftTrigger ? Button::LeftTrigger : Button::RightTrigger), H::Left, V::Middle);
        const float ccX0 = x + px(38), ccW = px(52);
        badge(dl, gCondensed, px(13), ccX0 + ccW * 0.5f, midY - px(10), px(20), axisTarget(ab, live),
              T::kText, alpha(accent_, 0.22f), ab.enabled ? accent_ : T::kDim);
        const std::string axisSpec = "axes:left_trigger,right_trigger";
        if (hoverButton(a == Axis::LeftTrigger ? "##l2cc" : "##r2cc", ImVec2(ccX0, ry), ImVec2(ccX0 + ccW, ry + rh)))
            click(axisSpec);
        const float bx0 = ccX0 + ccW + px(6), bx1 = x + w - px(12);
        row(dl, bx0, midY - px(10), bx1 - bx0, px(20), on ? alpha(accent_, 0.35f) : T::kRow, on ? accent_ : T::kRowBorder);
        const std::string action = t.isSet() ? "button: " + compact(t, flats_) : "button: -";
        text(dl, gCondensed, px(13), (bx0 + bx1) * 0.5f, midY, on ? T::kText : T::kLabel,
             fit(gCondensed, px(13), action, bx1 - bx0 - px(8)), H::Center, V::Middle);
        if (hoverButton(b == Button::LeftTrigger ? "##l2" : "##r2", ImVec2(bx0, ry), ImVec2(bx1, ry + rh)))
            click(b == Button::LeftTrigger ? "button:left_trigger" : "button:right_trigger");
    };
    triggerRow(rowY, Axis::LeftTrigger, Button::LeftTrigger, bl, dl2, soundL);
    triggerRow(rowY + px(30), Axis::RightTrigger, Button::RightTrigger, br, dr2, soundR);

    // Loop: the triggers' travel a Loop record button captured, L2 and R2.
    const float loopY = s.b.y + loopOffset();
    if (y + h - px(10) - (loopY + px(10)) < px(28))
        return;
    constexpr int kTriggers = static_cast<int>(LoopSource::Triggers);
    const LiveState::Loop& loop = live.loops[static_cast<std::size_t>(kTriggers)];
    const LoopBinding& lb = m.loops[static_cast<std::size_t>(kTriggers)];
    const std::string leftName = label(Button::LeftTrigger), rightName = label(Button::RightTrigger);
    const LaneLook lanes[2] = {{&loop.lanes[0], Engine::trackOf(kTriggers, 0), accent_, leftName.c_str(), bl.enabled, bl.invert, false, laneTarget(bl, loopCc(lb, bl, 0)), lb.steps[0]},
                               {&loop.lanes[1], Engine::trackOf(kTriggers, 1), pinkLight, rightName.c_str(), br.enabled, br.invert, false, laneTarget(br, loopCc(lb, br, 1)), lb.steps[1]}};
    drawLoopPanel(dl, x, w, loopY, y + h - px(10), loop.status, lb.playback, lanes, 2, accent_, artFor(live.channel, 2),
                  "REC", "##looptriggers", "loop:" + std::to_string(kTriggers), kTriggers);
}

void PerformanceView::drawDpad(const Mapping& m, const LiveState& live, float x, float y, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    bool any = false;
    for (const auto& t : m.dpad)
        any |= t.isSet();
    const float top = panel(dl, x, y, w, h, "D-PAD", live.connected && any);
    const ScreenBox s = screenBox(x, top, w, h);
    const auto current = liveHat(live);
    static constexpr std::optional<HatDir> kGrid[3][3] = {
        {HatDir::UpLeft, HatDir::Up, HatDir::UpRight},
        {HatDir::Left, std::nullopt, HatDir::Right},
        {HatDir::DownLeft, HatDir::Down, HatDir::DownRight},
    };

    screen(dl, s.a, s.b, IM_COL32(0x9A, 0x9A, 0xA4, 255), [&] {
        // Isometric cubes; the direction played rises and turns red.
        const float W = s.b.x - s.a.x, Hh = s.b.y - s.a.y;
        const float sz = std::min(W / 7.0f, Hh / 5.6f);
        const ImVec2 c((s.a.x + s.b.x) * 0.5f, s.a.y + Hh * 0.30f);
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                const auto dir = kGrid[row][col];
                const int id = 20 + row * 3 + col;
                const bool active = dir && current == dir;
                const bool sounding = dir && live.isSounding(Engine::slotOf(*dir));
                const float lift = smooth(id, active ? 1.0f : sounding ? 0.45f : 0.0f, 16.0f) * sz * 0.9f;
                const ImVec2 base(c.x + static_cast<float>(col - row) * sz, c.y + static_cast<float>(col + row) * sz * 0.5f);
                const float depth = sz * 0.55f + lift;
                const ImVec2 tp(base.x, base.y - lift);
                ImU32 face = dir ? IM_COL32(0xE6, 0xE6, 0xEA, 255) : IM_COL32(0x6E, 0x6E, 0x74, 255);
                if (dir && !m.dpad[static_cast<std::size_t>(*dir)].isSet())
                    face = IM_COL32(0x96, 0x96, 0x9B, 255);
                face = mix(face, accent_, smooth(id + 10, active ? 1.0f : sounding ? 0.6f : 0.0f, 12.0f));
                const ImVec2 t0(tp.x, tp.y - sz * 0.5f), t1(tp.x + sz, tp.y), t2(tp.x, tp.y + sz * 0.5f), t3(tp.x - sz, tp.y);
                const ImVec2 left[] = {t3, t2, ImVec2(t2.x, t2.y + depth), ImVec2(t3.x, t3.y + depth)};
                const ImVec2 right[] = {t2, t1, ImVec2(t1.x, t1.y + depth), ImVec2(t2.x, t2.y + depth)};
                const ImVec2 topFace[] = {t0, t1, t2, t3};
                dl->AddConvexPolyFilled(left, 4, shade(face, 0.62f));
                dl->AddConvexPolyFilled(right, 4, shade(face, 0.42f));
                dl->AddConvexPolyFilled(topFace, 4, face);
            }
        }
        if (current) {
            const float band = px(28);
            dl->AddRectFilled(ImVec2(s.a.x, s.b.y - band), s.b, IM_COL32(0, 0, 0, 170));
            const std::string caption = label(*current) + "  ·  " + compact(m.dpad[static_cast<std::size_t>(*current)], flats_);
            text(dl, gBold, px(14), (s.a.x + s.b.x) * 0.5f, s.b.y - band * 0.5f, T::kText,
                 fit(gBold, px(14), caption, W - px(12)), H::Center, V::Middle);
        }
    });
    if (hoverButton("##dpadscreen", s.a, s.b) && current)
        click("dpad:" + std::string(toString(*current)));

    // The eight directions and what they play, as on the pad: a chip each
    // around its centre, its arrow then its binding.
    struct Spot {
        HatDir dir;
        int dx, dy;  // screen: y down
    };
    static constexpr Spot kSpots[3][3] = {{{HatDir::UpLeft, -1, -1}, {HatDir::Up, 0, -1}, {HatDir::UpRight, 1, -1}},
                                          {{HatDir::Left, -1, 0}, {HatDir::Up, 0, 0}, {HatDir::Right, 1, 0}},
                                          {{HatDir::DownLeft, -1, 1}, {HatDir::Down, 0, 1}, {HatDir::DownRight, 1, 1}}};
    const float midiY = s.b.y + px(18);
    section(dl, x, w, midiY, "MIDI");
    const float loopY = s.b.y + loopOffset();
    const float gy0 = midiY + px(10), gy1 = loopY - px(14), gap = px(3);
    const float cw = (w - px(24) - 2 * gap) / 3, ch = std::min(px(24), (gy1 - gy0 - 2 * gap) / 3);
    auto arrow = [&](ImVec2 c, int dx, int dy, float len, ImU32 col) {
        float vx = static_cast<float>(dx), vy = static_cast<float>(dy);
        const float n = std::sqrt(vx * vx + vy * vy);
        vx /= n;
        vy /= n;
        const ImVec2 tip(c.x + vx * len * 0.5f, c.y + vy * len * 0.5f);
        dl->AddLine(ImVec2(c.x - vx * len * 0.5f, c.y - vy * len * 0.5f), ImVec2(tip.x - vx * len * 0.3f, tip.y - vy * len * 0.3f), col, px(1.8f));
        const float hw = len * 0.32f;
        dl->AddTriangleFilled(tip, ImVec2(tip.x - vx * len * 0.42f - vy * hw, tip.y - vy * len * 0.42f + vx * hw),
                              ImVec2(tip.x - vx * len * 0.42f + vy * hw, tip.y - vy * len * 0.42f - vx * hw), col);
    };
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            if (r == 1 && c == 1)
                continue;
            const Spot& sp = kSpots[r][c];
            const auto& t = m.dpad[static_cast<std::size_t>(sp.dir)];
            const ImVec2 a(x + px(12) + static_cast<float>(c) * (cw + gap), gy0 + static_cast<float>(r) * (ch + gap)), b(a.x + cw, a.y + ch);
            const bool active = current == sp.dir, sounding = live.isSounding(Engine::slotOf(sp.dir));
            const bool toggle = t.isSet() && t.mode == Mode::Toggle;
            dl->AddRectFilled(a, b, active || sounding ? alpha(accent_, active ? 0.35f : 0.2f) : kBadge, ch * 0.5f);
            if (active || sounding)
                dl->AddRect(a, b, alpha(accent_, active ? 1.0f : 0.6f), ch * 0.5f, px(1.2f));
            // As on the pad: the left column from its left edge, the right one from its right
            // edge (its arrow outside), the middle one centred.
            const float cy = (a.y + b.y) * 0.5f, room = b.x - a.x - px(19);
            const std::string what = fit(gCondensed, px(12.5f), compact(t, flats_), room);
            const float tw = textWidth(gCondensed, px(12.5f), what);
            const ImU32 arrowCol = active || sounding ? T::kText : T::kLabel, textCol = t.isSet() ? T::kText : T::kDim;
            if (c == 0) {
                arrow(ImVec2(a.x + px(8), cy), sp.dx, sp.dy, px(8), arrowCol);
                text(dl, gCondensed, px(12.5f), a.x + px(15), cy, textCol, what, H::Left, V::Middle);
            } else if (c == 2) {
                arrow(ImVec2(b.x - px(8), cy), sp.dx, sp.dy, px(8), arrowCol);
                text(dl, gCondensed, px(12.5f), b.x - px(15), cy, textCol, what, H::Right, V::Middle);
            } else {
                const float x0 = (a.x + b.x) * 0.5f - (tw + px(11)) * 0.5f;
                arrow(ImVec2(x0 + px(4), cy), sp.dx, sp.dy, px(8), arrowCol);
                text(dl, gCondensed, px(12.5f), x0 + px(11), cy, textCol, what, H::Left, V::Middle);
            }
            if (toggle)  // on its outer corner, the name keeping the room
                toggleMark(dl, ImVec2(c == 2 ? a.x + px(3) : b.x - px(3), a.y + px(2)), px(3.5f), active || sounding ? accent_ : T::kLabel);
            if (hoverButton(("##dir" + std::to_string(r * 3 + c)).c_str(), a, b))
                click("dpad:" + std::string(toString(sp.dir)));
        }

    // Loop: the directions sending CCs, recorded (left-right as X, down-up as Y).
    if (y + h - px(10) - (loopY + px(10)) < px(28))
        return;
    constexpr int kSource = static_cast<int>(LoopSource::Dpad);
    const LiveState::Loop& loop = live.loops[static_cast<std::size_t>(kSource)];
    const LoopBinding& lb = m.loops[static_cast<std::size_t>(kSource)];
    bool sendsCc = false;
    for (const auto& t : m.dpad)
        sendsCc = sendsCc || t.type == ActionType::ControlChange;
    const LaneLook lanes[2] = {{&loop.lanes[0], Engine::trackOf(kSource, 0), accent_, "LEFT-RIGHT", sendsCc, false, false, kLaneDirections, lb.steps[0]},
                               {&loop.lanes[1], Engine::trackOf(kSource, 1), mix(accent_, T::kText, 0.5f), "DOWN-UP", sendsCc, false, false, kLaneDirections, lb.steps[1]}};
    drawLoopPanel(dl, x, w, loopY, y + h - px(10), loop.status, lb.playback, lanes, 2, accent_, artFor(live.channel, 4),
                  "REC", "##loopdpad", "loop:" + std::to_string(kSource), kSource);
}

void PerformanceView::drawTouchpad(const Mapping& m, const LiveState& live, float x, float y, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool any = m.fingers[0].mode != TouchMode::Off || m.fingers[1].mode != TouchMode::Off;
    const float top = panel(dl, x, y, w, h, tabbed_ ? "" : "TOUCHPAD", live.connected && live.hasTouchpad && any);
    if (tabbed_)
        drawModuleTabs(dl, x, y);
    const ScreenBox s = screenBox(x, top, w, h);
    const ImU32 fingerColors[] = {accent_, mix(accent_, T::kText, 0.45f)};

    for (int f = 0; f < kFingerCount; ++f) {
        auto& trail = trails_[static_cast<std::size_t>(f)];
        const auto& finger = live.fingers[static_cast<std::size_t>(f)];
        if (finger.down) {
            trail.points.emplace_back(finger.x, finger.y);
            trail.times.push_back(time_);
        }
        while (!trail.times.empty() && time_ - trail.times.front() > 0.45) {
            trail.times.pop_front();
            trail.points.pop_front();
        }
    }

    screen(dl, s.a, s.b, accent_, [&] {
        const float W = s.b.x - s.a.x, Hh = s.b.y - s.a.y;
        for (float gx = s.a.x + px(6); gx < s.b.x; gx += px(12))
            for (float gy = s.a.y + px(6); gy < s.b.y; gy += px(12))
                dl->AddCircleFilled(ImVec2(gx, gy), 1.0f, IM_COL32(255, 255, 255, 26));
        dl->AddLine(ImVec2(s.a.x + W * 0.5f, s.a.y), ImVec2(s.a.x + W * 0.5f, s.b.y), IM_COL32(255, 255, 255, 40));
        dl->AddLine(ImVec2(s.a.x, s.a.y + Hh * 0.5f), ImVec2(s.b.x, s.a.y + Hh * 0.5f), IM_COL32(255, 255, 255, 40));
        for (int f = 0; f < kFingerCount; ++f) {
            if (m.fingers[static_cast<std::size_t>(f)].mode != TouchMode::Zones)
                continue;
            for (int z = 0; z < kZoneCount; ++z) {
                const float on = smooth(40 + f * 4 + z, live.isSounding(Engine::slotOf(f, static_cast<Zone>(z))) ? 1.0f : 0.0f, 10.0f);
                if (on < 0.01f)
                    continue;
                const float zx = s.a.x + static_cast<float>(z % 2) * W * 0.5f, zy = s.a.y + static_cast<float>(z / 2) * Hh * 0.5f;
                dl->AddRectFilled(ImVec2(zx + 2, zy + 2), ImVec2(zx + W * 0.5f - 2, zy + Hh * 0.5f - 2),
                                  alpha(fingerColors[f], 0.30f * on), px(3));
            }
        }
        for (int f = 0; f < kFingerCount; ++f) {
            const auto& trail = trails_[static_cast<std::size_t>(f)];
            for (std::size_t i = 1; i < trail.points.size(); ++i) {
                const float age = static_cast<float>((time_ - trail.times[i]) / 0.45);
                const ImVec2 a(s.a.x + trail.points[i - 1].first * W, s.a.y + trail.points[i - 1].second * Hh);
                const ImVec2 b(s.a.x + trail.points[i].first * W, s.a.y + trail.points[i].second * Hh);
                dl->AddLine(a, b, alpha(fingerColors[f], 0.8f * (1.0f - age)), px(3) * (1.0f - age) + 1.0f);
            }
            const auto& finger = live.fingers[static_cast<std::size_t>(f)];
            if (finger.down) {
                const ImVec2 c(s.a.x + finger.x * W, s.a.y + finger.y * Hh);
                const float pulse = 1.0f + 0.15f * std::sin(static_cast<float>(time_) * 9.0f);
                dl->AddCircleFilled(c, px(16) * pulse, alpha(fingerColors[f], 0.20f));
                dl->AddCircleFilled(c, px(7), fingerColors[f]);
                text(dl, gBold, px(13), c.x + px(10), c.y - px(22), T::kText, f == 0 ? "1" : "2");
            }
        }
        if (!live.hasTouchpad && live.connected)
            text(dl, gMedium, px(13), (s.a.x + s.b.x) * 0.5f, s.a.y + Hh * 0.45f, T::kLabel, "touchpad not detected",
                 H::Center, V::Middle);
    });
    if (live.stretchHeld && (m.fingers[0].mode == TouchMode::Axis || m.fingers[1].mode == TouchMode::Axis))
        shiftModeBadge(dl, s.a, s.b, live.fingerShape, fingerColors[0]);
    if (hoverButton("##touchscreen", s.a, s.b))
        click("fingers");

    // Per finger, what it sends: its CCs in axis mode, its four zones.
    float rowY = s.b.y + px(18);
    section(dl, x, w, rowY, "MIDI");
    rowY += px(12);
    for (int f = 0; f < kFingerCount; ++f) {
        const FingerBinding& fb = m.fingers[static_cast<std::size_t>(f)];
        const auto& finger = live.fingers[static_cast<std::size_t>(f)];
        const float rowH = px(28);
        const float midY = rowY + rowH * 0.5f;
        const ImU32 col = fingerColors[f];
        text(dl, gBold, px(11), x + px(12), midY, fb.mode != TouchMode::Off && finger.down ? T::kLabel : T::kDim,
             f == 0 ? "FINGER 1" : "FINGER 2", H::Left, V::Middle);
        const float cx0 = x + px(80), cx1 = x + w - px(12);
        if (fb.mode == TouchMode::Axis) {
            const float cw = (cx1 - cx0 - px(6)) * 0.5f;
            const AxisBinding* axes[] = {&fb.x, &fb.y};
            for (int k = 0; k < 2; ++k) {
                const AxisBinding& b = *axes[k];
                const std::string label = std::string(k == 0 ? "X  " : "Y  ") + axisTarget(b, live);
                badge(dl, gCondensed, px(13), cx0 + cw * 0.5f + static_cast<float>(k) * (cw + px(6)), midY - px(10), px(20), label,
                      T::kText, alpha(col, finger.down ? 0.30f : 0.16f), b.enabled ? col : T::kDim);
            }
        } else if (fb.mode == TouchMode::Zones) {  // the four pads in a row: TL, TR, BL, BR
            const float cw = (cx1 - cx0 - px(9)) / 4.0f, ch = px(20);
            for (int z = 0; z < kZoneCount; ++z) {
                const ImVec2 za(cx0 + static_cast<float>(z) * (cw + px(3)), midY - ch * 0.5f);
                const ImVec2 zb(za.x + cw, za.y + ch);
                const bool on = live.isSounding(Engine::slotOf(f, static_cast<Zone>(z)));
                row(dl, za.x, za.y, cw, ch, on ? alpha(col, 0.35f) : T::kRow, on ? col : T::kRowBorder);
                text(dl, gCondensed, px(12), (za.x + zb.x) * 0.5f, (za.y + zb.y) * 0.5f, on ? T::kText : T::kLabel,
                     fit(gCondensed, px(12), compact(fb.zones[static_cast<std::size_t>(z)], flats_), cw - px(6)), H::Center,
                     V::Middle);
                const std::string spec = "zone:" + std::to_string(f + 1) + ":" + std::string(toString(static_cast<Zone>(z)));
                if (hoverButton(("##" + spec).c_str(), za, zb))
                    click(spec);
            }
        } else {
            text(dl, gMedium, px(12), cx0, midY, T::kDim, "off", H::Left, V::Middle);
        }
        if (fb.mode != TouchMode::Zones && hoverButton(f == 0 ? "##f1" : "##f2", ImVec2(x + px(8), rowY), ImVec2(x + w - px(8), rowY + rowH)))
            click(f == 0 ? "finger:1" : "finger:2");
        rowY += rowH + px(4);
    }

    // Loop: the finger movements a Loop record button captured, drawn as the
    // paths they took on the touchpad, with a timeline of when each touched.
    const float loopY = s.b.y + loopOffset();
    const float timelineH = px(20);  // inside the box, at its bottom
    const float boxTop = loopY + px(10), boxBottom = y + h - px(10);
    if (boxBottom - boxTop < px(40))
        return;
    // In 4-pad mode the pads play notes, which the note loop records: the box
    // shows them from it, one lane per pad.
    if (m.fingers[0].mode == TouchMode::Zones || m.fingers[1].mode == TouchMode::Zones) {
        drawPadLanes(dl, m, live, x, w, loopY, boxTop, boxBottom, timelineH);
        return;
    }
    // A lane per axis of each finger in axis mode; finger 2's only once it holds a loop.
    const LiveState::Loop* loops[] = {&live.loops[2], &live.loops[3]};
    LaneLook lanes[4];
    int laneCount = 0;
    LoopStatus st;  // both fingers together
    for (int f = 0; f < kFingerCount; ++f) {
        const FingerBinding& fb = m.fingers[static_cast<std::size_t>(f)];
        const LoopStatus& ls = loops[f]->status;
        if (fb.mode != TouchMode::Axis && ls.state == LoopStatus::State::Empty)
            continue;
        if (f == 1 && laneCount > 0 && ls.state == LoopStatus::State::Empty && !ls.waiting)
            continue;
        const int source = static_cast<int>(LoopSource::Finger1) + f;
        const LoopBinding& lb = m.loops[static_cast<std::size_t>(source)];
        const bool axisMode = fb.mode == TouchMode::Axis;
        lanes[laneCount++] = {&loops[f]->lanes[0], Engine::trackOf(source, 0), fingerColors[f], f == 0 ? "1 X" : "2 X",
                              axisMode && fb.x.enabled, fb.x.invert, false, laneTarget(fb.x, loopCc(lb, fb.x, 0)), lb.steps[0]};
        lanes[laneCount++] = {&loops[f]->lanes[1], Engine::trackOf(source, 1), mix(fingerColors[f], T::kText, 0.45f), f == 0 ? "1 Y" : "2 Y",
                              axisMode && fb.y.enabled, fb.y.invert, true, laneTarget(fb.y, loopCc(lb, fb.y, 1)), lb.steps[1]};
        if (ls.state == LoopStatus::State::Recording || (ls.state == LoopStatus::State::Playing && st.state != LoopStatus::State::Recording))
            st.state = ls.state;
        st.waiting = st.waiting || ls.waiting;
        st.locked = st.locked || ls.locked;
        st.length = std::max(st.length, ls.length);
    }
    if (laneCount == 0) {  // both fingers off: the screen all the same
        drawLoopPanel(dl, x, w, loopY, boxBottom, LoopStatus{}, m.loops[2].playback, lanes, 0, fingerColors[0], artFor(live.channel, 3), "", "##touchloop",
                      "loop:" + std::to_string(static_cast<int>(LoopSource::Finger1)), static_cast<int>(LoopSource::Finger1));
        return;
    }
    const int shown = loops[0]->status.state != LoopStatus::State::Empty ? 0 : 1;
    drawLoopPanel(dl, x, w, loopY, boxBottom, st, m.loops[static_cast<std::size_t>(2 + shown)].playback, lanes, laneCount,
                  fingerColors[shown], artFor(live.channel, 3), "REC", "##touchloop",
                  "loop:" + std::to_string(static_cast<int>(LoopSource::Finger1) + shown), static_cast<int>(LoopSource::Finger1) + shown);
}

void PerformanceView::drawModuleTabs(ImDrawList* dl, float x, float y) {
    const float size = px(gLook == 2 ? 12.5f : 13.5f), midY = y + px(18);
    const ImU32 lit = gLook == 1 ? IM_COL32(0xB8, 0xEC, 0xFF, 255) : T::kText;
    const float padW = textWidth(gBold, size, "TOUCHPAD"), tiltX = x + px(24) + padW;
    text(dl, gBold, size, x + px(12), midY, tiltTab_ ? T::kDim : lit, "TOUCHPAD", H::Left, V::Middle);
    text(dl, gBold, size, tiltX - px(6), midY, T::kDim, "\xC2\xB7", H::Center, V::Middle);
    text(dl, gBold, size, tiltX, midY, tiltTab_ ? lit : T::kDim, "TILT", H::Left, V::Middle);
    const float tabX = tiltTab_ ? tiltX : x + px(12), tabW = tiltTab_ ? textWidth(gBold, size, "TILT") : padW;
    dl->AddLine(ImVec2(tabX, y + px(29)), ImVec2(tabX + tabW, y + px(29)), accent_, px(2));
    if (hoverButton("##tabTouchpad", ImVec2(x + px(6), y + px(4)), ImVec2(tiltX - px(10), y + px(32))))
        tiltTab_ = false;
    if (hoverButton("##tabTilt", ImVec2(tiltX - px(4), y + px(4)), ImVec2(tiltX + textWidth(gBold, size, "TILT") + px(6), y + px(32))))
        tiltTab_ = true;
}

// The tilt: a ball rolling in a dish towards the side that dips (dimmed
// while the tilt waits for its button, or is off), its CCs, what makes it
// move, and the loops of its movements.
void PerformanceView::drawTilt(const Mapping& m, const LiveState& live, float x, float y, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 accent = accent_;
    const TiltBinding& t = m.tilt;
    const bool on = t.enabled, active = on && live.tiltActive;
    const float top = panel(dl, x, y, w, h, tabbed_ ? "" : "TILT", live.connected && on);
    if (tabbed_)
        drawModuleTabs(dl, x, y);
    const ScreenBox s = screenBox(x, top, w, h);
    const float tx = smooth(60, (live.tiltX - 0.5f) * 2.0f, 14.0f), ty = smooth(61, (live.tiltY - 0.5f) * 2.0f, 14.0f);
    screen(dl, s.a, s.b, accent, [&] {
        const float rw = (s.b.x - s.a.x) * 0.5f, rh = (s.b.y - s.a.y) * 0.5f;
        const float lit = active ? 1.0f : on ? 0.55f : 0.3f;
        const ImVec2 bc((s.a.x + s.b.x) * 0.5f, (s.a.y + s.b.y) * 0.5f + rh * 0.12f);
        for (int k = 5; k >= 1; --k) {  // the dish
            const float f = static_cast<float>(k) / 5.0f;
            dl->AddEllipseFilled(bc, ImVec2(rw * 0.9f * f, rh * 0.42f * f), alpha(accent, (0.05f + 0.05f * (1 - f)) * lit));
            dl->AddEllipse(bc, ImVec2(rw * 0.9f * f, rh * 0.42f * f), alpha(accent, 0.35f * lit), 0, 48, px(1));
        }
        // The ball, its shadow under it: forward rolls it away, up the screen,
        // smaller; towards the player, larger.
        const float br = rh * 0.2f * (1.0f - 0.28f * ty);
        const ImVec2 at(bc.x + tx * rw * 0.62f, bc.y - ty * rh * 0.3f - br * 0.6f);
        dl->AddEllipseFilled(ImVec2(at.x, at.y + br * 0.95f), ImVec2(br * 0.9f, br * 0.28f), IM_COL32(0, 0, 0, static_cast<int>(110 * lit)));
        for (int k = 8; k >= 1; --k) {
            const float f = static_cast<float>(k) / 8.0f;
            dl->AddCircleFilled(ImVec2(at.x - br * 0.3f * (1 - f), at.y - br * 0.3f * (1 - f)), br * f, alpha(mix(accent, T::kText, 1 - f), lit));
        }
        if (!on)
            badge(dl, gBold, px(12), bc.x, s.b.y - px(30), px(22), "OFF", T::kLabel, IM_COL32(0x2A, 0x2D, 0x32, 255), T::kDim);
    });
    if (hoverButton("##tiltscreen", s.a, s.b))
        click("tilt");

    // What it sends.
    const float midiY = s.b.y + px(18);
    section(dl, x, w, midiY, "MIDI");
    const float chipTop = midiY + px(12), chipH = px(20);
    const float cw = (w - px(30)) * 0.5f;
    auto chip = [&](float cx0, const AxisBinding& b, const char* name, const char* id) {
        const std::string text = std::string(name) + "  " + axisTarget(b, live) + (b.invert ? "  inv" : "");
        const bool lit = on && b.enabled;
        badge(dl, gCondensed, px(13), cx0 + cw * 0.5f, chipTop, chipH, text, lit ? T::kText : T::kDim, alpha(accent, lit ? 0.22f : 0.06f),
              lit ? accent : T::kDim);
        if (hoverButton(id, ImVec2(cx0, chipTop - px(2)), ImVec2(cx0 + cw, chipTop + chipH + px(2))))
            click("tilt");
    };
    chip(x + px(12), t.x, "X", "##tiltX");
    chip(x + px(18) + cw, t.y, "Y", "##tiltY");

    // What makes it move: always, or while its button is held.
    const float fy = chipTop + chipH + px(8), fh = px(28);
    if (fy + fh > y + h - px(10))
        return;
    row(dl, x + px(12), fy, w - px(24), fh, active ? alpha(accent, 0.18f) : T::kRow, active ? accent : T::kRowBorder);
    const ImVec2 dot(x + px(28), fy + fh * 0.5f);
    if (active)
        dl->AddCircleFilled(dot, px(5.5f), accent);
    else
        dl->AddCircle(dot, px(5.5f), on ? accent : T::kDim, 0, px(2));
    const std::string how = !on ? "tilt off" : t.whileHeld ? "while " + label(t.hold) + " held" : "always";
    text(dl, gBold, px(13), x + px(42), fy + fh * 0.5f, on ? T::kText : T::kDim, how, H::Left, V::Middle);
    if (on)
        text(dl, active ? gBold : gMedium, px(12), x + w - px(22), fy + fh * 0.5f, active ? accent : T::kLabel, active ? "active" : "idle",
             H::Right, V::Middle);
    if (hoverButton("##tilthow", ImVec2(x + px(12), fy), ImVec2(x + w - px(12), fy + fh)))
        click("tilt");

    // Loop: the tilt's movements a Loop record button captured.
    const float loopY = s.b.y + loopOffset();
    if (y + h - px(10) - (loopY + px(10)) < px(28))
        return;
    constexpr int kSource = static_cast<int>(LoopSource::Tilt);
    const LiveState::Loop& loop = live.loops[static_cast<std::size_t>(kSource)];
    const LoopBinding& lb = m.loops[static_cast<std::size_t>(kSource)];
    const LaneLook lanes[2] = {
        {&loop.lanes[0], Engine::trackOf(kSource, 0), accent, "X", on && t.x.enabled, t.x.invert, false, laneTarget(t.x, loopCc(lb, t.x, 0)), lb.steps[0]},
        {&loop.lanes[1], Engine::trackOf(kSource, 1), mix(accent, T::kText, 0.5f), "Y", on && t.y.enabled, t.y.invert, false, laneTarget(t.y, loopCc(lb, t.y, 1)), lb.steps[1]}};
    drawLoopPanel(dl, x, w, loopY, y + h - px(10), loop.status, lb.playback, lanes, 2, accent, artFor(live.channel, 3),
                  "REC", "##looptilt", "loop:" + std::to_string(kSource), kSource);
}

// The touchpad's LOOP panel in 4-pad mode: the pads' notes in the note loop,
// one lane per pad (TL, TR, BL, BR), with a playhead, and below when each
// finger's pads played.
void PerformanceView::drawPadLanes(ImDrawList* dl, const Mapping& m, const LiveState& live, float x, float w, float loopY,
                                   float boxTop, float boxBottom, float timelineH) {
    const ImU32 fingerColors[] = {accent_, mix(accent_, T::kText, 0.45f)};
    const ImU32 kViolet = T::kViolet;
    const LoopStatus& st = live.loops[static_cast<std::size_t>(LoopSource::Notes)].status;
    const bool recording = st.state == LoopStatus::State::Recording;
    const bool playing = st.state == LoopStatus::State::Playing;

    // Which lane, and which finger, plays each note.
    std::array<std::int8_t, 128> laneOf, fingerOf;
    laneOf.fill(-1);
    fingerOf.fill(-1);
    for (int f = kFingerCount - 1; f >= 0; --f) {  // finger 1 wins a note both play
        const FingerBinding& fb = m.fingers[static_cast<std::size_t>(f)];
        if (fb.mode != TouchMode::Zones)
            continue;
        for (int z = 0; z < kZoneCount; ++z) {
            const TriggerBinding& t = fb.zones[static_cast<std::size_t>(z)];
            auto mark = [&](int note) {
                laneOf[static_cast<std::size_t>(note & 0x7F)] = static_cast<std::int8_t>(z);
                fingerOf[static_cast<std::size_t>(note & 0x7F)] = static_cast<std::int8_t>(f);
            };
            if (t.type == ActionType::Note)
                mark(t.number);
            else if (t.type == ActionType::Chord)
                for (auto n : t.chord.view())
                    mark(n);
        }
    }

    // Header: the note loop's state.
    char seconds[16];
    std::snprintf(seconds, sizeof seconds, "%.1f s", static_cast<double>(st.length) / Engine::kLoopRateHz);
    std::string status;
    ImU32 statusColor = T::kDim;
    if (recording) {
        status = std::string("REC  ") + seconds;
        statusColor = T::kRed;
    } else if (st.waiting) {
        status = "REC";
        statusColor = T::kRed;
    } else if (playing) {
        const LoopPlayback pb = m.loops[static_cast<std::size_t>(LoopSource::Notes)].playback;
        status = std::string(st.overdub ? "OVERDUB  " : "") +
                 (pb == LoopPlayback::Forward ? "FWD" : pb == LoopPlayback::Reverse ? "REV" : "B&F") + "  \xC2\xB7  " + seconds;
        statusColor = st.overdub ? T::kOrange : kViolet;
    }
    text(dl, gBold, px(11), x + px(12), loopY, T::kDim, "LOOP", H::Left, V::Middle);
    const float statusX = x + w - px(12) - textWidth(gBold, px(10), status);
    if (!status.empty())
        text(dl, gBold, px(10), statusX, loopY, statusColor, status, H::Left, V::Middle);
    const float ruleEnd = status.empty() ? x + w - px(12) : statusX - px(8);
    float ruleStart = x + px(16) + textWidth(gBold, px(11), "LOOP");
    if (st.locked) {
        drawLock(dl, ruleStart - px(1), loopY - px(0.5f), px(11), kViolet);
        ruleStart += px(14);
    }
    if (ruleEnd > ruleStart)
        dl->AddLine(ImVec2(ruleStart, loopY), ImVec2(ruleEnd, loopY), IM_COL32(0x40, 0x44, 0x4B, 255), px(1));

    const ImVec2 ga(x + px(12), boxTop), gb(x + w - px(12), boxBottom);
    dl->AddRectFilled(ga, gb, kGraph, px(4));
    if (st.locked && playing)
        drawLockedBorder(dl, ga, gb, kViolet, px(4));
    else
        dl->AddRect(ga, gb, recording ? T::kRed : st.waiting ? alpha(T::kRed, 0.5f) : playing ? alpha(kViolet, 0.45f) : kGraph, px(4),
                    px(1.3f));
    const ImVec2 pa(ga.x + px(6), ga.y + px(6)), pb(gb.x - px(6), gb.y - px(6) - timelineH);
    static constexpr const char* kPadNames[] = {"TL", "TR", "BL", "BR"};
    const float laneH = (pb.y - pa.y) / kZoneCount;
    const float lx0 = pa.x + px(18), lx1 = pb.x;
    for (int z = 0; z < kZoneCount; ++z) {
        const float ly = pa.y + laneH * static_cast<float>(z);
        text(dl, gBold, px(10), pa.x, ly + laneH * 0.5f, T::kDim, kPadNames[z], H::Left, V::Middle);
        if (z > 0)
            dl->AddLine(ImVec2(lx0, ly), ImVec2(lx1, ly), IM_COL32(255, 255, 255, 18));
    }

    bool any = false;
    if ((recording || playing) && st.length > 1) {
        // While recording the loop grows over a 4-second window, then fills the box.
        const float span = recording ? std::min(1.0f, static_cast<float>(st.length) / (4.0f * Engine::kLoopRateHz)) : 1.0f;
        auto xAt = [&](float sample) { return lx0 + (lx1 - lx0) * span * sample / static_cast<float>(st.length); };
        const float tx0 = ga.x + px(2), tx1 = gb.x - px(2);
        auto tAt = [&](float sample) { return tx0 + (tx1 - tx0) * span * sample / static_cast<float>(st.length); };
        for (int i = 0; i < live.noteLoopCount; ++i) {
            const NoteInterval& n = live.noteLoop[static_cast<std::size_t>(i)];
            const int lane = laneOf[n.note], f = fingerOf[n.note];
            if (lane < 0)
                continue;  // a button's note: the piano roll shows it
            any = true;
            const float end = n.open ? static_cast<float>(recording || st.position < n.start ? st.length : st.position)
                                     : static_cast<float>(n.end);
            const ImU32 col = n.open && (st.overdub || recording) ? T::kOrange : fingerColors[f];
            const float top = pa.y + laneH * static_cast<float>(lane) + px(2), bottom = top + laneH - px(4);
            dl->AddRectFilled(ImVec2(xAt(static_cast<float>(n.start)), top), ImVec2(std::max(xAt(end), xAt(static_cast<float>(n.start)) + px(2)), bottom),
                              alpha(col, 0.8f), px(2));
            // The timeline: when each finger's pads played.
            const float ty = gb.y - timelineH + px(5) + static_cast<float>(f) * px(8);
            dl->AddRectFilled(ImVec2(tAt(static_cast<float>(n.start)), ty - px(2.5f)),
                              ImVec2(std::max(tAt(end), tAt(static_cast<float>(n.start)) + px(2)), ty + px(2.5f)), fingerColors[f], px(2));
        }
        const float hx = recording ? xAt(static_cast<float>(st.length)) : xAt(static_cast<float>(st.position));
        dl->AddLine(ImVec2(hx, pa.y), ImVec2(hx, pb.y), recording ? alpha(T::kRed, 0.8f) : st.overdub ? T::kOrange : IM_COL32(255, 255, 255, 190),
                    px(st.overdub ? 2.0f : 1.3f));
    }
    if (!any)
        idleArt(dl, artFor(live.channel, 3), ga, gb, time_);
    if (hoverButton("##touchloop", ImVec2(ga.x, loopY - px(6)), gb))
        click("notes");
    menuOnRightClick(MenuTarget{MenuTarget::Kind::NoteLoop, 0, 0, static_cast<int>(LoopSource::Notes), -1, "notes"}, playing, st.locked);
}

void PerformanceView::drawButtons(const Mapping& m, const LiveState& live, float x, float y, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    bool any = false;
    for (const auto& t : m.buttons)
        any |= t.isSet();
    // No title bar either: the pads, their names and what they play.
    (void)any;
    const float top = y;
    if (gLook) {
        frame(dl, ImVec2(x, y), ImVec2(x + w, y + h), 0, kNeon);
    } else {
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), T::kPanel, px(8));
        dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), T::kBorder, px(8), px(1));
    }

    struct Pad {
        Button button;
        ImU32 color;  // face buttons only
    };
    static constexpr Pad kPads[] = {
        {Button::LeftPaddle1, 0},  {Button::LeftPaddle2, 0},  {Button::LeftShoulder, 0}, {Button::LeftTrigger, 0}, {Button::LeftStick, 0},
        {Button::Back, 0},         {Button::South, kPsCross}, {Button::East, kPsCircle}, {Button::West, kPsSquare}, {Button::North, kPsTriangle},
        {Button::Start, 0},        {Button::Guide, 0},        {Button::Touchpad, 0},     {Button::Misc1, 0},        {Button::RightStick, 0},
        {Button::RightTrigger, 0}, {Button::RightShoulder, 0}, {Button::RightPaddle2, 0}, {Button::RightPaddle1, 0},
    };
    // The controller's buttons (the paddles only when it has them), its face buttons in its family's colours.
    const ControllerFamily family = labelFamily();
    std::vector<Pad> pads;
    for (Pad p : kPads) {
        const bool paddle = p.button == Button::LeftPaddle1 || p.button == Button::LeftPaddle2 || p.button == Button::RightPaddle1 ||
                            p.button == Button::RightPaddle2;
        if (!live.has(p.button) || (paddle && !live.connected))
            continue;
        if (p.color && family == ControllerFamily::Xbox)
            p.color = p.button == Button::South ? IM_COL32(0x5C, 0xC8, 0x5C, 255) : p.button == Button::East ? IM_COL32(0xF0, 0x5A, 0x5A, 255)
                    : p.button == Button::West  ? IM_COL32(0x4D, 0x9C, 0xFF, 255) : IM_COL32(0xF2, 0xC0, 0x3C, 255);
        else if (p.color && family != ControllerFamily::PlayStation)
            p.color = kPadGrey;
        pads.push_back(p);
    }
    // A slot each, those that play nothing narrower (and dimmed below).
    const float pad = px(12);
    auto weight = [&](const Pad& p) { return m.buttons[static_cast<std::size_t>(p.button)].isSet() || p.color != 0 ? 1.0f : 0.6f; };
    float weights = 0;
    for (const Pad& p : pads)
        weights += weight(p);
    const float unit = (w - 2 * pad) / std::max(weights, 1.0f);
    const float body = px(114);  // the pads as large as when their names were under them
    const float cy = top + px(36);
    float slotX = x + pad;
    for (std::size_t i = 0; i < pads.size(); ++i) {
        const Pad& pd = pads[i];
        const bool face = pd.color != 0;
        const bool idle = weight(pd) < 1.0f;
        const float slot = unit * weight(pd);
        const float cx = slotX + slot * 0.5f;
        slotX += slot;
        const float r = std::min({unit * (face ? 0.42f : 0.33f), px(face ? 30 : 23), body * (face ? 0.19f : 0.155f)}) * (idle ? 0.85f : 1.0f);
        const ImU32 color = face ? pd.color : kPadGrey;
        bool down = false;
        if (pd.button == Button::LeftTrigger)
            down = axisPosition01(live, Axis::LeftTrigger) >= Engine::kTriggerPress;
        else if (pd.button == Button::RightTrigger)
            down = axisPosition01(live, Axis::RightTrigger) >= Engine::kTriggerPress;
        else
            down = live.isDown(pd.button);
        const bool sounding = live.isSounding(Engine::slotOf(pd.button));
        const ImVec2 c(cx, cy);

        // Body: filled with its color while sounding, tinted otherwise.
        if (sounding) {
            dl->AddCircleFilled(c, r * 1.5f, alpha(color, 0.18f));
            dl->AddCircleFilled(c, r, color);
        } else {
            dl->AddCircleFilled(c, r, face ? alpha(color, down ? 0.35f : 0.15f) : (down ? IM_COL32(0x55, 0x5A, 0x63, 255) : IM_COL32(0x3B, 0x40, 0x47, 255)));
        }
        dl->AddCircle(c, r, face || sounding ? color : idle ? IM_COL32(0x5A, 0x5F, 0x67, 255) : IM_COL32(0x8C, 0x92, 0x9A, 255), 0, px(idle ? 1.6f : 2.2f));
        const ImU32 symbol = sounding ? IM_COL32(0x10, 0x12, 0x15, 255) : face ? color : idle ? T::kDim : T::kText;
        const float s = r * 0.42f, th = r * 0.11f;
        if (face && (family == ControllerFamily::Xbox || family == ControllerFamily::Nintendo)) {  // its letter
            text(dl, gBold, r * 0.95f, cx, cy, symbol, label(pd.button), H::Center, V::Middle);
        } else if (face && family == ControllerFamily::Generic) {  // four dots, the one of its place filled
            const float d = r * 0.42f, dr = r * 0.16f;
            const ImVec2 at[4] = {ImVec2(cx, cy + d), ImVec2(cx + d, cy), ImVec2(cx - d, cy), ImVec2(cx, cy - d)};
            const int mine = pd.button == Button::South ? 0 : pd.button == Button::East ? 1 : pd.button == Button::West ? 2 : 3;
            for (int k = 0; k < 4; ++k)
                if (k == mine)
                    dl->AddCircleFilled(at[k], dr * 1.25f, symbol);
                else
                    dl->AddCircle(at[k], dr, alpha(symbol, 0.6f), 0, th * 0.6f);
        } else
        switch (pd.button) {
        case Button::South:
            dl->AddLine(ImVec2(cx - s, cy - s), ImVec2(cx + s, cy + s), symbol, th);
            dl->AddLine(ImVec2(cx - s, cy + s), ImVec2(cx + s, cy - s), symbol, th);
            break;
        case Button::East:
            dl->AddCircle(c, s * 1.05f, symbol, 0, th);
            break;
        case Button::West:
            dl->AddRect(ImVec2(cx - s, cy - s), ImVec2(cx + s, cy + s), symbol, 0.0f, th);
            break;
        case Button::North:
            dl->AddTriangle(ImVec2(cx, cy - s * 1.15f), ImVec2(cx + s * 1.1f, cy + s * 0.75f), ImVec2(cx - s * 1.1f, cy + s * 0.75f),
                            symbol, th);
            break;
        default: {
            // Short codes for the long names; the paddles P1-P4.
            const bool ps = family == ControllerFamily::PlayStation, xbox = family == ControllerFamily::Xbox, nin = family == ControllerFamily::Nintendo;
            const char* code = pd.button == Button::Back       ? (ps ? "CRE" : xbox ? "VIEW" : nin ? "\xE2\x80\x93" : "SEL")
                               : pd.button == Button::Start    ? (ps ? "OPT" : xbox ? "MENU" : nin ? "+" : "STA")
                               : pd.button == Button::Guide    ? (ps ? "PS" : xbox ? "XBOX" : "HOME")
                               : pd.button == Button::Touchpad ? "TP"
                               : pd.button == Button::Misc1    ? (ps ? "MUTE" : xbox ? "SHR" : nin ? "CAP" : "MISC")
                               : pd.button == Button::RightPaddle1 ? "P1"
                               : pd.button == Button::LeftPaddle1  ? "P3"
                               : pd.button == Button::RightPaddle2 ? "P2"
                               : pd.button == Button::LeftPaddle2  ? "P4"
                                                                : nullptr;
            const std::string name = code ? code : label(pd.button);
            text(dl, gBold, std::min(px(name.size() > 3 ? 11 : 13), r * 0.62f), cx, cy, symbol, name, H::Center, V::Middle);
        }
        }
        // Flash on each press.
        const double since = time_ - lastPress_[static_cast<std::size_t>(pd.button)];
        if (pd.button != Button::LeftTrigger && pd.button != Button::RightTrigger && since < 0.4) {
            const auto k = static_cast<float>(since / 0.4);
            dl->AddCircle(c, r * (1.0f + 0.7f * k), alpha(color, 1.0f - k), 0, px(3) * (1.0f - k) + 1.0f);
        }

        // Name, then what it plays, then the toggle mark.
        const auto& binding = m.buttons[static_cast<std::size_t>(pd.button)];
        if (binding.type == ActionType::LoopRecord && live.loops[static_cast<std::size_t>(LoopSource::Notes)].status.overdub)
            dl->AddCircle(c, r + px(4), T::kOrange, 0, px(2.5f));  // overdubbing
        const float ty = cy + r + px(14);
        const std::string action = fit(gCondensed, px(14), compact(binding, flats_), slot - px(16));
        if (!idle)
            badge(dl, gCondensed, px(14), cx, ty, px(22), action, binding.isSet() ? T::kText : T::kDim,
                  sounding ? alpha(color, 0.45f) : IM_COL32(0x40, 0x45, 0x4D, 255), 0, H::Center, 6);
        if (binding.isSet() && binding.mode == Mode::Toggle)  // top right of the pad
            toggleMark(dl, ImVec2(cx + r + px(7), cy - r + px(4)), px(4.5f), sounding ? color : T::kLabel);

        if (hoverButton(("##pad" + std::to_string(i)).c_str(), ImVec2(cx - slot * 0.5f + 2, top + px(4)),
                        ImVec2(cx + slot * 0.5f - 2, y + h - px(4))))
            click("button:" + std::string(toString(pd.button)));
    }
}
