#pragma once

#include <algorithm>
#include <cstddef>
#include <numeric>
#include <string>
#include <string_view>
#include <vector>

namespace fangcun {

inline constexpr bool usesStandaloneDesktopCandidateStyle(std::string_view skinId) {
    return skinId == "fangcun.win-silver-mist" ||
           skinId == "fangcun.win-ink-paper" ||
           skinId == "fangcun.win-graphite";
}

inline constexpr bool usesDesktopCandidateStyle(std::string_view skinId) {
    return usesStandaloneDesktopCandidateStyle(skinId) ||
           skinId == "fangcun.grass-mechanical" ||
           skinId == "fangcun.geek-mechanical" ||
           skinId == "fangcun.frosted-glass";
}

inline constexpr float desktopFirstCandidateSize(int configuredSize) {
    return 16.0f + static_cast<float>(std::clamp(configuredSize, 16, 30) - 16) * 0.5f;
}

inline constexpr float kDesktopCandidateIndexWidth = 16.0f;
inline constexpr float kDesktopPagerButtonWidth = 22.0f;
inline constexpr float kStandaloneDesktopCandidateRadius = 7.0f;
inline constexpr float kDesktopCandidateMaxWidth = 1120.0f;

// The persisted preference is an upper bound. A narrow/high-DPI monitor
// reduces the live page in BOTH the window and KeyHandler, never just the paint.
inline std::size_t compactCandidatePageSize(std::size_t preferred, float availableWidth, float textSize) {
    preferred = std::clamp<std::size_t>(preferred, 1, 9);
    const float cellMinimum = 40.0f + std::max(16.0f, textSize) + 2.0f;
    const float contentWidth = std::max(0.0f, availableWidth - 12.0f - 2.0f * kDesktopPagerButtonWidth - 6.0f);
    return std::min(preferred, std::max<std::size_t>(1, static_cast<std::size_t>(contentWidth / cellMinimum)));
}

// Partition candidates into pages whose actual measured cells fit horizontally
// without squeezing multiple phrases into unreadable single-character ellipses.
// Each page holds 1..maxPerPage items; a single candidate wider than the strip
// occupies its own page and is later clipped by fitCompactCandidateWidths.
inline std::vector<std::size_t> compactCandidatePageStarts(
    const std::vector<float>& itemWidths,
    std::size_t maxPerPage,
    float availableWithoutPager,
    float availableWithPager) {
    std::vector<std::size_t> starts;
    if (itemWidths.empty()) return starts;
    maxPerPage = std::clamp<std::size_t>(maxPerPage, 1, 9);
    availableWithoutPager = std::max(0.0f, availableWithoutPager);
    availableWithPager = std::max(0.0f, availableWithPager);

    if (itemWidths.size() <= maxPerPage) {
        float total = 0.0f;
        for (const float width : itemWidths) total += std::max(0.0f, width);
        if (total <= availableWithoutPager + 0.01f) {
            starts.push_back(0);
            return starts;
        }
    }

    std::size_t index = 0;
    while (index < itemWidths.size()) {
        starts.push_back(index);
        float used = std::max(0.0f, itemWidths[index]);
        std::size_t count = 1;
        ++index;
        while (index < itemWidths.size() && count < maxPerPage) {
            const float nextWidth = std::max(0.0f, itemWidths[index]);
            if (used + nextWidth > availableWithPager + 0.01f) break;
            used += nextWidth;
            ++count;
            ++index;
        }
    }
    return starts;
}

inline void fitCompactCandidateWidths(std::vector<float>& widths, float available, float cellMinimum) {
    if (widths.empty()) return;
    available = std::max(0.0f, available);
    cellMinimum = std::min(cellMinimum, available / static_cast<float>(widths.size()));
    for (auto& width : widths) width = std::max(width, cellMinimum);
    if (std::accumulate(widths.begin(), widths.end(), 0.0f) <= available) return;
    // Equal font sizes deserve equal shrinking priority: preserve short words,
    // then split spare space between longer phrases without sacrificing numbers.
    float spare = available - cellMinimum * static_cast<float>(widths.size());
    std::vector<float> extra;
    extra.reserve(widths.size());
    for (const auto width : widths) extra.push_back(width - cellMinimum);
    std::sort(extra.begin(), extra.end());
    float cap = 0.0f;
    for (std::size_t i = 0; i < extra.size(); ++i) {
        cap = std::max(0.0f, spare) / static_cast<float>(extra.size() - i);
        if (extra[i] >= cap) break;
        spare -= extra[i];
    }
    for (auto& width : widths) width = cellMinimum + std::min(width - cellMinimum, cap);
}

struct DesktopCandidateHeaderBounds {
    float codeLeft;
    float codeRight;
    float pageLeft;
    float pageRight;
};

inline DesktopCandidateHeaderBounds desktopCandidateHeaderBounds(float left, float right, bool reservePageCount) {
    const float codeLeft = std::min(left + 10.0f, std::max(left, right));
    const float pageRight = std::max(codeLeft, right - 10.0f);
    const float pageWidth = reservePageCount ? std::min(40.0f, (pageRight - codeLeft) * 0.5f) : 0.0f;
    const float pageLeft = pageRight - pageWidth;
    const float gap = reservePageCount ? std::min(6.0f, (pageLeft - codeLeft) * 0.5f) : 0.0f;
    return {codeLeft, pageLeft - gap, pageLeft, pageRight};
}

inline void fitHorizontalCandidateWidths(std::vector<float>& widths, float available) {
    available = std::max(available, 0.0f);
    if (widths.empty()) return;
    const float otherDemand = std::accumulate(widths.begin() + 1, widths.end(), 0.0f);
    if (widths.front() + otherDemand <= available) return;
    if (widths.size() == 1) {
        widths.front() = available;
        return;
    }

    // Preserve the enlarged first word when it fits without crowding out the rest.
    const float firstBudget = std::max(available * 0.4f, available - otherDemand);
    widths.front() = std::min(widths.front(), firstBudget);
    available -= widths.front();

    // Keep short words intact, then share the remaining width among the long ones.
    std::vector<float> sorted(widths.begin() + 1, widths.end());
    std::sort(sorted.begin(), sorted.end());
    float cap = 0.0f;
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        cap = available / static_cast<float>(sorted.size() - i);
        if (sorted[i] >= cap) break;
        available -= sorted[i];
    }
    for (std::size_t i = 1; i < widths.size(); ++i) widths[i] = std::min(widths[i], cap);
}

