#pragma once
// Vector icons copied from the Figma vector paths (stroked, round caps and joins).
#include "imgui.h"

namespace dolly::rail_icons {

// Scene is drawn between Look and Export; its index is appended so saved layouts and
// tab-index checks for Export and Campaths stay valid. Rig (the left-edge pill
// under Scene while the scene holds a character) is appended after it. FX is
// drawn between Look and Export; its index is appended after Rig.
// Settings, Library, Weather, Stage (mode button), and SceneCube (23x23 single
// cube for Stage's Scene button) follow, all centered in the exact 23x23 frame.
enum class Rail {
    Camera,
    Follow,
    Bone,
    Look,
    Export,
    Campaths,
    Scene,
    Rig,
    Fx,
    Settings,
    Library,
    Weather,
    Stage,
    SceneCube,
    Viewport,
    Map,
    Count
};

// Rail icon in its 23x23 Figma box, centred at `center` (screen px), stroke 1.4 x scale.
void DrawRail(ImDrawList* dl, Rail id, ImVec2 center, float scale, ImU32 col);

// Strokes an SVG path (absolute M/L/C/Z, as Figma exports vectorPaths) given in design px.
// Screen position = origin + p * scale. Open ends get round caps, sharp corners round joins.
void StrokeSvg(ImDrawList* dl, const char* svg, ImVec2 origin, float scale, float thickness,
               ImU32 col, bool roundCaps = true);

// Shared Kara toolbar/timeline primitives centered at `center` (design scale `s`).
// kind: 0=Prev, 1=StepBack, 2=Play, 3=Pause, 4=StepFwd, 5=Next, 6=Loop.
void DrawTransportGlyph(ImDrawList* dl, ImVec2 center, float s, int kind, ImU32 col,
                        bool filledSkip = false, bool outlinePlay = false);
void DrawMiniCam(ImDrawList* dl, ImVec2 center, float s, ImU32 col, float sizePx = 13.0f,
                 float strokePx = 0.0f);
// Stage viewport tool icons (0=Move,1=Rotate,2=Scale,3=All,4=Zoom,5=Hand,6=EyeCam,7=Grid).
void DrawStageToolIcon(ImDrawList* dl, ImVec2 center, float s, int id, ImU32 col,
                       float boxPx = 22.0f, float strokePx = 0.0f);
// Compact center-relative vector op stream (coordinates in design px scaled by `s`):
// L x1 y1 x2 y2 | R/r x1 y1 x2 y2 rad (stroke/fill rect) | C/c x y rad (stroke/fill circle)
// P/p/f x1 y1 ... ; (open/closed polyline or filled convex poly) | A cx cy rx ry a0 a1 (elliptic arc)
// w width (stroke width multiplier, 0 resets to default).
void DrawGlyphOps(ImDrawList* dl, ImVec2 center, float s, ImU32 col, const char* ops,
                  float strokeDefault = 1.25f);

} // namespace dolly::rail_icons
