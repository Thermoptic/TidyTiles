#pragma once
// Spacing for freely drawn (canvas) layouts, shared by the core and the editor.
// It only applies when the zones tile the whole area without gaps or overlaps ("fill"):
// then every zone is pulled in by `spacing` at the outer edges and by spacing / 2 at edges it shares
// with a neighbour, exactly like the spacing of the built-in grid templates.
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <vector>

namespace canvasgap
{
    // Zones given as rectangles on a refW x refH canvas.
    inline bool FillsArea(const std::vector<RECT>& zones, int refW, int refH)
    {
        if (zones.empty() || refW <= 0 || refH <= 0)
        {
            return false;
        }
        std::int64_t sum = 0;
        for (size_t i = 0; i < zones.size(); ++i)
        {
            const RECT& a = zones[i];
            if (a.right <= a.left || a.bottom <= a.top || a.left < 0 || a.top < 0 || a.right > refW || a.bottom > refH)
            {
                return false;
            }
            sum += static_cast<std::int64_t>(a.right - a.left) * (a.bottom - a.top);
            for (size_t j = i + 1; j < zones.size(); ++j)
            {
                const RECT& b = zones[j];
                if (a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom)
                {
                    return false; // overlap
                }
            }
        }
        return sum == static_cast<std::int64_t>(refW) * refH;
    }

    // Pulls the zones in; the outer edges are those of the bounding box of all zones.
    inline void Apply(std::vector<RECT>& zones, int spacing)
    {
        if (spacing <= 0 || zones.empty())
        {
            return;
        }
        LONG minL = zones[0].left, minT = zones[0].top, maxR = zones[0].right, maxB = zones[0].bottom;
        for (const RECT& r : zones)
        {
            minL = (std::min)(minL, r.left);
            minT = (std::min)(minT, r.top);
            maxR = (std::max)(maxR, r.right);
            maxB = (std::max)(maxB, r.bottom);
        }
        const int half = spacing / 2;
        for (RECT& r : zones)
        {
            r.left += r.left == minL ? spacing : half;
            r.top += r.top == minT ? spacing : half;
            r.right -= r.right == maxR ? spacing : half;
            r.bottom -= r.bottom == maxB ? spacing : half;
        }
    }
}