// Keep the part nearest the typing caret visible without changing the source
// composition or candidate/window geometry. Measure includes the leading mark.
template <typename Measure>
std::wstring fitPreeditTail(std::wstring_view text, float available, Measure measure) {
    if (text.empty() || !(available > 0.0f)) return {};
    std::wstring full(text);
    if (measure(full) <= available) return full;

    const std::wstring ellipsis(1, L'\u2026');
    if (!(measure(ellipsis) <= available)) return {};

    std::vector<std::size_t> suffixes;
    suffixes.reserve(text.size());
    for (std::size_t position = 0; position < text.size();) {
        const auto first = static_cast<unsigned int>(text[position++]);
        if (first >= 0xD800 && first <= 0xDBFF && position < text.size()) {
            const auto second = static_cast<unsigned int>(text[position]);
            if (second >= 0xDC00 && second <= 0xDFFF) ++position;
        }
        suffixes.push_back(position);
    }
    const auto suffix = [&](std::size_t index) {
        std::wstring result(ellipsis);
        result.append(text.substr(suffixes[index]));
        return result;
    };

    // Bounded logarithmic measurements for long input; the last suffix is the
    // already-measured ellipsis, so the search always has a fitting endpoint.
    std::size_t low = 0;
    std::size_t high = suffixes.size() - 1;
    while (low < high) {
        const auto middle = low + (high - low) / 2;
        if (measure(suffix(middle)) <= available) high = middle;
        else low = middle + 1;
    }
    return suffix(low);
}

} // namespace fangcun
