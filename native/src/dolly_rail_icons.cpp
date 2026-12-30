#include "dolly_rail_icons.h"
#include <cmath>
#include <cstdlib>
#include <vector>

namespace dolly::rail_icons {
namespace {

struct Sub {
    std::vector<ImVec2> pts;
    bool closed = false;
};

// Figma node vectorPaths (Overlay · rail kit, "Rail icon / *"), offset inside the 23x23 icon frame.
struct RailIcon {
    float x, y;
    const char* path;
};
const RailIcon kRail[(int)Rail::Count] = {
    {1.0f, 3.0f,
     "M 1.6153846153846154 3.2 L 5.653846153846154 3.2 L 7.592307384197529 0 L 13.407692615802471 0 L 15.346153846153847 3.2 "
     "L 19.384615384615387 3.2 C 20.27307694233381 3.2 21 3.9199999809265145 21 4.800000000000001 L 21 14.4 "
     "C 21 15.280000019073487 20.27307694233381 16 19.384615384615387 16 L 1.6153846153846154 16 "
     "C 0.7269230576661917 16 0 15.280000019073487 0 14.4 L 0 4.800000000000001 C 0 3.9199999809265145 0.7269230576661917 3.2 1.6153846153846154 3.2 Z "
     "M 10.5 5.75999984741211 C 12.648461607786325 5.75999984741211 14.37692246070275 7.47199993133545 14.37692246070275 9.600000000000001 "
     "C 14.37692246070275 11.728000068664553 12.648461607786325 13.439999389648438 10.5 13.439999389648438 "
     "C 8.351538392213675 13.439999389648438 6.623076769021841 11.728000068664553 6.623076769021841 9.600000000000001 "
     "C 6.623076769021841 7.47199993133545 8.351538392213675 5.75999984741211 10.5 5.75999984741211 Z"},
    {1.0f, 1.0f,
     "M 10.500001907348633 10.60000228881836 C 11.93594217300415 10.60000228881836 13.10000228881836 9.43594217300415 13.10000228881836 8.000001907348633 "
     "C 13.10000228881836 6.564061522483826 11.93594217300415 5.400001525878906 10.500001907348633 5.400001525878906 "
     "C 9.064061522483826 5.400001525878906 7.900001525878906 6.564061522483826 7.900001525878906 8.000001907348633 "
     "C 7.900001525878906 9.43594217300415 9.064061522483826 10.60000228881836 10.500001907348633 10.60000228881836 Z "
     "M 0 5 L 0 1.5999999046325684 C 0 0.6999999284744263 0.6999999284744263 0 1.5999999046325684 0 L 5 0 "
     "M 16 0 L 19.399999618530273 0 C 20.299999713897705 0 21 0.6999999284744263 21 1.5999999046325684 L 21 5 "
     "M 21 16 L 21 19.399999618530273 C 21 20.299999713897705 20.299999713897705 21 19.399999618530273 21 L 16 21 "
     "M 5 21 L 1.5999999046325684 21 C 0.6999999284744263 21 0 20.299999713897705 0 19.399999618530273 L 0 16 "
     "M 5.5 16.5 C 5.5 13.799999952316284 7.700000047683716 12.200000762939453 10.5 12.200000762939453 "
     "C 13.300000190734863 12.200000762939453 15.5 13.799999952316284 15.5 16.5"},
    {1.7f, 1.7f,
     "M 4.984821259397476 12.299075552431727 C 4.759035176142128 11.826416861619537 4.396771440125375 11.432276255593793 3.944785444856564 11.167523125213199 "
     "C 3.492799449587753 10.902769994832605 2.971838144205642 10.779557159559731 2.449139460878037 10.813787066460208 "
     "C 1.9264407775504315 10.848016973360684 1.4259971202174067 11.038117753215086 1.0123988996673037 11.359555287613903 "
     "C 0.5988006791172007 11.680992822012719 0.29103220014678366 12.119012601046911 0.1288159474786228 12.617080338560779 "
     "C -0.03340030518953804 13.115148076074647 -0.04261898504525785 13.650402254941156 0.10235058481281001 14.153760382162183 "
     "C 0.24732015467087787 14.65711850938321 0.5398236383987371 15.105476230591448 0.9421082076113393 15.440965005170861 "
     "C 1.3443927768239414 15.776453779750275 1.8379939425656981 15.983674759940214 2.3592039747151494 16.035882989166023 "
     "C 2.8804140068646005 16.08809121839183 3.405308507622925 15.982889545251975 3.8661430129558605 15.733857108203278 "
     "C 3.617110575907164 16.194691613536214 3.511909423388483 16.719587155536892 3.5641176526142915 17.240797187686344 "
     "C 3.6163258818401 17.762007219835795 3.8235471223406288 18.255608060189317 4.1590358969200425 18.657892629401918 "
     "C 4.494524671499456 19.060177198614518 4.942882392707693 19.352680853171204 5.44624051992872 19.49765042302927 "
     "C 5.949598647149747 19.642619992887337 6.484852826016256 19.63340037754044 6.982920563530124 19.47118412487228 "
     "C 7.4809883010439915 19.30896787220412 7.919007559457007 19.00120074359488 8.240445093855824 18.587602523044776 "
     "C 8.56188262825464 18.174004302494673 8.751984449351397 17.673559603919294 8.786214356251874 17.15086092059169 "
     "C 8.82044426315235 16.628162237264085 8.6972309072583 16.107201192192562 8.432477776877706 15.65521519692375 "
     "C 8.167724646497112 15.20322920165494 7.77358351985019 14.840965725948775 7.300924829037999 14.615179642693427 "
     "L 14.615179642693427 7.300924308416823 C 14.840965725948775 7.7735829992290135 15.203230242897295 8.16772308463358 15.655216238166105 8.432476215014175 "
     "C 16.107202233434915 8.697229345394769 16.628164319748794 8.82044218066764 17.1508630030764 8.786212273767164 "
     "C 17.673561686404003 8.751982366866688 18.174004302494673 8.561882107633464 18.587602523044776 8.240444573234647 "
     "C 19.00120074359488 7.91900703883583 19.30896995468883 7.4809883010439915 19.47118620735699 6.982920563530124 "
     "C 19.63340246002515 6.484852826016256 19.642619992887337 5.949598647149747 19.49765042302927 5.44624051992872 "
     "C 19.352680853171204 4.942882392707693 19.060177198614518 4.494524150878279 18.657892629401918 4.159035376298865 "
     "C 18.255608060189317 3.8235466017194515 17.762007219835795 3.616325100908334 17.240797187686344 3.5641168716825256 "
     "C 16.719587155536892 3.511908642456717 16.194692654778567 3.61710953466481 15.733858149445632 3.8661419717135064 "
     "C 15.98289058649433 3.4053074663805707 16.088092259634188 2.880413225932835 16.03588403040838 2.359203193783384 "
     "C 15.98367580118257 1.8379931616339327 15.776453779750275 1.344392060969823 15.440965005170861 0.9421074917572209 "
     "C 15.105476230591448 0.5398229225446187 14.65711850938321 0.24732038244264282 14.153760382162183 0.10235081258457497 "
     "C 13.650402254941156 -0.04261875727349289 13.115148076074647 -0.03340057363483248 12.617080338560779 0.12881567903332836 "
     "C 12.119012601046911 0.2910319317014892 11.680993863255074 0.5988001584960236 11.359556328856257 1.0123983790461266 "
     "C 11.038118794457441 1.4259965995962296 10.848018014603037 1.9264389553763115 10.81378810770256 2.4491376387039168 "
     "C 10.779558200802084 2.971836322031522 10.902771036074958 3.4927978877242216 11.167524166455552 3.9447838829930326 "
     "C 11.432277296836146 4.396769878261844 11.82641790286189 4.759034655520951 12.29907659367408 4.984820738776299 "
     "L 4.984821259397476 12.299075552431727 Z"},
    {1.0f, 5.0f,
     "M 0 7 C 2.3507463355775045 2.333333333333333 6.111940248316872 0 10.5 0 C 14.888059751683128 0 18.649253664422496 2.333333333333333 21 7 "
     "C 18.649253664422496 11.666666666666668 14.888059751683128 14 10.5 14 C 6.111940248316872 14 2.3507463355775045 11.666666666666668 0 7 Z "
     "M 10.5 3.888888888888889 C 12.223880683454276 3.888888888888889 13.634328447436673 5.288888851801555 13.634328447436673 7 "
     "C 13.634328447436673 8.711111148198446 12.223880683454276 10.11111111111111 10.5 10.11111111111111 "
     "C 8.776119316545724 10.11111111111111 7.3656715525633265 8.711111148198446 7.3656715525633265 7 "
     "C 7.3656715525633265 5.288888851801555 8.776119316545724 3.888888888888889 10.5 3.888888888888889 Z"},
    {4.3125f, 3.59375f,
     "M 7.1875 0 L 7.1875 11.5 M 7.1875 11.5 L 2.15625 6.46875 M 7.1875 11.5 L 12.21875 6.46875 M 0 15.8125 L 14.375 15.8125"},
    {1.85f, 5.5f,
     "M 0 0 L 11.5 0 M 0 0 L 0 12 M 0 0 L 19.299999237060547 6 M 11.5 0 L 11.5 12 M 11.5 0 L 19.299999237060547 6 "
     "M 11.5 12 L 0 12 M 11.5 12 L 19.299999237060547 6 M 0 12 L 19.299999237060547 6"},
    {0.0f, 0.0f,
     "M 6.4 12.2 C 4.2 12.2 2.6 10.8 2.6 8.9 C 2.6 7.1 4 5.7 5.8 5.7 "
     "C 6.4 3.4 8.4 1.9 10.9 1.9 C 13.7 1.9 15.9 3.9 16.2 6.5 "
     "C 18.3 6.6 20 8.1 20 10 C 20 11.2 19.1 12.2 17.8 12.2 Z "
     "M 7.6 15.2 L 6.2 19.4 M 12 15.2 L 10.6 19.4 M 16.4 15.2 L 15 19.4"},
    {0.0f, 0.0f,
     "M 12.3 7.6 L 10.7 13.2 "
     "M 12.3 7.6 L 15.3 10.1 L 18.2 8.2 "
     "M 12.3 7.6 L 8.9 10.2 L 6.4 12.4 "
     "M 10.7 13.2 L 14.1 15.6 L 13.3 20.3 "
     "M 10.7 13.2 L 8.7 16.9 L 5.1 18.5"},
    {0.0f, 0.0f,
     "M 9.5 4.6 C 10.5 9.4 13.1 12 17.9 13 C 13.1 14 10.5 16.6 9.5 21.4 "
     "C 8.5 16.6 5.9 14 1.1 13 C 5.9 12 8.5 9.4 9.5 4.6 Z "
     "M 18.3 2.6 L 18.3 7.4 M 15.9 5 L 20.7 5 "
     "M 19.6 17.6 L 19.6 20.4 M 18.2 19 L 21 19"},
    {0.0f, 0.0f, ""},
    {0.0f, 0.0f,
     "M 3.0 3.0 L 9.5 3.0 L 9.5 9.5 L 3.0 9.5 Z "
     "M 13.5 3.0 L 20.0 3.0 L 20.0 9.5 L 13.5 9.5 Z "
     "M 3.0 13.5 L 9.5 13.5 L 9.5 20.0 L 3.0 20.0 Z "
     "M 13.5 13.5 L 20.0 13.5 L 20.0 20.0 L 13.5 20.0 Z"},
    {0.0f, 0.0f,
     "M 6.4 12.2 C 4.2 12.2 2.6 10.8 2.6 8.9 C 2.6 7.1 4 5.7 5.8 5.7 "
     "C 6.4 3.4 8.4 1.9 10.9 1.9 C 13.7 1.9 15.9 3.9 16.2 6.5 "
     "C 18.3 6.6 20 8.1 20 10 C 20 11.2 19.1 12.2 17.8 12.2 Z "
     "M 7.6 15.2 L 6.2 19.4 M 12 15.2 L 10.6 19.4 M 16.4 15.2 L 15 19.4"},
    {0.0f, 0.0f,
     "M 3.9 6.9 L 3.9 16.1 L 11.5 20.3 L 19.1 16.1 L 19.1 6.9 L 11.5 2.7 L 3.9 6.9 Z "
     "M 19.1 6.9 L 11.5 11.5 M 11.5 20.3 L 11.5 11.5 M 3.9 6.9 L 11.5 11.5"},
    {0.0f, 0.0f,
     "M 3.9 6.9 L 3.9 16.1 L 11.5 20.3 L 19.1 16.1 L 19.1 6.9 L 11.5 2.7 L 3.9 6.9 Z "
     "M 19.1 6.9 L 11.5 11.5 M 11.5 20.3 L 11.5 11.5 M 3.9 6.9 L 11.5 11.5"},
    {0.0f, 0.0f, ""},
    {0.0f, 0.0f,
     "M 2.5 5.2 L 8.5 2.6 L 14.5 5.4 L 20.5 2.8 L 20.5 17.8 L 14.5 20.4 L 8.5 17.6 L 2.5 20.2 Z "
     "M 8.5 2.6 L 8.5 17.6 M 14.5 5.4 L 14.5 20.4"},
};

std::vector<Sub> Parse(const char* s, ImVec2 origin, float scale) {
    std::vector<Sub> subs;
    ImVec2 cur(0, 0);
    char cmd = 0;
    auto num = [&](float& v) -> bool {
        while (*s == ' ' || *s == ',')
            ++s;
        char* end = nullptr;
        v = strtof(s, &end);
        if (end == s)
            return false;
        s = end;
        return true;
    };
    auto map = [&](float x, float y) { return ImVec2(origin.x + x * scale, origin.y + y * scale); };
    auto add = [&](ImVec2 p) {
        if (subs.empty())
            subs.emplace_back();
        auto& v = subs.back().pts;
        if (v.empty() || std::fabs(v.back().x - p.x) + std::fabs(v.back().y - p.y) > 0.01f)
            v.push_back(p);
    };
    while (*s) {
        while (*s == ' ' || *s == ',')
            ++s;
        if (!*s)
            break;
        if ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z'))
            cmd = *s++;
        float x, y, x1, y1, x2, y2;
        if (cmd == 'M') {
            if (!num(x) || !num(y))
                break;
            subs.emplace_back();
            cur = ImVec2(x, y);
            add(map(x, y));
            cmd = 'L';
        } else if (cmd == 'L') {
            if (!num(x) || !num(y))
                break;
            cur = ImVec2(x, y);
            add(map(x, y));
        } else if (cmd == 'C') {
            if (!num(x1) || !num(y1) || !num(x2) || !num(y2) || !num(x) || !num(y))
                break;
            ImVec2 p0 = cur, p1(x1, y1), p2(x2, y2), p3(x, y);
            float len =
                (std::hypot(p1.x - p0.x, p1.y - p0.y) + std::hypot(p2.x - p1.x, p2.y - p1.y) +
                 std::hypot(p3.x - p2.x, p3.y - p2.y)) *
                scale;
            int n = (int)std::ceil(len / 1.5f);
            n = n < 4 ? 4 : (n > 32 ? 32 : n);
            for (int i = 1; i <= n; ++i) {
                float t = (float)i / n, u = 1 - t;
                float bx = u * u * u * p0.x + 3 * u * u * t * p1.x + 3 * u * t * t * p2.x +
                           t * t * t * p3.x;
                float by = u * u * u * p0.y + 3 * u * u * t * p1.y + 3 * u * t * t * p2.y +
                           t * t * t * p3.y;
                add(map(bx, by));
            }
            cur = p3;
        } else if (cmd == 'Z' || cmd == 'z') {
            if (!subs.empty()) {
                auto& sub = subs.back();
                if (sub.pts.size() > 2 && std::fabs(sub.pts.front().x - sub.pts.back().x) +
                                                  std::fabs(sub.pts.front().y - sub.pts.back().y) <
                                              0.01f)
                    sub.pts.pop_back();
                sub.closed = true;
            }
            cmd = 0;
        } else {
            ++s;
        }
    }
    return subs;
}

bool Sharp(ImVec2 a, ImVec2 b, ImVec2 c) {
    ImVec2 d1(b.x - a.x, b.y - a.y), d2(c.x - b.x, c.y - b.y);
    float l1 = std::hypot(d1.x, d1.y), l2 = std::hypot(d2.x, d2.y);
    if (l1 < 1e-4f || l2 < 1e-4f)
        return false;
    float cosA = (d1.x * d2.x + d1.y * d2.y) / (l1 * l2);
    return cosA < 0.77f;
}

void StrokeSub(ImDrawList* dl, const Sub& sub, float th, ImU32 col, bool caps) {
    const auto& p = sub.pts;
    const int n = (int)p.size();
    if (n < 2)
        return;
    const float r = th * 0.5f;
    std::vector<int> corners;
    for (int i = 0; i < n; ++i) {
        if (!sub.closed && (i == 0 || i == n - 1))
            continue;
        if (Sharp(p[(i - 1 + n) % n], p[i], p[(i + 1) % n]))
            corners.push_back(i);
    }
    auto stroke = [&](int from, int count, bool closed) {
        dl->PathClear();
        for (int k = 0; k < count; ++k)
            dl->PathLineTo(p[(from + k) % n]);
        dl->PathStroke(col, closed ? ImDrawFlags_Closed : 0, th);
    };
    if (corners.empty()) {
        stroke(0, n, sub.closed);
    } else if (sub.closed) {
        for (size_t c = 0; c < corners.size(); ++c) {
            int a = corners[c], b = corners[(c + 1) % corners.size()];
            int count = ((b - a + n) % n) + 1;
            if (corners.size() == 1)
                count = n + 1;
            stroke(a, count, false);
        }
    } else {
        int start = 0;
        for (int c : corners) {
            stroke(start, c - start + 1, false);
            start = c;
        }
        stroke(start, n - start, false);
    }
    for (int c : corners)
        dl->AddCircleFilled(p[c], r, col, 12);
    if (!sub.closed && caps) {
        dl->AddCircleFilled(p[0], r, col, 12);
        dl->AddCircleFilled(p[n - 1], r, col, 12);
    }
}

}

void StrokeSvg(ImDrawList* dl, const char* svg, ImVec2 origin, float scale, float thickness,
               ImU32 col, bool roundCaps) {
    for (const Sub& sub : Parse(svg, origin, scale))
        StrokeSub(dl, sub, thickness, col, roundCaps);
}

void DrawRail(ImDrawList* dl, Rail id, ImVec2 center, float scale, ImU32 col) {
    const RailIcon& ic = kRail[(int)id];
    if (id == Rail::Scene) {
        // Model 4 stacked for the left-edge Scene pill/handle: rain cloud above,
        // a subtle horizontal rule, then the isometric cube and light spark.
        // The 20x44 box fits inside the 56..65 px handle without protruding.
        const ImVec2 box(center.x - 10.0f * scale, center.y - 22.0f * scale);
        constexpr char kCloud[] =
            "M 4.4 12.6 C 2.5 12.6 1.3 11.4 1.3 9.9 C 1.3 8.5 2.4 7.4 3.8 7.4 "
            "C 4.3 5.5 6.0 4.2 8.0 4.2 C 10.3 4.2 12.1 5.9 12.3 8.0 "
            "C 13.9 8.1 15.1 9.3 15.1 10.8 C 15.1 11.8 14.3 12.6 13.2 12.6 Z "
            "M 5.6 15.2 L 4.5 18.4 M 9.5 15.2 L 8.4 18.4 M 13.1 15.2 L 12.0 18.4";
        constexpr char kCube[] =
            "M 28.0 8.6 L 33.2 11.4 L 33.2 16.8 L 28.0 19.6 L 22.8 16.8 L 22.8 11.4 Z "
            "M 28.0 14.0 L 33.2 11.4 M 28.0 14.0 L 28.0 19.6 M 28.0 14.0 L 22.8 11.4 "
            "M 34.5 3.6 L 34.5 7.4 M 32.6 5.5 L 36.4 5.5";
        StrokeSvg(dl, kCloud, ImVec2(box.x + 1.8f * scale, box.y - .8f * scale), scale,
                  1.4f * scale, col, true);
        StrokeSvg(dl, kCube, ImVec2(box.x - 19.6f * scale + 1.6f * scale,
                                    box.y + 21.9f * scale),
                  scale, 1.4f * scale, col, true);
        const ImU32 alpha = (col >> IM_COL32_A_SHIFT) & 0xFF;
        const ImU32 dim = (col & ~IM_COL32_A_MASK) |
                          (ImU32(std::lround(alpha * 0.42f)) << IM_COL32_A_SHIFT);
        dl->AddLine(ImVec2(box.x + 2.5f * scale, box.y + 22.0f * scale),
                    ImVec2(box.x + 17.5f * scale, box.y + 22.0f * scale), dim,
                    1.15f * scale);
        return;
    }
    ImVec2 box(center.x - 11.5f * scale, center.y - 11.5f * scale);
    if (id == Rail::Viewport) {
        const float th = 1.4f * scale;
        dl->AddRect(ImVec2(box.x + 2.9f * scale, box.y + 4.6f * scale),
                    ImVec2(box.x + 20.1f * scale, box.y + 18.4f * scale), col, 2.2f * scale, 0,
                    th);
        dl->AddRect(ImVec2(box.x + 11.3f * scale, box.y + 10.7f * scale),
                    ImVec2(box.x + 17.2f * scale, box.y + 15.6f * scale), col, 1.0f * scale, 0,
                    th);
        return;
    }
    if (id == Rail::Settings) {
        const float th = 1.4f * scale;
        dl->AddCircle(center, 2.9f * scale, col, 20, th);
        dl->AddCircle(center, 6.2f * scale, col, 28, th);
        constexpr float kPi4 = 0.78539816339f;
        for (int i = 0; i < 8; ++i) {
            const float a = float(i) * kPi4;
            const float c = std::cos(a), sn = std::sin(a);
            const ImVec2 p0(center.x + c * 6.2f * scale, center.y + sn * 6.2f * scale);
            const ImVec2 p1(center.x + c * 9.0f * scale, center.y + sn * 9.0f * scale);
            dl->AddLine(p0, p1, col, th);
            dl->AddCircleFilled(p1, th * 0.5f, col, 10);
        }
        return;
    }
    StrokeSvg(dl, ic.path, ImVec2(box.x + ic.x * scale, box.y + ic.y * scale), scale, 1.4f * scale,
              col, true);
    if (id == Rail::Rig) {
        dl->AddCircle(ImVec2(box.x + 13.3f * scale, box.y + 4.0f * scale), 2.2f * scale, col, 20,
                      1.4f * scale);
    }
}

void DrawGlyphOps(ImDrawList* dl, ImVec2 center, float s, ImU32 col, const char* ops,
                  float strokeDefault) {
    if (!dl || !ops)
        return;
    float sw = std::fmax(1.0f, strokeDefault * s);
    auto num = [&](float& v) -> bool {
        while (*ops == ' ' || *ops == ',' || *ops == '\t')
            ++ops;
        char* end = nullptr;
        v = std::strtof(ops, &end);
        if (end == ops)
            return false;
        ops = end;
        return true;
    };
    auto P = [&](float x, float y) { return ImVec2(center.x + x * s, center.y + y * s); };
    while (*ops) {
        while (*ops == ' ' || *ops == ',' || *ops == '\t' || *ops == ';')
            ++ops;
        if (!*ops)
            break;
        const char cmd = *ops++;
        float a, b, c, d, e, f;
        if (cmd == 'w') {
            if (num(a))
                sw = std::fmax(1.0f, (a > 0.f ? a : strokeDefault) * s);
        } else if (cmd == 'L') {
            if (num(a) && num(b) && num(c) && num(d))
                dl->AddLine(P(a, b), P(c, d), col, sw);
        } else if (cmd == 'R' || cmd == 'r') {
            if (num(a) && num(b) && num(c) && num(d) && num(e)) {
                if (cmd == 'R')
                    dl->AddRect(P(a, b), P(c, d), col, e * s, 0, sw);
                else
                    dl->AddRectFilled(P(a, b), P(c, d), col, e * s);
            }
        } else if (cmd == 'C' || cmd == 'c') {
            if (num(a) && num(b) && num(c)) {
                if (cmd == 'C')
                    dl->AddCircle(P(a, b), c * s, col, 18, sw);
                else
                    dl->AddCircleFilled(P(a, b), c * s, col, 14);
            }
        } else if (cmd == 'A') {
            if (num(a) && num(b) && num(c) && num(d) && num(e) && num(f)) {
                ImVec2 pts[19];
                constexpr int N = 16;
                for (int i = 0; i <= N; ++i) {
                    const float ang = e + (f - e) * (float(i) / float(N));
                    pts[i] = P(a + std::cos(ang) * c, b + std::sin(ang) * d);
                }
                dl->AddPolyline(pts, N + 1, col, ImDrawFlags_None, sw);
            }
        } else if (cmd == 'P' || cmd == 'p' || cmd == 'f') {
            ImVec2 pts[24];
            int n = 0;
            while (*ops && *ops != ';') {
                while (*ops == ' ' || *ops == ',')
                    ++ops;
                if (!*ops || *ops == ';' || ((*ops >= 'A' && *ops <= 'Z') || (*ops >= 'a' && *ops <= 'z')))
                    break;
                if (!num(a) || !num(b))
                    break;
                if (n < 24)
                    pts[n++] = P(a, b);
            }
            if (n >= 2) {
                if (cmd == 'f' && n >= 3)
                    dl->AddConvexPolyFilled(pts, n, col);
                else
                    dl->AddPolyline(pts, n, col,
                                    cmd == 'p' ? ImDrawFlags_Closed : ImDrawFlags_None, sw);
            }
        }
    }
}

void DrawTransportGlyph(ImDrawList* dl, ImVec2 center, float s, int kind, ImU32 col,
                        bool filledSkip, bool outlinePlay) {
    static constexpr const char* kOps[7] = {
        "w 1.5 L -4.5 -4.5 -4.5 4.5 w 1.4 p 4.5 -4.2 -2.2 0 4.5 4.2 ;",
        "w 1.5 P 2.2 -4 -2.2 0 2.2 4 ;",
        "f -3.2 -4.8 5 0 -3.2 4.8 ;",
        "r -3.8 -4.5 -1.2 4.5 0.8 r 1.2 -4.5 3.8 4.5 0.8",
        "w 1.5 P -2.2 -4 2.2 0 -2.2 4 ;",
        "w 1.5 L 4.5 -4.5 4.5 4.5 w 1.4 p -4.5 -4.2 2.2 0 -4.5 4.2 ;",
        "w 1.45 P -4.5 -0.5 -4.5 -2.3 -3.3 -3.5 4.5 -3.5 ; P 2.5 -5.5 4.5 -3.5 2.5 -1.5 ; "
        "P 4.5 0.5 4.5 2.3 3.3 3.5 -4.5 3.5 ; P -2.5 1.5 -4.5 3.5 -2.5 5.5 ;",
    };
    if (kind == 0 && filledSkip) {
        DrawGlyphOps(dl, center, s, col,
                     "w 1.4 L -4.5 -4.5 -4.5 4.5 f -2.5 0 4.5 -4.5 4.5 4.5 ;", 1.4f);
        return;
    }
    if (kind == 5 && filledSkip) {
        DrawGlyphOps(dl, center, s, col,
                     "w 1.4 L 4.5 -4.5 4.5 4.5 f -4.5 -4.5 2.5 0 -4.5 4.5 ;", 1.4f);
        return;
    }
    if (kind == 2 && outlinePlay) {
        DrawGlyphOps(dl, center, s, col, "w 1.35 p -3.5 -4.8 4.8 0 -3.5 4.8 ;", 1.35f);
        return;
    }
    if (kind >= 0 && kind < 7)
        DrawGlyphOps(dl, center, s, col, kOps[kind], 1.4f);
}

void DrawMiniCam(ImDrawList* dl, ImVec2 center, float s, ImU32 col, float sizePx, float strokePx) {
    const float u = (sizePx / 18.f) * s;
    const float lw = strokePx > 0.f ? strokePx : std::fmax(1.05f, 1.2f * s);
    const float ox = center.x - 9.f * u, oy = center.y - 9.f * u;
    auto P = [&](float x, float y) { return ImVec2(ox + x * u, oy + y * u); };
    dl->AddRect(P(2.0f, 4.0f), P(12.0f, 14.0f), col, 1.5f * u, 0, lw);
    const ImVec2 lens[4]{P(12.0f, 7.5f), P(16.6f, 4.9f), P(16.6f, 13.1f), P(12.0f, 10.5f)};
    dl->AddPolyline(lens, 4, col, ImDrawFlags_None, lw);
}

void DrawStageToolIcon(ImDrawList* dl, ImVec2 center, float s, int id, ImU32 col, float boxPx,
                       float strokePx) {
    const float u = (boxPx / 16.f) * s;
    const float sw = strokePx > 0.f ? strokePx : 1.375f * s;
    const float ox = center.x - 8.f * u, oy = center.y - 8.f * u;
    auto P = [&](float x, float y) { return ImVec2(ox + x * u, oy + y * u); };
    auto poly = [&](std::initializer_list<ImVec2> pts, bool closed = false) {
        dl->PathClear();
        for (const auto& pt : pts)
            dl->PathLineTo(pt);
        dl->PathStroke(col, closed ? ImDrawFlags_Closed : ImDrawFlags_None, sw);
    };
    switch (id) {
    case 0:
        dl->AddRect(P(6.5f, 6.5f), P(9.5f, 9.5f), col, 0.f, 0, sw);
        poly({P(6.f, 4.5f), P(8.f, 2.5f), P(10.f, 4.5f)});
        poly({P(6.f, 11.5f), P(8.f, 13.5f), P(10.f, 11.5f)});
        poly({P(4.5f, 6.f), P(2.5f, 8.f), P(4.5f, 10.f)});
        poly({P(11.5f, 6.f), P(13.5f, 8.f), P(11.5f, 10.f)});
        break;
    case 1:
        dl->PathClear();
        dl->PathArcTo(P(8.f, 8.f), 5.f * u, 0.0f, 5.497787f, 28);
        dl->PathStroke(col, ImDrawFlags_None, sw);
        poly({P(11.75f, 2.f), P(11.75f, 4.75f), P(9.f, 4.75f)});
        break;
    case 2:
        dl->AddRect(P(2.5f, 9.5f), P(6.5f, 13.5f), col, 0.f, 0, sw);
        poly({P(2.5f, 6.5f), P(2.5f, 2.5f), P(13.5f, 2.5f), P(13.5f, 13.5f), P(9.5f, 13.5f)});
        dl->AddLine(P(7.f, 9.f), P(11.f, 5.f), col, sw);
        poly({P(8.f, 5.f), P(11.f, 5.f), P(11.f, 8.f)});
        break;
    case 3:
        dl->AddRect(P(6.5f, 6.5f), P(9.5f, 9.5f), col, 0.f, 0, sw);
        dl->AddLine(P(8.f, 6.5f), P(8.f, 2.5f), col, sw);
        poly({P(6.5f, 4.f), P(8.f, 2.5f), P(9.5f, 4.f)});
        dl->AddLine(P(9.5f, 8.f), P(13.5f, 8.f), col, sw);
        poly({P(12.f, 6.5f), P(13.5f, 8.f), P(12.f, 9.5f)});
        dl->PathClear();
        dl->PathArcTo(P(8.f, 8.f), 5.f * u, 1.772f, 2.944f, 14);
        dl->PathStroke(col, ImDrawFlags_None, sw);
        break;
    case 4:
        dl->AddCircle(P(7.5f, 7.5f), 5.f * u, col, 24, sw);
        dl->AddLine(P(11.04f, 11.04f), P(13.5f, 13.5f), col, sw);
        dl->AddLine(P(7.5f, 5.5f), P(7.5f, 9.5f), col, sw);
        dl->AddLine(P(5.5f, 7.5f), P(9.5f, 7.5f), col, sw);
        break;
    case 5:
        dl->PathClear();
        dl->PathLineTo(P(5.5f, 8.5f));
        dl->PathLineTo(P(5.5f, 4.5f));
        dl->PathArcTo(P(6.5f, 4.5f), 1.f * u, 3.14159265f, 6.28318530f, 8);
        dl->PathLineTo(P(7.5f, 6.5f));
        dl->PathStroke(col, ImDrawFlags_None, sw);
        dl->PathClear();
        dl->PathLineTo(P(7.5f, 4.5f));
        dl->PathLineTo(P(7.5f, 3.5f));
        dl->PathArcTo(P(8.5f, 3.5f), 1.f * u, 3.14159265f, 6.28318530f, 8);
        dl->PathLineTo(P(9.5f, 6.5f));
        dl->PathStroke(col, ImDrawFlags_None, sw);
        dl->PathClear();
        dl->PathArcTo(P(10.5f, 4.5f), 1.f * u, 3.14159265f, 6.28318530f, 8);
        dl->PathLineTo(P(11.5f, 6.5f));
        dl->PathStroke(col, ImDrawFlags_None, sw);
        dl->PathClear();
        dl->PathArcTo(P(12.5f, 6.5f), 1.f * u, 3.14159265f, 6.28318530f, 8);
        dl->PathLineTo(P(13.5f, 9.5f));
        dl->PathBezierCubicCurveTo(P(13.5f, 12.0f), P(12.0f, 13.5f), P(9.5f, 13.5f), 10);
        dl->PathBezierCubicCurveTo(P(7.3f, 13.5f), P(6.2f, 12.8f), P(5.0f, 11.2f), 8);
        dl->PathLineTo(P(2.8f, 8.4f));
        dl->PathArcTo(P(3.6f, 7.8f), 1.f * u, 2.50f, 5.45f, 8);
        dl->PathLineTo(P(5.5f, 8.5f));
        dl->PathStroke(col, ImDrawFlags_None, sw);
        break;
    case 6:
        poly({P(4.5f, 3.5f), P(2.5f, 3.5f), P(2.5f, 5.5f)});
        poly({P(11.5f, 3.5f), P(13.5f, 3.5f), P(13.5f, 5.5f)});
        poly({P(4.5f, 12.5f), P(2.5f, 12.5f), P(2.5f, 10.5f)});
        poly({P(11.5f, 12.5f), P(13.5f, 12.5f), P(13.5f, 10.5f)});
        dl->PathClear();
        dl->PathLineTo(P(4.25f, 8.f));
        dl->PathBezierCubicCurveTo(P(5.3f, 6.3f), P(6.5f, 5.5f), P(8.f, 5.5f), 10);
        dl->PathBezierCubicCurveTo(P(9.5f, 5.5f), P(10.7f, 6.3f), P(11.75f, 8.f), 10);
        dl->PathBezierCubicCurveTo(P(10.7f, 9.7f), P(9.5f, 10.5f), P(8.f, 10.5f), 10);
        dl->PathBezierCubicCurveTo(P(6.5f, 10.5f), P(5.3f, 9.7f), P(4.25f, 8.f), 10);
        dl->PathStroke(col, ImDrawFlags_Closed, sw);
        dl->AddCircleFilled(P(8.f, 8.f), 0.9f * u, col, 12);
        break;
    case 7:
        poly({P(8.f, 4.5f), P(14.f, 8.f), P(8.f, 11.5f), P(2.f, 8.f)}, true);
        dl->AddLine(P(5.f, 6.25f), P(11.f, 9.75f), col, sw);
        dl->AddLine(P(11.f, 6.25f), P(5.f, 9.75f), col, sw);
        break;
    default:
        break;
    }
}

}
