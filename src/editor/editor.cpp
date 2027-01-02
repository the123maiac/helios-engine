#include "editor/editor.hpp"

#include "core/log.hpp"

#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>

#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <type_traits>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#endif

namespace helios {

namespace fs = std::filesystem;

namespace {

// -----------------------------------------------------------------------------
// UE5-Inspired Charcoal-Slate + Helios Amber Palette
// -----------------------------------------------------------------------------
constexpr ImVec4 kBgDeepest     = ImVec4(0.078f, 0.082f, 0.094f, 1.00f); // #141518
constexpr ImVec4 kBgPanel       = ImVec4(0.114f, 0.122f, 0.141f, 1.00f); // #1D1F24
constexpr ImVec4 kBgElevated    = ImVec4(0.149f, 0.161f, 0.188f, 1.00f); // #262930
constexpr ImVec4 kBgHover       = ImVec4(0.192f, 0.208f, 0.243f, 1.00f); // #31353E
constexpr ImVec4 kBgActive      = ImVec4(0.243f, 0.263f, 0.306f, 1.00f); // #3E434E
constexpr ImVec4 kBorderSubtle  = ImVec4(0.204f, 0.220f, 0.259f, 0.85f); // #343842
constexpr ImVec4 kTextPrimary   = ImVec4(0.902f, 0.910f, 0.933f, 1.00f); // #E6E8EE
constexpr ImVec4 kTextMuted     = ImVec4(0.557f, 0.584f, 0.635f, 1.00f); // #8E95A2
constexpr ImVec4 kAccentAmber   = ImVec4(0.898f, 0.663f, 0.231f, 1.00f); // #E5A93B
constexpr ImVec4 kAccentAmberHi = ImVec4(0.957f, 0.745f, 0.337f, 1.00f); // #F4BE56
constexpr ImVec4 kAccentAmberDm = ImVec4(0.650f, 0.460f, 0.150f, 0.45f);
constexpr ImVec4 kColorGreen    = ImVec4(0.235f, 0.769f, 0.486f, 1.00f); // #3CC47C
constexpr ImVec4 kColorBlue     = ImVec4(0.357f, 0.659f, 0.902f, 1.00f); // #5BA8E6
constexpr ImVec4 kColorTeal     = ImVec4(0.282f, 0.722f, 0.690f, 1.00f); // #48B8B0
constexpr ImVec4 kColorPurple   = ImVec4(0.659f, 0.494f, 0.902f, 1.00f); // #A87EE6
constexpr ImVec4 kColorRed      = ImVec4(0.878f, 0.353f, 0.353f, 1.00f); // #E05A5A

constexpr ImGuiChildFlags kChildBorder =
#if defined(IMGUI_VERSION_NUM) && IMGUI_VERSION_NUM >= 19100
    ImGuiChildFlags_Borders;
#else
    ImGuiChildFlags_Border;
#endif

ImU32 toU32(const ImVec4& c, float alphaScale = 1.0f) {
    ImVec4 out = c;
    out.w *= alphaScale;
    return ImGui::ColorConvertFloat4ToU32(out);
}

template <typename TexId>
TexId toImTextureIDImpl(uint64_t id) {
    if constexpr (std::is_pointer_v<TexId>) {
        return reinterpret_cast<TexId>(static_cast<uintptr_t>(id));
    } else {
        return static_cast<TexId>(id);
    }
}

ImTextureID toImTextureID(uint64_t id) {
    return toImTextureIDImpl<ImTextureID>(id);
}

std::string toLowerCopy(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

bool containsCaseInsensitive(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    const std::string h = toLowerCopy(haystack);
    const std::string n = toLowerCopy(needle);
    return h.find(n) != std::string::npos;
}

void copyToBuffer(char* dst, size_t dstSize, const std::string& src) {
    if (!dst || dstSize == 0) return;
    std::snprintf(dst, dstSize, "%s", src.c_str());
}

std::string normalizeScriptPath(std::string path) {
    for (char& c : path) {
        if (c == '\\') c = '/';
    }
    while (path.rfind("./", 0) == 0) path.erase(0, 2);
    return path;
}

bool sameScriptFile(const std::string& a, const std::string& b) {
    const std::string na = normalizeScriptPath(a);
    const std::string nb = normalizeScriptPath(b);
    if (na.empty() || nb.empty()) return false;
    if (na == nb) return true;
    auto base = [](const std::string& p) {
        const size_t slash = p.find_last_of('/');
        return slash == std::string::npos ? p : p.substr(slash + 1);
    };
    return base(na) == base(nb);
}

std::string formatBytes(uintmax_t bytes) {
    char buf[64];
    if (bytes >= 1024ull * 1024ull) {
        std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ull) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return std::string(buf);
}

std::string formatCount(uint64_t n) {
    char buf[64];
    if (n >= 1000000ull) {
        std::snprintf(buf, sizeof(buf), "%.2fM", static_cast<double>(n) / 1000000.0);
    } else if (n >= 1000ull) {
        std::snprintf(buf, sizeof(buf), "%.1fK", static_cast<double>(n) / 1000.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(n));
    }
    return std::string(buf);
}

std::string formatTimeOfDay(float hours) {
    float wrapped = std::fmod(hours, 24.0f);
    if (wrapped < 0.0f) wrapped += 24.0f;
    const int hh = static_cast<int>(wrapped);
    const int mm = static_cast<int>((wrapped - static_cast<float>(hh)) * 60.0f) % 60;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", hh, mm);
    return std::string(buf);
}

std::string formatTimestamp(double sec) {
    if (sec < 0.0) sec = 0.0;
    const int totalSec = static_cast<int>(sec);
    const int mm = (totalSec / 60) % 100;
    const int ss = totalSec % 60;
    const int ms = static_cast<int>((sec - std::floor(sec)) * 1000.0);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d.%03d", mm, ss, ms);
    return std::string(buf);
}

int32_t findAssetByKeywords(const std::vector<std::string>& names, const std::vector<std::string>& keywords) {
    for (const auto& kw : keywords) {
        for (size_t i = 0; i < names.size(); ++i) {
            if (containsCaseInsensitive(names[i], kw)) {
                return static_cast<int32_t>(i);
            }
        }
    }
    return -1;
}

std::vector<std::string> gatherMeshNames(const AssetLibrary& assets) {
    std::vector<std::string> out;
    out.reserve(assets.meshes.size());
    for (const auto& m : assets.meshes) out.push_back(m.name);
    return out;
}

std::vector<std::string> gatherMaterialNames(const AssetLibrary& assets) {
    std::vector<std::string> out;
    out.reserve(assets.materials.size());
    for (const auto& m : assets.materials) out.push_back(m.name);
    return out;
}

// -----------------------------------------------------------------------------
// Custom Vector Icon Helpers (zero icon-font dependency, crisp at any DPI)
// -----------------------------------------------------------------------------
void drawPillBadge(const char* text, const ImVec4& bgColor, const ImVec4& textColor, const ImVec2& pad = ImVec2(7.0f, 2.5f)) {
    const ImVec2 textSize = ImGui::CalcTextSize(text);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 size(textSize.x + pad.x * 2.0f, textSize.y + pad.y * 2.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), toU32(bgColor), size.y * 0.5f);
    dl->AddText(ImVec2(pos.x + pad.x, pos.y + pad.y), toU32(textColor), text);
    ImGui::Dummy(size);
}

bool drawIconButton(const char* id, bool active, const ImVec4& activeAccent, const ImVec2& size, int iconType, const char* tooltip) {
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, size);
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec4 bg = kBgElevated;
    if (held) bg = kBgActive;
    else if (hovered) bg = kBgHover;
    if (active) {
        bg = ImVec4(activeAccent.x * 0.25f + 0.08f, activeAccent.y * 0.25f + 0.08f, activeAccent.z * 0.25f + 0.09f, 1.0f);
    }

    const ImVec2 pMax(pos.x + size.x, pos.y + size.y);
    dl->AddRectFilled(pos, pMax, toU32(bg), 4.0f);
    dl->AddRect(pos, pMax, toU32(active ? activeAccent : kBorderSubtle, active ? 0.9f : 0.6f), 4.0f, 0, 1.0f);

    const ImVec2 c(pos.x + size.x * 0.5f, pos.y + size.y * 0.5f);
    const float r = std::min(size.x, size.y) * 0.28f;
    const ImU32 fg = toU32(active ? activeAccent : (hovered ? kTextPrimary : ImVec4(0.78f, 0.80f, 0.84f, 1.0f)));

    switch (iconType) {
        case 0: // Select cursor arrow
        {
            ImVec2 pts[4] = {
                ImVec2(c.x - r * 0.55f, c.y - r * 0.85f),
                ImVec2(c.x + r * 0.70f, c.y + r * 0.15f),
                ImVec2(c.x + r * 0.05f, c.y + r * 0.25f),
                ImVec2(c.x - r * 0.35f, c.y + r * 0.90f),
            };
            dl->AddConvexPolyFilled(pts, 4, fg);
            break;
        }
        case 1: // Translate (4-way arrows)
        {
            dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), fg, 1.8f);
            dl->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), fg, 1.8f);
            const float a = r * 0.36f;
            dl->AddTriangleFilled(ImVec2(c.x, c.y - r - 1.5f), ImVec2(c.x - a, c.y - r + a), ImVec2(c.x + a, c.y - r + a), fg);
            dl->AddTriangleFilled(ImVec2(c.x, c.y + r + 1.5f), ImVec2(c.x - a, c.y + r - a), ImVec2(c.x + a, c.y + r - a), fg);
            dl->AddTriangleFilled(ImVec2(c.x - r - 1.5f, c.y), ImVec2(c.x - r + a, c.y - a), ImVec2(c.x - r + a, c.y + a), fg);
            dl->AddTriangleFilled(ImVec2(c.x + r + 1.5f, c.y), ImVec2(c.x + r - a, c.y - a), ImVec2(c.x + r - a, c.y + a), fg);
            break;
        }
        case 2: // Rotate (orbit ring + arrow)
        {
            dl->AddCircle(c, r * 0.85f, fg, 20, 1.7f);
            dl->AddTriangleFilled(
                ImVec2(c.x + r * 0.85f, c.y - r * 0.25f),
                ImVec2(c.x + r * 0.45f, c.y + r * 0.20f),
                ImVec2(c.x + r * 1.15f, c.y + r * 0.20f),
                fg);
            break;
        }
        case 3: // Scale (nested squares + diagonal)
        {
            dl->AddRect(ImVec2(c.x - r * 0.85f, c.y - r * 0.85f), ImVec2(c.x + r * 0.85f, c.y + r * 0.85f), fg, 1.0f, 0, 1.4f);
            dl->AddRectFilled(ImVec2(c.x - r * 0.85f, c.y + r * 0.10f), ImVec2(c.x - r * 0.10f, c.y + r * 0.85f), fg, 0.5f);
            dl->AddLine(ImVec2(c.x - r * 0.05f, c.y + r * 0.05f), ImVec2(c.x + r * 0.65f, c.y - r * 0.65f), fg, 1.5f);
            break;
        }
        case 4: // Play triangle
        {
            const ImU32 playCol = toU32(active ? kColorGreen : (hovered ? kColorGreen : ImVec4(0.32f, 0.82f, 0.54f, 1.0f)));
            dl->AddTriangleFilled(
                ImVec2(c.x - r * 0.55f, c.y - r * 0.85f),
                ImVec2(c.x - r * 0.55f, c.y + r * 0.85f),
                ImVec2(c.x + r * 0.85f, c.y),
                playCol);
            break;
        }
        case 5: // Pause bars
        {
            const ImU32 col = toU32(active ? kAccentAmber : (hovered ? kTextPrimary : ImVec4(0.82f, 0.84f, 0.88f, 1.0f)));
            dl->AddRectFilled(ImVec2(c.x - r * 0.68f, c.y - r * 0.80f), ImVec2(c.x - r * 0.18f, c.y + r * 0.80f), col, 1.5f);
            dl->AddRectFilled(ImVec2(c.x + r * 0.18f, c.y - r * 0.80f), ImVec2(c.x + r * 0.68f, c.y + r * 0.80f), col, 1.5f);
            break;
        }
        case 6: // Stop square
        {
            const ImU32 col = toU32(active ? kColorRed : (hovered ? kColorRed : ImVec4(0.82f, 0.44f, 0.44f, 1.0f)));
            dl->AddRectFilled(ImVec2(c.x - r * 0.68f, c.y - r * 0.68f), ImVec2(c.x + r * 0.68f, c.y + r * 0.68f), col, 2.0f);
            break;
        }
        case 7: // Snap grid
        {
            const float g = r * 0.72f;
            dl->AddLine(ImVec2(c.x - g, c.y - r * 0.3f), ImVec2(c.x + g, c.y - r * 0.3f), fg, 1.3f);
            dl->AddLine(ImVec2(c.x - g, c.y + r * 0.3f), ImVec2(c.x + g, c.y + r * 0.3f), fg, 1.3f);
            dl->AddLine(ImVec2(c.x - r * 0.3f, c.y - g), ImVec2(c.x - r * 0.3f, c.y + g), fg, 1.3f);
            dl->AddLine(ImVec2(c.x + r * 0.3f, c.y - g), ImVec2(c.x + r * 0.3f, c.y + g), fg, 1.3f);
            break;
        }
        case 8: // Debug step into (down arrow onto target line)
        {
            dl->AddLine(ImVec2(c.x, c.y - r * 0.95f), ImVec2(c.x, c.y + r * 0.10f), fg, 1.6f);
            dl->AddTriangleFilled(
                ImVec2(c.x, c.y + r * 0.62f),
                ImVec2(c.x - r * 0.46f, c.y - r * 0.02f),
                ImVec2(c.x + r * 0.46f, c.y - r * 0.02f),
                fg);
            dl->AddLine(ImVec2(c.x - r * 0.85f, c.y + r * 0.85f), ImVec2(c.x + r * 0.85f, c.y + r * 0.85f), fg, 1.5f);
            break;
        }
        case 9: // Debug step over (arc over target line)
        {
            ImVec2 pts[12];
            for (int i = 0; i < 12; ++i) {
                const float t = static_cast<float>(i) / 11.0f;
                pts[i] = ImVec2(c.x - r * 0.85f + t * r * 1.30f,
                    c.y + r * 0.25f - std::sin(t * 3.14159265f) * r * 1.15f);
            }
            dl->AddPolyline(pts, 12, fg, ImDrawFlags_None, 1.6f);
            dl->AddTriangleFilled(
                ImVec2(c.x + r * 0.95f, c.y + r * 0.36f),
                ImVec2(c.x + r * 0.38f, c.y + r * 0.10f),
                ImVec2(c.x + r * 0.80f, c.y - r * 0.18f),
                fg);
            dl->AddLine(ImVec2(c.x - r * 0.85f, c.y + r * 0.78f), ImVec2(c.x + r * 0.85f, c.y + r * 0.78f), fg, 1.5f);
            break;
        }
        case 10: // Debug step out (up arrow leaving target line)
        {
            dl->AddLine(ImVec2(c.x, c.y + r * 0.55f), ImVec2(c.x, c.y - r * 0.35f), fg, 1.6f);
            dl->AddTriangleFilled(
                ImVec2(c.x, c.y - r * 0.95f),
                ImVec2(c.x - r * 0.46f, c.y - r * 0.28f),
                ImVec2(c.x + r * 0.46f, c.y - r * 0.28f),
                fg);
            dl->AddLine(ImVec2(c.x - r * 0.85f, c.y + r * 0.85f), ImVec2(c.x + r * 0.85f, c.y + r * 0.85f), fg, 1.5f);
            break;
        }
        default:
            break;
    }

    if (hovered && tooltip && tooltip[0] != '\0') {
        ImGui::SetTooltip("%s", tooltip);
    }
    return pressed;
}

bool drawEyeToggle(const char* id, bool visible) {
    const ImVec2 size(18.0f, 16.0f);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, size);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(pos.x + size.x * 0.5f, pos.y + size.y * 0.5f);
    const ImU32 col = toU32(visible ? (hovered ? kAccentAmber : kTextMuted) : ImVec4(0.38f, 0.40f, 0.45f, 0.7f));
    // Crisp almond eye outline (compatible across all ImGui versions)
    const int segs = 10;
    ImVec2 upper[segs + 1];
    ImVec2 lower[segs + 1];
    for (int i = 0; i <= segs; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(segs);
        const float x = (t * 2.0f - 1.0f) * 6.5f;
        const float y = std::sin(t * 3.14159265f) * 3.8f;
        upper[i] = ImVec2(c.x + x, c.y - y);
        lower[i] = ImVec2(c.x + x, c.y + y);
    }
    dl->AddPolyline(upper, segs + 1, col, ImDrawFlags_None, 1.25f);
    dl->AddPolyline(lower, segs + 1, col, ImDrawFlags_None, 1.25f);
    if (visible) {
        dl->AddCircleFilled(c, 2.0f, col, 12);
    } else {
        dl->AddLine(ImVec2(c.x - 6.0f, c.y + 4.5f), ImVec2(c.x + 6.0f, c.y - 4.5f), toU32(kColorRed, 0.85f), 1.4f);
    }
    if (hovered) {
        ImGui::SetTooltip("%s", visible ? "Hide Mesh" : "Show Mesh");
    }
    return pressed;
}

bool drawVec3Control(const char* label, glm::vec3& values, float resetValue, float speed, const char* fmt = "%.3f", float minVal = 0.0f, float maxVal = 0.0f) {
    bool changed = false;
    ImGui::PushID(label);

    const float availW = ImGui::GetContentRegionAvail().x;
    const float labelW = std::clamp(availW * 0.28f, 62.0f, 92.0f);

    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kTextMuted, "%s", label);
    ImGui::SameLine(labelW);

    const float remainingW = std::max(90.0f, ImGui::GetContentRegionAvail().x - 24.0f);
    const float btnW = 16.0f;
    const float spacing = 3.0f;
    const float dragW = std::max(24.0f, (remainingW - (btnW + spacing) * 3.0f - spacing * 2.0f) / 3.0f);

    const ImVec4 axisColors[3] = {
        ImVec4(0.76f, 0.25f, 0.27f, 1.0f),
        ImVec4(0.24f, 0.62f, 0.34f, 1.0f),
        ImVec4(0.24f, 0.45f, 0.78f, 1.0f)
    };
    const char* axisLabels[3] = {"X", "Y", "Z"};
    const char* dragIds[3] = {"##X", "##Y", "##Z"};
    float* comps[3] = {&values.x, &values.y, &values.z};

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing, 2.0f));
    for (int i = 0; i < 3; ++i) {
        ImGui::PushStyleColor(ImGuiCol_Button, axisColors[i]);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(axisColors[i].x + 0.1f, axisColors[i].y + 0.1f, axisColors[i].z + 0.1f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, axisColors[i]);
        if (ImGui::Button(axisLabels[i], ImVec2(btnW, 0.0f))) {
            *comps[i] = resetValue;
            changed = true;
        }
        ImGui::PopStyleColor(3);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(dragW);
        if (ImGui::DragFloat(dragIds[i], comps[i], speed, minVal, maxVal, fmt)) {
            changed = true;
        }
        if (i < 2) ImGui::SameLine();
    }

    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, kBgElevated);
    if (ImGui::Button("R##Reset", ImVec2(20.0f, 0.0f))) {
        values = glm::vec3(resetValue);
        changed = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Reset %s", label);
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    ImGui::PopID();
    return changed;
}

void drawSectionHeader(const char* title) {
    ImGui::Spacing();
    ImGui::TextColored(kAccentAmber, "%s", title);
    const ImVec2 minP = ImGui::GetItemRectMin();
    const float w = ImGui::GetContentRegionAvail().x;
    const float y = ImGui::GetItemRectMax().y + 2.0f;
    ImGui::GetWindowDrawList()->AddLine(ImVec2(minP.x, y), ImVec2(minP.x + w, y), toU32(kBorderSubtle), 1.0f);
    ImGui::Dummy(ImVec2(0.0f, 3.0f));
}

ImVec4 getEntityAccentColor(const Registry& registry, EntityId e) {
    if (registry.has<PlayerControllerComponent>(e)) return kColorGreen;
    if (registry.has<TerrainComponent>(e)) return ImVec4(0.45f, 0.72f, 0.36f, 1.0f);
    if (registry.has<FoliageComponent>(e)) return ImVec4(0.32f, 0.80f, 0.45f, 1.0f);
    if (registry.has<SkeletonComponent>(e) || registry.has<AnimatorComponent>(e)) return kColorPurple;
    if (registry.has<AudioReverbZoneComponent>(e)) return kColorTeal;
    if (registry.has<LightComponent>(e)) return kAccentAmber;
    if (registry.has<CameraComponent>(e)) return kColorBlue;
    if (registry.has<ScriptComponent>(e)) return kColorPurple;
    if (registry.has<RigidBodyComponent>(e) && registry.get<RigidBodyComponent>(e).type == RigidBodyType::Dynamic) return kColorTeal;
    if (registry.has<MeshRendererComponent>(e)) return ImVec4(0.68f, 0.72f, 0.78f, 1.0f);
    return kTextMuted;
}

const char* getEntityKindGlyph(const Registry& registry, EntityId e) {
    if (registry.has<PlayerControllerComponent>(e)) return "P";
    if (registry.has<TerrainComponent>(e)) return "T";
    if (registry.has<FoliageComponent>(e)) return "F";
    if (registry.has<SkeletonComponent>(e) || registry.has<AnimatorComponent>(e)) return "S";
    if (registry.has<AudioReverbZoneComponent>(e)) return "Z";
    if (registry.has<LightComponent>(e)) return "L";
    if (registry.has<CameraComponent>(e)) return "C";
    if (registry.has<AudioSourceComponent>(e) && !registry.has<MeshRendererComponent>(e)) return "A";
    if (registry.has<MeshRendererComponent>(e)) return "M";
    return "E";
}

void drawHudItemsOverlay(ImDrawList* dl, const ImVec2& minP, const ImVec2& size, const std::vector<HudItem>& items) {
    if (!dl || items.empty() || size.x < 1.0f || size.y < 1.0f) return;
    ImFont* font = ImGui::GetFont();
    const float baseFontSize = ImGui::GetFontSize();
    for (const HudItem& item : items) {
        const float px = item.normalized ? (minP.x + item.x * size.x) : (minP.x + item.x);
        const float py = item.normalized ? (minP.y + item.y * size.y) : (minP.y + item.y);
        const ImVec4 col(item.color.r, item.color.g, item.color.b, item.color.a);
        if (!item.isText) {
            const float pw = item.normalized ? (item.w * size.x) : item.w;
            const float ph = item.normalized ? (item.h * size.y) : item.h;
            dl->AddRectFilled(ImVec2(px, py), ImVec2(px + pw, py + ph), toU32(col), 3.0f);
        } else if (!item.text.empty()) {
            const float fSize = baseFontSize * std::clamp(item.scale, 0.4f, 4.0f);
            dl->AddText(font, fSize, ImVec2(px + 1.0f, py + 1.0f), toU32(ImVec4(0.0f, 0.0f, 0.0f, col.w * 0.72f)), item.text.c_str());
            dl->AddText(font, fSize, ImVec2(px, py), toU32(col), item.text.c_str());
        }
    }
}

std::string sanitizeFilename(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (char ch : raw) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '_' || c == '-') out.push_back(static_cast<char>(std::tolower(c)));
        else if (c == ' ' || c == '.') out.push_back('_');
    }
    return out.empty() ? std::string("entity") : out;
}

std::string trimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

bool containsAnyChar(const std::string& s, const char* chars) {
    return s.find_first_of(chars) != std::string::npos;
}

glm::quat safeNormalizeQuat(const glm::quat& q) {
    const float lenSq = glm::dot(q, q);
    if (!std::isfinite(lenSq) || lenSq <= 1e-8f) {
        return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }
    return q / std::sqrt(lenSq);
}

} // namespace

// -----------------------------------------------------------------------------
// Lifecycle & Theme
// -----------------------------------------------------------------------------
void EditorUI::init(EditorState& state) {
    assetsRoot_ = resolveAssetsRoot();
    copyToBuffer(scenePathBuf_.data(), scenePathBuf_.size(), "assets/scenes/untitled.json");
    copyToBuffer(screenshotPathBuf_.data(), screenshotPathBuf_.size(), "tests/screenshot.png");
    copyToBuffer(prefabPathBuf_.data(), prefabPathBuf_.size(), "assets/prefabs/entity.prefab.json");
    copyToBuffer(exportDirBuf_.data(), exportDirBuf_.size(), state.exportGameDir.empty() ? "dist/HeliosGame" : state.exportGameDir);
    copyToBuffer(exportTitleBuf_.data(), exportTitleBuf_.size(), state.exportGameTitle.empty() ? "Helios Game" : state.exportGameTitle);

    frameTimeHistory_.fill(0.0f);
    gpuTimeHistory_.fill(0.0f);
    cpuTimeHistory_.fill(0.0f);

    if (ImGui::GetCurrentContext() != nullptr) {
        applyTheme();
        themeApplied_ = true;
    }

    refreshContentEntries(true);
    assistant_.init();
    HELIOS_INFO("Editor", "Helios EditorUI initialized (assets root: {})", assetsRoot_.empty() ? "<not found>" : assetsRoot_);
}

void EditorUI::shutdown() {
    assistant_.shutdown();
    contentEntries_.clear();
    discoveredScripts_.clear();
    discoveredScenes_.clear();
    themeApplied_ = false;
    layoutBuilt_ = false;
}

void EditorUI::ensureThemeApplied() {
    if (!themeApplied_ && ImGui::GetCurrentContext() != nullptr) {
        applyTheme();
        themeApplied_ = true;
    }
}

void EditorUI::applyTheme() {
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(8.0f, 8.0f);
    style.FramePadding = ImVec2(7.0f, 4.0f);
    style.CellPadding = ImVec2(5.0f, 3.0f);
    style.ItemSpacing = ImVec2(7.0f, 5.0f);
    style.ItemInnerSpacing = ImVec2(5.0f, 4.0f);
    style.IndentSpacing = 16.0f;
    style.ScrollbarSize = 11.0f;
    style.GrabMinSize = 9.0f;

    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.TabBorderSize = 0.0f;

    style.WindowRounding = 5.0f;
    style.ChildRounding = 4.0f;
    style.FrameRounding = 4.0f;
    style.PopupRounding = 5.0f;
    style.ScrollbarRounding = 6.0f;
    style.GrabRounding = 3.0f;
    style.TabRounding = 4.0f;
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.DockingSeparatorSize = 3.0f;
    style.SeparatorTextBorderSize = 1.0f;

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = kTextPrimary;
    c[ImGuiCol_TextDisabled] = kTextMuted;
    c[ImGuiCol_WindowBg] = kBgPanel;
    c[ImGuiCol_ChildBg] = ImVec4(0.098f, 0.104f, 0.122f, 1.00f);
    c[ImGuiCol_PopupBg] = ImVec4(0.129f, 0.137f, 0.161f, 0.98f);
    c[ImGuiCol_Border] = kBorderSubtle;
    c[ImGuiCol_BorderShadow] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_FrameBg] = kBgElevated;
    c[ImGuiCol_FrameBgHovered] = kBgHover;
    c[ImGuiCol_FrameBgActive] = kBgActive;
    c[ImGuiCol_TitleBg] = kBgDeepest;
    c[ImGuiCol_TitleBgActive] = ImVec4(0.102f, 0.110f, 0.129f, 1.00f);
    c[ImGuiCol_TitleBgCollapsed] = kBgDeepest;
    c[ImGuiCol_MenuBarBg] = kBgDeepest;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.070f, 0.075f, 0.086f, 0.65f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.27f, 0.29f, 0.34f, 1.00f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.36f, 0.39f, 0.45f, 1.00f);
    c[ImGuiCol_ScrollbarGrabActive] = kAccentAmber;
    c[ImGuiCol_CheckMark] = kAccentAmber;
    c[ImGuiCol_SliderGrab] = kAccentAmber;
    c[ImGuiCol_SliderGrabActive] = kAccentAmberHi;
    c[ImGuiCol_Button] = kBgElevated;
    c[ImGuiCol_ButtonHovered] = kBgHover;
    c[ImGuiCol_ButtonActive] = kBgActive;
    c[ImGuiCol_Header] = ImVec4(0.19f, 0.21f, 0.25f, 0.90f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.26f, 0.28f, 0.33f, 0.95f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.898f, 0.663f, 0.231f, 0.34f);
    c[ImGuiCol_Separator] = kBorderSubtle;
    c[ImGuiCol_SeparatorHovered] = kAccentAmber;
    c[ImGuiCol_SeparatorActive] = kAccentAmberHi;
    c[ImGuiCol_ResizeGrip] = ImVec4(0.898f, 0.663f, 0.231f, 0.18f);
    c[ImGuiCol_ResizeGripHovered] = ImVec4(0.898f, 0.663f, 0.231f, 0.60f);
    c[ImGuiCol_ResizeGripActive] = kAccentAmber;
    c[ImGuiCol_Tab] = ImVec4(0.102f, 0.110f, 0.129f, 1.00f);
    c[ImGuiCol_TabHovered] = kBgHover;
#if defined(IMGUI_VERSION_NUM) && IMGUI_VERSION_NUM >= 19090
    c[ImGuiCol_TabSelected] = ImVec4(0.185f, 0.200f, 0.236f, 1.00f);
    c[ImGuiCol_TabDimmed] = kBgDeepest;
    c[ImGuiCol_TabDimmedSelected] = kBgPanel;
    c[ImGuiCol_TabSelectedOverline] = kAccentAmber;
#else
    c[ImGuiCol_TabActive] = ImVec4(0.185f, 0.200f, 0.236f, 1.00f);
    c[ImGuiCol_TabUnfocused] = kBgDeepest;
    c[ImGuiCol_TabUnfocusedActive] = kBgPanel;
#endif
    c[ImGuiCol_DockingPreview] = ImVec4(0.898f, 0.663f, 0.231f, 0.45f);
    c[ImGuiCol_DockingEmptyBg] = kBgDeepest;
    c[ImGuiCol_PlotLines] = kAccentAmber;
    c[ImGuiCol_PlotLinesHovered] = kAccentAmberHi;
    c[ImGuiCol_PlotHistogram] = kColorTeal;
    c[ImGuiCol_PlotHistogramHovered] = kAccentAmber;
    c[ImGuiCol_TableHeaderBg] = ImVec4(0.137f, 0.149f, 0.173f, 1.00f);
    c[ImGuiCol_TableBorderStrong] = kBorderSubtle;
    c[ImGuiCol_TableBorderLight] = ImVec4(0.18f, 0.19f, 0.22f, 0.65f);
    c[ImGuiCol_TableRowBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1.0f, 1.0f, 1.0f, 0.025f);
    c[ImGuiCol_TextSelectedBg] = kAccentAmberDm;
    c[ImGuiCol_DragDropTarget] = kAccentAmber;
#if defined(IMGUI_VERSION_NUM) && IMGUI_VERSION_NUM >= 19140
    c[ImGuiCol_NavCursor] = kAccentAmber;
#else
    c[ImGuiCol_NavHighlight] = kAccentAmber;
#endif
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.02f, 0.02f, 0.03f, 0.65f);
}

// -----------------------------------------------------------------------------
// Main Draw Entrypoint
// -----------------------------------------------------------------------------
void EditorUI::draw(
    Registry& registry,
    AssetLibrary& assets,
    RenderSettings& settings,
    EditorState& editor,
    const FrameStats& stats) {

    if (ImGui::GetCurrentContext() == nullptr) {
        return;
    }

    ensureThemeApplied();
    ImGuizmo::BeginFrame();
    assistant_.tick(editor);

    gizmoActiveThisFrame_ = false;
    sanitizeSelection(registry, editor);
    recordProfilerSample(stats);
    if (dropFlashTimer_ > 0.0f) {
        dropFlashTimer_ = std::max(0.0f, dropFlashTimer_ - ImGui::GetIO().DeltaTime);
    }

    // Periodic lazy refresh of Content Browser if needed
    const double now = ImGui::GetTime();
    if (now - lastContentScanTime_ > 4.0) {
        refreshContentEntries(false);
    }

    // Pure fullscreen Play / screenshot mode
    if (!editor.showEditorUI) {
        drawFullscreenPlayOverlay(editor, stats);
        return;
    }

    handleShortcuts(registry, editor);

    const ImGuiViewport* mainVp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(mainVp->WorkPos);
    ImGui::SetNextWindowSize(mainVp->WorkSize);
    ImGui::SetNextWindowViewport(mainVp->ID);

    ImGuiWindowFlags hostFlags =
        ImGuiWindowFlags_MenuBar |
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("##HeliosDockSpaceHost", nullptr, hostFlags);
    ImGui::PopStyleVar(3);

    drawMainMenuBar(registry, assets, settings, editor);
    drawToolbar(registry, settings, editor, stats);
    drawStatusBar(editor, stats);

    const ImGuiID dockspaceId = ImGui::GetID("HeliosMainDockSpace_v4");
    const ImVec2 dockAvail = ImGui::GetContentRegionAvail();
    if (dockAvail.x > 64.0f && dockAvail.y > 64.0f) {
        ImGuiDockNode* existingNode = ImGui::DockBuilderGetNode(dockspaceId);
        const bool needsLayout = resetLayoutRequested_ || (!layoutBuilt_ && (existingNode == nullptr || !existingNode->IsSplitNode()));
        if (needsLayout) {
            buildDefaultLayout(dockspaceId, dockAvail.x, dockAvail.y);
            layoutBuilt_ = true;
            resetLayoutRequested_ = false;
        } else {
            layoutBuilt_ = true;
        }
    }

    ImGui::DockSpace(dockspaceId, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_None);
    ImGui::End();

    // Panels
    drawViewport(registry, assets, settings, editor, stats);
    if (showOutliner_) drawSceneOutliner(registry, assets, editor);
    if (showInspector_) drawDetailsInspector(registry, assets, editor);
    if (showContentBrowser_) drawContentBrowser(registry, assets, editor);
    if (showEnvironment_) drawEnvironmentPanel(settings, editor);
    if (showMaterialEditor_) drawMaterialEditorPanel(assets, editor);
    if (showSequencer_) drawSequencerPanel(registry, settings, editor);
    if (showProfiler_) drawProfilerPanel(stats, registry);
    if (showConsole_) drawConsolePanel();
    if (showDebugger_) drawDebuggerPanel(editor);
    if (showAssistant_) drawAssistantPanel(registry, assets, settings, editor);

    drawPopupsAndModals(registry, editor);
}

void EditorUI::buildDefaultLayout(unsigned int dockspaceId, float width, float height) {
    ImGui::DockBuilderRemoveNode(dockspaceId);
    ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspaceId, ImVec2(width, height));

    ImGuiID dockMain = dockspaceId;
    ImGuiID dockLeft = ImGui::DockBuilderSplitNode(dockMain, ImGuiDir_Left, 0.19f, nullptr, &dockMain);
    ImGuiID dockRight = ImGui::DockBuilderSplitNode(dockMain, ImGuiDir_Right, 0.24f, nullptr, &dockMain);
    ImGuiID dockBottom = ImGui::DockBuilderSplitNode(dockMain, ImGuiDir_Down, 0.24f, nullptr, &dockMain);

    ImGui::DockBuilderDockWindow("Viewport", dockMain);
    ImGui::DockBuilderDockWindow("Scene Outliner", dockLeft);
    ImGui::DockBuilderDockWindow("Details", dockRight);
    ImGui::DockBuilderDockWindow("AI Assistant", dockRight);
    ImGui::DockBuilderDockWindow("Content Browser", dockBottom);
    ImGui::DockBuilderDockWindow("Environment & Post-FX", dockBottom);
    ImGui::DockBuilderDockWindow("Material Editor", dockBottom);
    ImGui::DockBuilderDockWindow("Sequencer", dockBottom);
    ImGui::DockBuilderDockWindow("GPU Profiler", dockBottom);
    ImGui::DockBuilderDockWindow("Console Log", dockBottom);
    ImGui::DockBuilderDockWindow("Script Debugger", dockBottom);

    ImGui::DockBuilderFinish(dockspaceId);
}

void EditorUI::sanitizeSelection(const Registry& registry, EditorState& editor) {
    if (editor.selectedEntity != kInvalidEntity && !registry.isAlive(editor.selectedEntity)) {
        editor.selectedEntity = kInvalidEntity;
        cachedRotEntity_ = kInvalidEntity;
        lastSelectedForRename_ = kInvalidEntity;
    }
    if (renameTarget_ != kInvalidEntity && !registry.isAlive(renameTarget_)) {
        renameTarget_ = kInvalidEntity;
        renameModal_ = false;
    }
    if (prefabTarget_ != kInvalidEntity && !registry.isAlive(prefabTarget_)) {
        prefabTarget_ = kInvalidEntity;
        savePrefabModal_ = false;
    }
    if (seqEntity_ != kInvalidEntity && !registry.isAlive(seqEntity_)) {
        seqEntity_ = kInvalidEntity;
        entityKeys_.clear();
    }
    if (editor.isPlaying && seqPlaying_) {
        seqPlaying_ = false;
    }
}

void EditorUI::handleShortcuts(Registry& registry, EditorState& editor) {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || editor.cursorLocked) {
        return;
    }

    const bool rightMouseHeld = ImGui::IsMouseDown(ImGuiMouseButton_Right);
    if (rightMouseHeld) {
        // Never fight RMB + WASD/Q/E fly camera
        return;
    }

    const bool ctrl = io.KeyCtrl;

    // Scene/play shortcuts (Application owns F5/Ctrl+S directly when polling GLFW,
    // so only expose gizmo/edit shortcuts here to avoid double-triggering).
    if (!editor.isPlaying) {
        if (ctrl && !io.KeyAlt) {
            if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
                if (io.KeyShift) editor.requestRedo = true;
                else editor.requestUndo = true;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
                editor.requestRedo = true;
            }
        }
        if (!ctrl && !io.KeyAlt) {
            if (ImGui::IsKeyPressed(ImGuiKey_Q, false)) editor.gizmoMode = 0;
            if (ImGui::IsKeyPressed(ImGuiKey_W, false)) editor.gizmoMode = 1;
            if (ImGui::IsKeyPressed(ImGuiKey_E, false)) editor.gizmoMode = 2;
            if (ImGui::IsKeyPressed(ImGuiKey_R, false)) editor.gizmoMode = 3;
            if (ImGui::IsKeyPressed(ImGuiKey_F, false) && editor.selectedEntity != kInvalidEntity) {
                focusCameraOnEntity(editor.selectedEntity, registry, editor);
            }
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && editor.selectedEntity != kInvalidEntity) {
            editor.requestDeleteSelected = true;
        }
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_D, false) && editor.selectedEntity != kInvalidEntity) {
            editor.requestDuplicateSelected = true;
        }
    }
}

// -----------------------------------------------------------------------------
// Main Menu Bar
// -----------------------------------------------------------------------------
void EditorUI::drawMainMenuBar(Registry& registry, AssetLibrary& assets, RenderSettings& settings, EditorState& editor) {
    if (!ImGui::BeginMenuBar()) return;

    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New Blank Scene")) {
            editor.requestNewEmptyScene = true;
        }
        if (ImGui::MenuItem("Open Sunlit Valley Demo")) {
            editor.requestOpenValley = true;
        }
        if (ImGui::MenuItem("Open Temple Courtyard Demo")) {
            editor.requestResetScene = true;
        }
        if (ImGui::MenuItem("Open Playable Arena Example")) {
            editor.requestOpenArena = true;
        }
        if (ImGui::MenuItem("Open Voxel Open World")) {
            editor.requestOpenVoxel = true;
        }
        if (std::filesystem::exists(".helios/autosave/autosave_scene.json") && ImGui::MenuItem("Recover Autosave")) {
            editor.requestRecoverAutosave = true;
        }
        if (ImGui::MenuItem("Open Scene...")) {
            refreshContentEntries(true);
            openSceneModal_ = true;
        }
        if (ImGui::MenuItem("Import glTF / GLB...")) {
#ifdef _WIN32
            char pathBuf[512]{};
            OPENFILENAMEA ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.lpstrFilter = "glTF / GLB Models (*.glb;*.gltf)\0*.glb;*.gltf\0All Files (*.*)\0*.*\0";
            ofn.lpstrFile = pathBuf;
            ofn.nMaxFile = sizeof(pathBuf);
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameA(&ofn)) {
                editor.pendingGltfPath = pathBuf;
                editor.requestImportGltf = true;
            }
#else
            editor.statusMessage = "Native file dialog is Windows-only; drag-and-drop .glb/.gltf onto the viewport.";
#endif
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Save Scene", "Ctrl+S")) {
            if (editor.activeScenePath.empty()) {
                editor.pendingScenePath = "assets/scenes/untitled.json";
            } else {
                editor.pendingScenePath = editor.activeScenePath;
            }
            editor.requestSaveScene = true;
        }
        if (ImGui::MenuItem("Save Scene As...")) {
            copyToBuffer(scenePathBuf_.data(), scenePathBuf_.size(),
                editor.activeScenePath.empty() ? "assets/scenes/untitled.json" : editor.activeScenePath);
            saveSceneAsModal_ = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Export Standalone Game...")) {
            copyToBuffer(exportDirBuf_.data(), exportDirBuf_.size(), editor.exportGameDir.empty() ? "dist/HeliosGame" : editor.exportGameDir);
            copyToBuffer(exportTitleBuf_.data(), exportTitleBuf_.size(), editor.exportGameTitle.empty() ? "Helios Game" : editor.exportGameTitle);
            exportGameModal_ = true;
        }
        if (ImGui::MenuItem("Capture Screenshot...")) {
            screenshotModal_ = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Quit", "Alt+F4")) {
            editor.requestQuit = true;
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Edit")) {
        char undoText[128];
        if (editor.undoCount > 0 && !editor.undoLabel.empty()) {
            std::snprintf(undoText, sizeof(undoText), "Undo: %s (%zu)", editor.undoLabel.c_str(), editor.undoCount);
        } else {
            std::snprintf(undoText, sizeof(undoText), "Undo (%zu)", editor.undoCount);
        }
        if (ImGui::MenuItem(undoText, "Ctrl+Z", false, editor.undoCount > 0 && !editor.isPlaying)) {
            editor.requestUndo = true;
        }
        char redoText[128];
        if (editor.redoCount > 0 && !editor.redoLabel.empty()) {
            std::snprintf(redoText, sizeof(redoText), "Redo: %s (%zu)", editor.redoLabel.c_str(), editor.redoCount);
        } else {
            std::snprintf(redoText, sizeof(redoText), "Redo (%zu)", editor.redoCount);
        }
        if (ImGui::MenuItem(redoText, "Ctrl+Y", false, editor.redoCount > 0 && !editor.isPlaying)) {
            editor.requestRedo = true;
        }
        ImGui::Separator();
        const bool hasSel = editor.selectedEntity != kInvalidEntity && registry.isAlive(editor.selectedEntity);
        if (ImGui::MenuItem("Duplicate Selected", "Ctrl+D", false, hasSel && !editor.isPlaying)) {
            editor.requestDuplicateSelected = true;
        }
        if (ImGui::MenuItem("Delete Selected", "Delete", false, hasSel && !editor.isPlaying)) {
            editor.requestDeleteSelected = true;
        }
        if (ImGui::MenuItem("Focus Selected", "F", false, hasSel)) {
            focusCameraOnEntity(editor.selectedEntity, registry, editor);
        }
        ImGui::Separator();
        ImGui::MenuItem("World Gizmo Space", nullptr, &editor.gizmoWorld);
        ImGui::MenuItem("Grid Snap", nullptr, &editor.snapEnabled);
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("View")) {
        ImGui::MenuItem("Scene Outliner", nullptr, &showOutliner_);
        ImGui::MenuItem("Details", nullptr, &showInspector_);
        ImGui::MenuItem("Content Browser", nullptr, &showContentBrowser_);
        ImGui::MenuItem("Environment & Post-FX", nullptr, &showEnvironment_);
        ImGui::MenuItem("Material Editor", nullptr, &showMaterialEditor_);
        ImGui::MenuItem("Sequencer", nullptr, &showSequencer_);
        ImGui::MenuItem("GPU Profiler", nullptr, &showProfiler_);
        ImGui::MenuItem("Console Log", nullptr, &showConsole_);
        ImGui::MenuItem("Script Debugger", nullptr, &showDebugger_);
        ImGui::MenuItem("AI Assistant", nullptr, &showAssistant_);
        ImGui::Separator();
        if (ImGui::MenuItem("Reset Default Layout")) {
            showOutliner_ = showInspector_ = showContentBrowser_ = showEnvironment_ =
                showMaterialEditor_ = showSequencer_ = showProfiler_ = showConsole_ = showDebugger_ = showAssistant_ = true;
            resetLayoutRequested_ = true;
        }
        ImGui::Separator();
        ImGui::MenuItem("Wireframe Mode", nullptr, &settings.wireframe);
        ImGui::MenuItem("Debug Bounds", nullptr, &settings.showDebugBounds);
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Create")) {
        if (ImGui::MenuItem("Empty Entity")) spawnPresetEntity("empty", registry, assets, editor);
        if (ImGui::MenuItem("Stone Block / Cube")) spawnPresetEntity("block", registry, assets, editor);
        if (ImGui::MenuItem("Sphere")) spawnPresetEntity("sphere", registry, assets, editor);
        if (ImGui::MenuItem("Fluted Column")) spawnPresetEntity("column", registry, assets, editor);
        if (ImGui::MenuItem("Bronze Brazier")) spawnPresetEntity("brazier", registry, assets, editor);
        ImGui::Separator();
        if (ImGui::MenuItem("Point Light")) spawnPresetEntity("point_light", registry, assets, editor);
        if (ImGui::MenuItem("Spot Light")) spawnPresetEntity("spot_light", registry, assets, editor);
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Tools")) {
        if (ImGui::MenuItem("Play / Stop", "F5")) {
            if (editor.isPlaying) editor.requestStop = true;
            else editor.requestPlay = true;
        }
        if (ImGui::MenuItem("Pause / Resume", nullptr, editor.isPaused, editor.isPlaying)) {
            editor.requestPause = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Show Script Debugger", nullptr, &showDebugger_)) {}
        {
            auto& dbg = editor.scriptDebugger;
            const bool dbgPaused = dbg.paused;
            ImGui::BeginDisabled(!dbgPaused);
            if (ImGui::MenuItem("Debugger: Continue", "F6")) dbg.requestContinue = true;
            if (ImGui::MenuItem("Debugger: Step Into", "F7")) dbg.requestStepInto = true;
            if (ImGui::MenuItem("Debugger: Step Over", "F8")) dbg.requestStepOver = true;
            if (ImGui::MenuItem("Debugger: Step Out", "Shift+F8")) dbg.requestStepOut = true;
            if (ImGui::MenuItem("Debugger: Abort Paused Script")) dbg.requestAbort = true;
            ImGui::EndDisabled();
            ImGui::BeginDisabled(dbgPaused || !editor.isPlaying);
            if (ImGui::MenuItem("Debugger: Pause Script", "F6")) dbg.requestPause = true;
            ImGui::EndDisabled();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Audit Scene")) {
            size_t visibleRenderers = 0, lights = 0, missingMeshes = 0, missingMats = 0, badScales = 0, dupNames = 0;
            std::unordered_set<std::string> seenNames;
            for (EntityId eid : registry.entities()) {
                if (!registry.isAlive(eid)) continue;
                const std::string ename = registry.getName(eid);
                if (!seenNames.insert(ename).second) ++dupNames;
                if (const auto* tf = registry.tryGet<TransformComponent>(eid)) {
                    if (tf->scale.x <= 0.0f || tf->scale.y <= 0.0f || tf->scale.z <= 0.0f) {
                        ++badScales;
                        HELIOS_WARN("Audit", "Entity '{}' has non-positive scale ({}, {}, {})", ename, tf->scale.x, tf->scale.y, tf->scale.z);
                    }
                }
                if (const auto* mr = registry.tryGet<MeshRendererComponent>(eid)) {
                    if (mr->visible) ++visibleRenderers;
                    if (!mr->meshName.empty() && !registry.has<TerrainComponent>(eid) && assets.findMeshIndex(mr->meshName) < 0) {
                        ++missingMeshes;
                        HELIOS_ERROR("Audit", "Entity '{}' missing mesh '{}'", ename, mr->meshName);
                    }
                    if (!mr->materialName.empty() && assets.findMaterialIndex(mr->materialName) < 0) {
                        ++missingMats;
                        HELIOS_ERROR("Audit", "Entity '{}' missing material '{}'", ename, mr->materialName);
                    }
                }
                if (registry.has<LightComponent>(eid)) ++lights;
            }
            const size_t totalIssues = missingMeshes + missingMats + badScales;
            char msg[256];
            std::snprintf(msg, sizeof(msg),
                "Scene Audit: %zu ent | %zu visible meshes | %zu lights | %zu missing mesh/mat | %zu bad scale | %zu dup names",
                registry.entityCount(), visibleRenderers, lights, missingMeshes + missingMats, badScales, dupNames);
            if (totalIssues > 0) HELIOS_WARN("Audit", "{}", msg);
            else HELIOS_INFO("Audit", "{}", msg);
            editor.statusMessage = msg;
        }
        if (ImGui::MenuItem("Reload Shaders")) editor.requestReloadShaders = true;
        if (ImGui::MenuItem("Reload Scripts")) editor.requestReloadScripts = true;
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Help")) {
        if (ImGui::MenuItem("Controls & Shortcuts")) shortcutsModal_ = true;
        if (ImGui::MenuItem("About Helios Engine")) aboutModal_ = true;
        ImGui::EndMenu();
    }

    // Right-aligned active scene & GPU chip
    const std::string rightText = !editor.gpuName.empty()
        ? editor.gpuName
        : (!editor.activeScenePath.empty() ? fs::path(editor.activeScenePath).filename().string() : std::string("Untitled"));
    const float textW = ImGui::CalcTextSize(rightText.c_str()).x;
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > textW + 20.0f) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - textW - 12.0f);
        ImGui::TextColored(kTextMuted, "%s", rightText.c_str());
    }

    ImGui::EndMenuBar();
}

// -----------------------------------------------------------------------------
// Top Toolbar
// -----------------------------------------------------------------------------
void EditorUI::drawToolbar(Registry& /*registry*/, RenderSettings& settings, EditorState& editor, const FrameStats& stats) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.098f, 0.104f, 0.122f, 1.00f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 5.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 0.0f));

    if (ImGui::BeginChild("##HeliosToolbar", ImVec2(0.0f, 40.0f), kChildBorder, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        const float btnH = 26.0f;
        const float rowCenterOffset = (40.0f - btnH) * 0.5f;
        ImGui::SetCursorPosY(rowCenterOffset);

        // Brand badge
        ImGui::SetCursorPosY(rowCenterOffset + 2.0f);
        drawPillBadge("HELIOS", ImVec4(0.898f, 0.663f, 0.231f, 0.18f), kAccentAmber, ImVec2(8.0f, 3.0f));
        ImGui::SameLine();
        ImGui::SetCursorPosY(rowCenterOffset);

        ImGui::TextColored(kBorderSubtle, "|");
        ImGui::SameLine();
        ImGui::SetCursorPosY(rowCenterOffset);

        // Gizmo mode buttons
        if (drawIconButton("##GizmoSelect", editor.gizmoMode == 0, kAccentAmber, ImVec2(28.0f, btnH), 0, "Select (Q)")) editor.gizmoMode = 0;
        ImGui::SameLine();
        if (drawIconButton("##GizmoMove", editor.gizmoMode == 1, kAccentAmber, ImVec2(28.0f, btnH), 1, "Translate (W)")) editor.gizmoMode = 1;
        ImGui::SameLine();
        if (drawIconButton("##GizmoRot", editor.gizmoMode == 2, kAccentAmber, ImVec2(28.0f, btnH), 2, "Rotate (E)")) editor.gizmoMode = 2;
        ImGui::SameLine();
        if (drawIconButton("##GizmoScale", editor.gizmoMode == 3, kAccentAmber, ImVec2(28.0f, btnH), 3, "Scale (R)")) editor.gizmoMode = 3;

        ImGui::SameLine();
        ImGui::SetCursorPosY(rowCenterOffset);
        ImGui::PushStyleColor(ImGuiCol_Button, editor.gizmoWorld ? kBgElevated : ImVec4(0.24f, 0.22f, 0.15f, 1.0f));
        if (ImGui::Button(editor.gizmoWorld ? "World" : "Local", ImVec2(52.0f, btnH))) {
            editor.gizmoWorld = !editor.gizmoWorld;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toggle Gizmo Coordinate Space (World / Local)");
        ImGui::PopStyleColor();

        ImGui::SameLine();
        ImGui::SetCursorPosY(rowCenterOffset);
        if (drawIconButton("##SnapBtn", editor.snapEnabled, kAccentAmber, ImVec2(28.0f, btnH), 7, "Toggle Grid Snap")) {
            editor.snapEnabled = !editor.snapEnabled;
        }
        ImGui::SameLine();
        ImGui::SetCursorPosY(rowCenterOffset + 1.0f);
        ImGui::SetNextItemWidth(58.0f);
        const float snapSteps[] = {0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 5.0f};
        char snapLabel[24];
        std::snprintf(snapLabel, sizeof(snapLabel), "%.2g m", editor.snapValue);
        if (ImGui::BeginCombo("##SnapStep", snapLabel, ImGuiComboFlags_NoArrowButton)) {
            for (float s : snapSteps) {
                char opt[24];
                std::snprintf(opt, sizeof(opt), "%.2g m", s);
                if (ImGui::Selectable(opt, std::fabs(editor.snapValue - s) < 0.001f)) {
                    editor.snapValue = s;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Grid Snap Step");

        ImGui::SameLine();
        ImGui::SetCursorPosY(rowCenterOffset);
        ImGui::TextColored(kBorderSubtle, "|");
        ImGui::SameLine();
        ImGui::SetCursorPosY(rowCenterOffset);

        // Transport controls (Play / Pause / Stop)
        if (!editor.isPlaying) {
            if (drawIconButton("##PlayBtn", false, kColorGreen, ImVec2(32.0f, btnH), 4, "Play (F5)")) {
                editor.requestPlay = true;
            }
        } else {
            if (drawIconButton("##PauseBtn", editor.isPaused, kAccentAmber, ImVec2(32.0f, btnH), 5, editor.isPaused ? "Resume" : "Pause")) {
                editor.requestPause = true;
            }
            ImGui::SameLine();
            if (drawIconButton("##StopBtn", true, kColorRed, ImVec2(32.0f, btnH), 6, "Stop (F5)")) {
                editor.requestStop = true;
            }
        }

        // Script debugger quick controls (only shown while a breakpoint has paused execution).
        if (editor.isPlaying && editor.scriptDebugger.paused) {
            auto& dbg = editor.scriptDebugger;
            ImGui::SameLine();
            ImGui::SetCursorPosY(rowCenterOffset);
            if (drawIconButton("##DebugContinueBtn", true, kAccentAmber, ImVec2(30.0f, btnH), 4, "Continue Script (F6)")) {
                dbg.requestContinue = true;
            }
            ImGui::SameLine();
            ImGui::SetCursorPosY(rowCenterOffset);
            if (drawIconButton("##DebugStepIntoBtn", false, kAccentAmber, ImVec2(30.0f, btnH), 8, "Step Into (F7)")) {
                dbg.requestStepInto = true;
            }
            ImGui::SameLine();
            ImGui::SetCursorPosY(rowCenterOffset);
            if (drawIconButton("##DebugStepOverBtn", false, kAccentAmber, ImVec2(30.0f, btnH), 9, "Step Over (F8)")) {
                dbg.requestStepOver = true;
            }
            ImGui::SameLine();
            ImGui::SetCursorPosY(rowCenterOffset);
            if (drawIconButton("##DebugStepOutBtn", false, kAccentAmber, ImVec2(30.0f, btnH), 10, "Step Out (Shift+F8)")) {
                dbg.requestStepOut = true;
            }
            ImGui::SameLine();
            ImGui::SetCursorPosY(rowCenterOffset + 2.0f);
            drawPillBadge("DEBUG PAUSED", ImVec4(0.898f, 0.663f, 0.231f, 0.22f), kAccentAmberHi, ImVec2(8.0f, 3.0f));
        }

        ImGui::SameLine();
        ImGui::SetCursorPosY(rowCenterOffset);
        ImGui::TextColored(kBorderSubtle, "|");
        ImGui::SameLine();

        // Time-of-Day quick slider + separate HH:MM readout pill (prevents handle/text overlap)
        ImGui::SetCursorPosY(rowCenterOffset + 4.0f);
        ImGui::TextColored(kTextMuted, "Sun");
        ImGui::SameLine();
        ImGui::SetCursorPosY(rowCenterOffset + 1.0f);
        ImGui::SetNextItemWidth(92.0f);
        ImGui::SliderFloat("##QuickToD", &settings.timeOfDay, 0.0f, 24.0f, "", ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Time of Day (00:00 - 24:00)");
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetCursorPosY(rowCenterOffset + 2.0f);
        const std::string todFmt = formatTimeOfDay(settings.timeOfDay);
        drawPillBadge(todFmt.c_str(), ImVec4(0.22f, 0.24f, 0.29f, 1.0f), kAccentAmberHi, ImVec2(7.0f, 3.0f));

        // Quality Preset combo + RT status pill
        ImGui::SameLine();
        ImGui::SetCursorPosY(rowCenterOffset);
        ImGui::TextColored(kBorderSubtle, "|");
        ImGui::SameLine();
        ImGui::SetCursorPosY(rowCenterOffset + 1.0f);
        ImGui::SetNextItemWidth(86.0f);
        const char* presets[] = {"Perf", "Balanced", "Quality", "Ultra RT"};
        int presetIdx = std::clamp(settings.qualityPreset, 0, 3);
        if (ImGui::Combo("##QualityPreset", &presetIdx, presets, 4)) {
            applyQualityPreset(settings, presetIdx);
            HELIOS_INFO("Editor", "Applied quality preset: {}", presets[presetIdx]);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Render Quality Preset");

        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetCursorPosY(rowCenterOffset + 2.0f);
        const char* rtText = stats.rtEnabled ? "RT ON" : (stats.rtSupported ? "RASTER" : "NO RT");
        const ImVec4 rtFg = stats.rtEnabled ? kAccentAmberHi : (stats.rtSupported ? kColorBlue : kTextMuted);
        const ImVec4 rtBg(rtFg.x * 0.22f, rtFg.y * 0.22f, rtFg.z * 0.22f, 0.92f);
        drawPillBadge(rtText, rtBg, rtFg, ImVec2(7.0f, 3.0f));

        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetCursorPosY(rowCenterOffset);
        const ImVec4 aiCol = assistant_.hasActiveKey()
            ? (assistant_.provider == AssistantProviderKind::NvidiaNim ? kColorGreen : (assistant_.provider == AssistantProviderKind::HuggingFace ? kColorTeal : kAccentAmber))
            : kColorPurple;
        ImGui::PushStyleColor(ImGuiCol_Button, showAssistant_ ? ImVec4(aiCol.x * 0.30f, aiCol.y * 0.30f, aiCol.z * 0.30f, 0.95f) : kBgElevated);
        ImGui::PushStyleColor(ImGuiCol_Text, showAssistant_ ? aiCol : kTextMuted);
        if (ImGui::Button("AI", ImVec2(32.0f, btnH))) {
            showAssistant_ = !showAssistant_;
            if (showAssistant_) ImGui::SetWindowFocus("AI Assistant");
        }
        ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toggle Built-in AI Assistant (NVIDIA NIM / Hugging Face / Offline)");

        // Right-aligned Render Scale + FPS/ms telemetry pills
        char scaleBuf[32];
        std::snprintf(scaleBuf, sizeof(scaleBuf), "%d%%", static_cast<int>(std::round(settings.renderScale * 100.0f)));
        char fpsBuf[48];
        std::snprintf(fpsBuf, sizeof(fpsBuf), "%.0f FPS  %.1f ms", stats.fps, stats.frameTimeMs);

        const float scaleW = ImGui::CalcTextSize(scaleBuf).x + 14.0f;
        const float fpsW = ImGui::CalcTextSize(fpsBuf).x + 16.0f;
        const float rightTotalW = scaleW + fpsW + 10.0f;
        const float cursorAfterSun = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
        const float rightTargetX = ImGui::GetWindowWidth() - rightTotalW - 12.0f;

        if (rightTargetX > cursorAfterSun + 12.0f) {
            ImGui::SameLine(rightTargetX);
            ImGui::SetCursorPosY(rowCenterOffset + 2.0f);
            drawPillBadge(scaleBuf, ImVec4(0.22f, 0.24f, 0.29f, 1.0f), kTextMuted, ImVec2(7.0f, 3.0f));
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::SetCursorPosY(rowCenterOffset + 2.0f);

            const ImVec4 fpsColor = stats.fps >= 58.0f ? kColorGreen : (stats.fps >= 30.0f ? kAccentAmber : kColorRed);
            const ImVec4 fpsBg(fpsColor.x * 0.20f, fpsColor.y * 0.20f, fpsColor.z * 0.20f, 0.92f);
            drawPillBadge(fpsBuf, fpsBg, fpsColor, ImVec2(8.0f, 3.0f));
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

// -----------------------------------------------------------------------------
// Status Bar (below toolbar: status message + mode / undo / debugger state)
// -----------------------------------------------------------------------------
void EditorUI::drawStatusBar(const EditorState& editor, const FrameStats& /*stats*/) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.086f, 0.092f, 0.108f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 3.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 0.0f));
    if (ImGui::BeginChild("##HeliosStatusBar", ImVec2(0.0f, 24.0f), kChildBorder,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        const auto& dbg = editor.scriptDebugger;
        const char* modeText = "EDIT";
        ImVec4 modeCol = kTextMuted;
        if (dbg.paused) {
            modeText = "DEBUG PAUSED";
            modeCol = kAccentAmber;
        } else if (editor.isPlaying && editor.isPaused) {
            modeText = "PLAY PAUSED";
            modeCol = kAccentAmber;
        } else if (editor.isPlaying) {
            modeText = "PLAYING";
            modeCol = kColorGreen;
        }

        std::string counts = "Undo " + std::to_string(editor.undoCount) + "  |  Redo " + std::to_string(editor.redoCount);
        if (dbg.active && editor.isPlaying) {
            counts += "  |  BP hits " + std::to_string(dbg.breakpointHits);
            if (dbg.paused && !dbg.pausedScript.empty()) {
                counts += "  |  " + fs::path(dbg.pausedScript).filename().string() + ":" + std::to_string(dbg.pausedLine);
            }
        }

        const float modeW = ImGui::CalcTextSize(modeText).x + 14.0f;
        const float countsW = ImGui::CalcTextSize(counts.c_str()).x;
        const float rightW = modeW + 10.0f + countsW;
        const float rightX = std::max(10.0f, ImGui::GetWindowWidth() - rightW - 12.0f);

        const ImVec2 leftPos = ImGui::GetCursorScreenPos();
        ImGui::PushClipRect(leftPos, ImVec2(leftPos.x + std::max(0.0f, rightX - leftPos.x - 10.0f), leftPos.y + 20.0f), true);
        if (!editor.statusMessage.empty()) {
            ImGui::TextColored(kTextPrimary, "%s", editor.statusMessage.c_str());
        } else {
            ImGui::TextColored(kTextMuted, "Ready");
        }
        ImGui::PopClipRect();

        ImGui::SameLine(rightX);
        ImGui::SetCursorPosY(3.0f);
        const ImVec4 modeBg(modeCol.x * 0.20f, modeCol.y * 0.20f, modeCol.z * 0.20f, 0.95f);
        drawPillBadge(modeText, modeBg, modeCol, ImVec2(7.0f, 2.0f));
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::SetCursorPosY(3.5f);
        ImGui::TextColored(kTextMuted, "%s", counts.c_str());
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

// -----------------------------------------------------------------------------
// 3D Viewport + ImGuizmo + Drag-Drop + Overlay Badges
// -----------------------------------------------------------------------------
void EditorUI::drawViewport(
    Registry& registry,
    AssetLibrary& assets,
    RenderSettings& settings,
    EditorState& editor,
    const FrameStats& stats) {

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("Viewport", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 imgSize(std::max(1.0f, avail.x), std::max(1.0f, avail.y));
    const ImVec2 imgMin = ImGui::GetCursorScreenPos();
    const ImVec2 imgMax(imgMin.x + imgSize.x, imgMin.y + imgSize.y);

    editor.viewportSize = glm::vec2(imgSize.x, imgSize.y);
    editor.viewportScreenPos = glm::vec2(imgMin.x, imgMin.y);
    editor.viewportFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

    if (editor.viewportTextureId != 0 && avail.x >= 2.0f && avail.y >= 2.0f) {
        ImGui::Image(toImTextureID(editor.viewportTextureId), imgSize, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f));
    } else {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(imgMin, imgMax, toU32(kBgDeepest));
        const char* msg = "Initializing Vulkan 1.3 Viewport...";
        const ImVec2 ts = ImGui::CalcTextSize(msg);
        dl->AddText(ImVec2(imgMin.x + (imgSize.x - ts.x) * 0.5f, imgMin.y + (imgSize.y - ts.y) * 0.5f), toU32(kTextMuted), msg);
        ImGui::Dummy(imgSize);
    }

    editor.viewportHovered = ImGui::IsItemHovered();

    // Drag & Drop onto 3D Viewport (internal Content Browser payloads)
    dropOverlayActive_ = false;
    if (ImGui::BeginDragDropTarget()) {
        dropOverlayActive_ = true;
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("HELIOS_ASSET_PATH")) {
            const char* rawPath = static_cast<const char*>(payload->Data);
            if (rawPath && rawPath[0] != '\0') {
                const std::string pathStr(rawPath);
                const std::string ext = toLowerCopy(fs::path(pathStr).extension().string());
                if (ext == ".json") {
                    editor.pendingScenePath = pathStr;
                    editor.requestLoadScene = true;
                    HELIOS_INFO("Editor", "Loading dropped scene: {}", pathStr);
                } else if (ext == ".gltf" || ext == ".glb") {
                    editor.droppedFiles.push_back(pathStr);
                    HELIOS_INFO("Editor", "Importing dropped glTF: {}", pathStr);
                } else if (ext == ".luau") {
                    if (editor.selectedEntity != kInvalidEntity && registry.isAlive(editor.selectedEntity)) {
                        if (!registry.has<ScriptComponent>(editor.selectedEntity)) {
                            registry.add<ScriptComponent>(editor.selectedEntity);
                        }
                        auto& sc = registry.get<ScriptComponent>(editor.selectedEntity);
                        sc.scriptPath = pathStr;
                        sc.enabled = true;
                        sc.errorState = false;
                        sc.lastError.clear();
                        editor.requestReloadScripts = true;
                        HELIOS_INFO("Editor", "Attached script '{}' to '{}'", pathStr, registry.getName(editor.selectedEntity));
                    } else {
                        editor.droppedFiles.push_back(pathStr);
                    }
                } else {
                    editor.droppedFiles.push_back(pathStr);
                }
                dropFlashTimer_ = 0.35f;
            }
        }
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("HELIOS_PROC_MESH")) {
            const char* meshName = static_cast<const char*>(payload->Data);
            if (meshName && meshName[0] != '\0') {
                const int32_t mIdx = assets.findMeshIndex(meshName);
                if (mIdx >= 0) {
                    const EntityId id = registry.createEntity(meshName);
                    auto& tr = registry.add<TransformComponent>(id);
                    const glm::vec3 fwd(
                        -std::sin(editor.editorCamYaw) * std::cos(editor.editorCamPitch),
                        std::sin(editor.editorCamPitch),
                        -std::cos(editor.editorCamYaw) * std::cos(editor.editorCamPitch));
                    tr.position = editor.editorCamPos + fwd * 6.0f;
                    tr.dirty = true;
                    auto& mr = registry.add<MeshRendererComponent>(id);
                    mr.meshHandle = static_cast<MeshHandle>(mIdx + 1);
                    mr.meshName = meshName;
                    const std::string defaultMat = assets.meshes[mIdx].materialName;
                    if (!defaultMat.empty()) {
                        const int32_t matIdx = assets.findMaterialIndex(defaultMat);
                        if (matIdx >= 0) {
                            mr.materialHandle = static_cast<MaterialHandle>(matIdx + 1);
                            mr.materialName = defaultMat;
                        }
                    } else if (!assets.materials.empty()) {
                        mr.materialHandle = 1;
                        mr.materialName = assets.materials[0].name;
                    }
                    registry.updateHierarchy();
                    editor.selectedEntity = id;
                    HELIOS_INFO("Editor", "Spawned procedural mesh '{}'", meshName);
                }
                dropFlashTimer_ = 0.35f;
            }
        }
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("HELIOS_PROC_MAT")) {
            const char* matName = static_cast<const char*>(payload->Data);
            if (matName && matName[0] != '\0' && editor.selectedEntity != kInvalidEntity && registry.isAlive(editor.selectedEntity)) {
                if (auto* mr = registry.tryGet<MeshRendererComponent>(editor.selectedEntity)) {
                    const int32_t matIdx = assets.findMaterialIndex(matName);
                    if (matIdx >= 0) {
                        mr->materialHandle = static_cast<MaterialHandle>(matIdx + 1);
                        mr->materialName = matName;
                        HELIOS_INFO("Editor", "Applied material '{}' to '{}'", matName, registry.getName(editor.selectedEntity));
                    }
                }
                dropFlashTimer_ = 0.35f;
            }
        }
        ImGui::EndDragDropTarget();
    }

    // ImGuizmo transform manipulator (strictly guarded!)
    const bool canDrawGizmo =
        !editor.isPlaying &&
        editor.gizmoMode != 0 &&
        editor.viewportTextureId != 0 &&
        imgSize.x >= 16.0f &&
        imgSize.y >= 16.0f &&
        editor.selectedEntity != kInvalidEntity &&
        registry.isAlive(editor.selectedEntity) &&
        registry.has<TransformComponent>(editor.selectedEntity);

    if (canDrawGizmo) {
        gizmoActiveThisFrame_ = true;
        ImGuizmo::SetOrthographic(false);
        ImGuizmo::SetDrawlist(ImGui::GetWindowDrawList());
        ImGuizmo::SetRect(imgMin.x, imgMin.y, imgSize.x, imgSize.y);

        // ImGuizmo expects positive Y-up clip projection; unflip if renderer uses Vulkan negative proj[1][1]
        glm::mat4 gizmoProj = editor.activeProj;
        if (gizmoProj[1][1] < 0.0f) {
            gizmoProj[1][1] = -gizmoProj[1][1];
        }

        ImGuizmo::OPERATION op = ImGuizmo::TRANSLATE;
        if (editor.gizmoMode == 2) op = ImGuizmo::ROTATE;
        else if (editor.gizmoMode == 3) op = ImGuizmo::SCALE;

        const ImGuizmo::MODE mode = (op == ImGuizmo::SCALE)
            ? ImGuizmo::LOCAL
            : (editor.gizmoWorld ? ImGuizmo::WORLD : ImGuizmo::LOCAL);

        float snapVals[3] = {editor.snapValue, editor.snapValue, editor.snapValue};
        if (op == ImGuizmo::ROTATE) {
            const float degSnap =
                editor.snapValue <= 0.1f ? 1.0f :
                editor.snapValue <= 0.25f ? 5.0f :
                editor.snapValue <= 0.5f ? 15.0f :
                editor.snapValue <= 1.0f ? 30.0f : 45.0f;
            snapVals[0] = snapVals[1] = snapVals[2] = degSnap;
        }

        auto& tr = registry.get<TransformComponent>(editor.selectedEntity);
        if (tr.dirty) {
            registry.updateHierarchy();
        }
        glm::mat4 worldMat = tr.world;

        const bool manipulated = ImGuizmo::Manipulate(
            glm::value_ptr(editor.activeView),
            glm::value_ptr(gizmoProj),
            op,
            mode,
            glm::value_ptr(worldMat),
            nullptr,
            editor.snapEnabled ? snapVals : nullptr);

        const bool usingNow = ImGuizmo::IsUsing();
        if (usingNow && !gizmoWasUsing_) {
            editor.pendingUndoLabel = (op == ImGuizmo::TRANSLATE) ? "Move Entity" : (op == ImGuizmo::ROTATE ? "Rotate Entity" : "Scale Entity");
            editor.requestBeginUndoEdit = true;
        }
        if (!usingNow && gizmoWasUsing_) {
            editor.requestCommitUndoEdit = true;
        }
        gizmoWasUsing_ = usingNow;

        if (manipulated && usingNow) {
            glm::mat4 localMat = worldMat;
            const EntityId parent = registry.getParent(editor.selectedEntity);
            if (parent != kInvalidEntity && registry.isAlive(parent)) {
                if (const auto* parentTr = registry.tryGet<TransformComponent>(parent)) {
                    const float det = glm::determinant(parentTr->world);
                    if (std::fabs(det) > 1e-6f) {
                        localMat = glm::inverse(parentTr->world) * worldMat;
                    }
                }
            }

            glm::vec3 newScale(1.0f), newPos(0.0f), skew(0.0f);
            glm::vec4 persp(0.0f);
            glm::quat newRot(1.0f, 0.0f, 0.0f, 0.0f);
            if (glm::decompose(localMat, newScale, newRot, newPos, skew, persp)) {
                const bool validPos = std::isfinite(newPos.x) && std::isfinite(newPos.y) && std::isfinite(newPos.z);
                const bool validScale = std::isfinite(newScale.x) && std::isfinite(newScale.y) && std::isfinite(newScale.z);
                const float rotLen = glm::length(newRot);
                if (validPos && validScale && std::isfinite(rotLen) && rotLen > 1e-5f) {
                    tr.position = newPos;
                    tr.rotation = newRot / rotLen;
                    tr.scale = glm::vec3(
                        std::fabs(newScale.x) < 0.001f ? 0.001f : newScale.x,
                        std::fabs(newScale.y) < 0.001f ? 0.001f : newScale.y,
                        std::fabs(newScale.z) < 0.001f ? 0.001f : newScale.z);
                    tr.dirty = true;
                    registry.updateHierarchy();
                    cachedRotEntity_ = kInvalidEntity; // force inspector euler sync
                }
            }
        }
    } else if (gizmoWasUsing_) {
        // Close dangling undo edit bracket if gizmo became unavailable mid-drag (e.g., Delete, F5, resize)
        gizmoWasUsing_ = false;
        editor.requestCommitUndoEdit = true;
    }

    // Left-click entity picking inside viewport (never fight gizmo or RMB fly camera)
    const bool overGizmo = gizmoActiveThisFrame_ && (ImGuizmo::IsOver() || ImGuizmo::IsUsing());
    if (!editor.isPlaying &&
        editor.viewportHovered &&
        !overGizmo &&
        !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
        !ImGui::GetIO().KeyAlt &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const ImVec2 mouse = ImGui::GetMousePos();
        editor.viewportPickRequested = true;
        editor.viewportPickCoords = glm::vec2(mouse.x - imgMin.x, mouse.y - imgMin.y);
    }

    // Subtle viewport corner overlays (non-interactive drawlist)
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pad = 10.0f;

    // Top-left badge: Camera & Resolution
    {
        char badge[128];
        if (stats.renderWidth > 0 && stats.outputWidth > 0 && (stats.renderWidth != stats.outputWidth || stats.renderHeight != stats.outputHeight)) {
            std::snprintf(badge, sizeof(badge), "%s  |  %ux%u -> %ux%u%s",
                editor.isPlaying ? "Player Camera" : "Perspective",
                stats.renderWidth, stats.renderHeight,
                stats.outputWidth, stats.outputHeight,
                settings.wireframe ? "  |  WIRE" : "");
        } else {
            std::snprintf(badge, sizeof(badge), "%s  |  %dx%d%s",
                editor.isPlaying ? "Player Camera" : "Perspective",
                static_cast<int>(imgSize.x), static_cast<int>(imgSize.y),
                settings.wireframe ? "  |  WIRE" : "");
        }
        const ImVec2 ts = ImGui::CalcTextSize(badge);
        const ImVec2 bMin(imgMin.x + pad, imgMin.y + pad);
        const ImVec2 bMax(bMin.x + ts.x + 14.0f, bMin.y + ts.y + 7.0f);
        dl->AddRectFilled(bMin, bMax, toU32(kBgDeepest, 0.72f), 5.0f);
        dl->AddRect(bMin, bMax, toU32(kBorderSubtle, 0.55f), 5.0f);
        dl->AddText(ImVec2(bMin.x + 7.0f, bMin.y + 3.5f), toU32(kTextPrimary, 0.92f), badge);
        if (editor.voxelWorldActive && !editor.isPlaying) {
            char voxBadge[128];
            const char* biome = editor.voxelBiomeName.empty() ? "Unknown" : editor.voxelBiomeName.c_str();
            std::snprintf(voxBadge, sizeof(voxBadge), "VOXEL  |  %s  |  %u chunks  |  -%.0f%% greedy",
                biome, editor.voxelLoadedChunks, editor.voxelGreedyReductionPct);
            const ImVec2 vts = ImGui::CalcTextSize(voxBadge);
            const ImVec2 vMin(bMin.x, bMax.y + 6.0f);
            const ImVec2 vMax(vMin.x + vts.x + 14.0f, vMin.y + vts.y + 7.0f);
            dl->AddRectFilled(vMin, vMax, toU32(ImVec4(0.06f, 0.12f, 0.08f, 0.78f)), 5.0f);
            dl->AddRect(vMin, vMax, toU32(kColorGreen, 0.65f), 5.0f);
            dl->AddText(ImVec2(vMin.x + 7.0f, vMin.y + 3.5f), toU32(kColorGreen, 0.96f), voxBadge);
        }
    }

    // Top-right badge: Telemetry micro-pill
    {
        char badge[96];
        std::snprintf(badge, sizeof(badge), "%.0f FPS  |  GPU %.1f ms  |  %u draws", stats.fps, stats.gpuTimeMs, stats.drawCalls);
        const ImVec2 ts = ImGui::CalcTextSize(badge);
        const ImVec2 bMax(imgMax.x - pad, imgMin.y + pad + ts.y + 7.0f);
        const ImVec2 bMin(bMax.x - ts.x - 14.0f, imgMin.y + pad);
        dl->AddRectFilled(bMin, bMax, toU32(kBgDeepest, 0.72f), 5.0f);
        dl->AddRect(bMin, bMax, toU32(kBorderSubtle, 0.55f), 5.0f);
        dl->AddText(ImVec2(bMin.x + 7.0f, bMin.y + 3.5f), toU32(stats.fps >= 58.0f ? kColorGreen : (stats.fps >= 30.0f ? kAccentAmber : kColorRed), 0.95f), badge);
    }

    // Bottom-left badge: Mode / Play / Debugger instructions
    {
        const auto& dbg = editor.scriptDebugger;
        char debugHint[320];
        const char* hint = nullptr;
        bool highlight = editor.isPlaying;
        if (dbg.paused) {
            if (!dbg.pausedScript.empty()) {
                std::snprintf(debugHint, sizeof(debugHint),
                    "DEBUG PAUSED  %s:%d  |  F6 Continue  F7 Step Into  F8 Step Over  Shift+F8 Step Out  F9 Breakpoint",
                    dbg.pausedScript.c_str(), dbg.pausedLine);
            } else {
                std::snprintf(debugHint, sizeof(debugHint),
                    "DEBUG PAUSED  |  F6 Continue  F7 Step Into  F8 Step Over  Shift+F8 Step Out  F9 Breakpoint");
            }
            hint = debugHint;
            highlight = true;
        } else if (editor.isPlaying) {
            hint = editor.isPaused
                ? "PAUSED - Click Resume or F5 to Stop"
                : (editor.voxelWorldActive
                    ? "PLAYING VOXEL - LMB break | RMB place | 1-9 block | G sphere | Esc cursor"
                    : "PLAYING - Esc to release cursor, LMB launch sphere");
        } else {
            hint = "RMB+WASD Fly  |  Q/W/E/R Gizmo  |  F Focus  |  F5 Play";
        }
        const ImVec2 ts = ImGui::CalcTextSize(hint);
        const ImVec2 bMin(imgMin.x + pad, imgMax.y - pad - ts.y - 7.0f);
        const ImVec2 bMax(bMin.x + ts.x + 14.0f, imgMax.y - pad);
        const ImVec4 bgCol = highlight ? ImVec4(0.14f, 0.11f, 0.05f, 0.84f) : kBgDeepest;
        const ImVec4 borderCol = highlight ? kAccentAmber : kBorderSubtle;
        const ImVec4 textCol = highlight ? kAccentAmberHi : kTextMuted;
        dl->AddRectFilled(bMin, bMax, toU32(bgCol, highlight ? 0.86f : 0.68f), 5.0f);
        dl->AddRect(bMin, bMax, toU32(borderCol, highlight ? 0.85f : 0.50f), 5.0f);
        dl->AddText(ImVec2(bMin.x + 7.0f, bMin.y + 3.5f), toU32(textCol, 0.95f), hint);
    }

    // Subtle crosshair & Luau HUD overlay in Play mode
    if (editor.isPlaying) {
        drawHudItemsOverlay(dl, imgMin, imgSize, editor.hudItems);
        if (editor.cursorLocked && !editor.isPaused) {
            const ImVec2 c(imgMin.x + imgSize.x * 0.5f, imgMin.y + imgSize.y * 0.5f);
            dl->AddCircleFilled(c, 2.2f, toU32(kTextPrimary, 0.85f), 12);
            dl->AddCircle(c, 6.0f, toU32(kAccentAmber, 0.65f), 16, 1.2f);
        }
    }

    // Drag-and-drop highlight overlay
    if (dropOverlayActive_ || dropFlashTimer_ > 0.0f) {
        const float a = dropOverlayActive_ ? 0.92f : std::clamp(dropFlashTimer_ / 0.35f, 0.0f, 1.0f);
        dl->AddRectFilled(imgMin, imgMax, toU32(kAccentAmber, 0.10f * a));
        dl->AddRect(ImVec2(imgMin.x + 3.0f, imgMin.y + 3.0f), ImVec2(imgMax.x - 3.0f, imgMax.y - 3.0f), toU32(kAccentAmber, a), 6.0f, 0, 2.5f);
        if (dropOverlayActive_) {
            const char* dropMsg = "Drop .gltf / .glb / .json / .luau / Asset";
            const ImVec2 ts = ImGui::CalcTextSize(dropMsg);
            const ImVec2 p(imgMin.x + (imgSize.x - ts.x) * 0.5f, imgMin.y + (imgSize.y - ts.y) * 0.5f);
            dl->AddRectFilled(ImVec2(p.x - 14.0f, p.y - 8.0f), ImVec2(p.x + ts.x + 14.0f, p.y + ts.y + 8.0f), toU32(kBgDeepest, 0.90f), 6.0f);
            dl->AddRect(ImVec2(p.x - 14.0f, p.y - 8.0f), ImVec2(p.x + ts.x + 14.0f, p.y + ts.y + 8.0f), toU32(kAccentAmber, 0.95f), 6.0f);
            dl->AddText(p, toU32(kAccentAmberHi), dropMsg);
        }
    }

    ImGui::End();
    ImGui::PopStyleVar();
}

void EditorUI::drawFullscreenPlayOverlay(EditorState& editor, const FrameStats& stats) {
    const ImGuiViewport* mainVp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(mainVp->Pos);
    ImGui::SetNextWindowSize(mainVp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBringToFrontOnFocus;

    ImGui::Begin("##HeliosFullscreenViewport", nullptr, flags);
    const ImVec2 size(std::max(1.0f, mainVp->Size.x), std::max(1.0f, mainVp->Size.y));
    editor.viewportSize = glm::vec2(size.x, size.y);
    editor.viewportScreenPos = glm::vec2(mainVp->Pos.x, mainVp->Pos.y);
    editor.viewportHovered = true;
    editor.viewportFocused = true;

    if (editor.viewportTextureId != 0 && size.x >= 2.0f && size.y >= 2.0f) {
        ImGui::Image(toImTextureID(editor.viewportTextureId), size, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f));
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 minP = mainVp->Pos;
    const ImVec2 maxP(mainVp->Pos.x + size.x, mainVp->Pos.y + size.y);

    if (editor.isPlaying) {
        drawHudItemsOverlay(dl, minP, size, editor.hudItems);
        // Crosshair
        const ImVec2 c(minP.x + size.x * 0.5f, minP.y + size.y * 0.5f);
        dl->AddCircleFilled(c, 2.2f, toU32(kTextPrimary, 0.85f), 12);
        dl->AddCircle(c, 6.5f, toU32(kAccentAmber, 0.70f), 16, 1.3f);

        // Minimal bottom-left control pill
        const char* playMsg = "HELIOS PLAY  |  WASD Move  |  Shift Sprint  |  Space Jump  |  LMB Launch Sphere  |  Esc Cursor";
        const ImVec2 ts = ImGui::CalcTextSize(playMsg);
        const ImVec2 bMin(minP.x + 16.0f, maxP.y - 16.0f - ts.y - 10.0f);
        const ImVec2 bMax(bMin.x + ts.x + 18.0f, maxP.y - 16.0f);
        dl->AddRectFilled(bMin, bMax, toU32(kBgDeepest, 0.72f), 6.0f);
        dl->AddRect(bMin, bMax, toU32(kAccentAmber, 0.65f), 6.0f);
        dl->AddText(ImVec2(bMin.x + 9.0f, bMin.y + 5.0f), toU32(kTextPrimary, 0.95f), playMsg);

        // Top-right FPS pill
        char fpsBuf[64];
        std::snprintf(fpsBuf, sizeof(fpsBuf), "%.0f FPS  |  %.1f ms", stats.fps, stats.frameTimeMs);
        const ImVec2 fts = ImGui::CalcTextSize(fpsBuf);
        const ImVec2 fMax(maxP.x - 16.0f, minP.y + 16.0f + fts.y + 8.0f);
        const ImVec2 fMin(fMax.x - fts.x - 16.0f, minP.y + 16.0f);
        dl->AddRectFilled(fMin, fMax, toU32(kBgDeepest, 0.72f), 6.0f);
        dl->AddRect(fMin, fMax, toU32(kBorderSubtle, 0.65f), 6.0f);
        dl->AddText(ImVec2(fMin.x + 8.0f, fMin.y + 4.0f), toU32(kColorGreen, 0.95f), fpsBuf);
    }

    ImGui::End();
    ImGui::PopStyleVar(2);
}

// -----------------------------------------------------------------------------
// Scene Outliner (Left)
// -----------------------------------------------------------------------------
void EditorUI::drawSceneOutliner(Registry& registry, AssetLibrary& assets, EditorState& editor) {
    ImGui::Begin("Scene Outliner");

    // Top row: + Add Entity dropdown & entity count
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.898f, 0.663f, 0.231f, 0.20f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.898f, 0.663f, 0.231f, 0.34f));
    ImGui::PushStyleColor(ImGuiCol_Text, kAccentAmberHi);
    if (ImGui::Button("+ Add")) {
        ImGui::OpenPopup("##AddEntityMenu");
    }
    ImGui::PopStyleColor(3);

    if (ImGui::BeginPopup("##AddEntityMenu")) {
        if (ImGui::MenuItem("Empty Entity")) spawnPresetEntity("empty", registry, assets, editor);
        ImGui::Separator();
        if (ImGui::MenuItem("Cube / Block")) spawnPresetEntity("block", registry, assets, editor);
        if (ImGui::MenuItem("Sphere")) spawnPresetEntity("sphere", registry, assets, editor);
        if (ImGui::MenuItem("Fluted Column")) spawnPresetEntity("column", registry, assets, editor);
        if (ImGui::MenuItem("Brazier")) spawnPresetEntity("brazier", registry, assets, editor);
        ImGui::Separator();
        if (ImGui::MenuItem("Point Light")) spawnPresetEntity("point_light", registry, assets, editor);
        if (ImGui::MenuItem("Spot Light")) spawnPresetEntity("spot_light", registry, assets, editor);
        if (ImGui::MenuItem("Directional Light")) spawnPresetEntity("dir_light", registry, assets, editor);
        ImGui::EndPopup();
    }

    ImGui::SameLine();
    if (editor.selectedEntity != kInvalidEntity && registry.isAlive(editor.selectedEntity)) {
        if (ImGui::Button("Dup")) {
            editor.requestDuplicateSelected = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Duplicate Selected (Ctrl+D)");
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, kColorRed);
        if (ImGui::Button("Del")) {
            editor.requestDeleteSelected = true;
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Delete Selected (Delete)");
        ImGui::SameLine();
    }

    char countBuf[32];
    std::snprintf(countBuf, sizeof(countBuf), "%zu", registry.entityCount());
    const float cw = ImGui::CalcTextSize(countBuf).x + 12.0f;
    if (ImGui::GetContentRegionAvail().x > cw + 4.0f) {
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - cw - 12.0f);
        drawPillBadge(countBuf, kBgElevated, kTextMuted, ImVec2(6.0f, 2.0f));
    }

    // Search filter
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - (outlinerSearch_[0] != '\0' ? 26.0f : 0.0f));
    ImGui::InputTextWithHint("##OutlinerSearch", "Search entities...", outlinerSearch_.data(), outlinerSearch_.size());
    if (outlinerSearch_[0] != '\0') {
        ImGui::SameLine();
        if (ImGui::Button("x##ClearOutlinerSearch", ImVec2(20.0f, 0.0f))) {
            outlinerSearch_[0] = '\0';
        }
    }

    ImGui::Separator();

    // Entity hierarchy list
    if (ImGui::BeginChild("##OutlinerTree", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
        const auto& allEntities = registry.entities();
        EntityId maxId = 0;
        for (EntityId e : allEntities) {
            if (e > maxId) maxId = e;
        }
        std::vector<uint8_t> visited(static_cast<size_t>(maxId) + 1, 0);

        const bool filtering = outlinerSearch_[0] != '\0';
        if (filtering) {
            const std::string needle(outlinerSearch_.data());
            for (EntityId e : allEntities) {
                if (!registry.isAlive(e)) continue;
                const std::string name = registry.getName(e);
                const auto* tag = registry.tryGet<TagComponent>(e);
                if (containsCaseInsensitive(name, needle) || (tag && containsCaseInsensitive(tag->tag, needle))) {
                    drawOutlinerNode(e, registry, editor, 0, visited);
                }
            }
        } else {
            for (EntityId e : allEntities) {
                if (!registry.isAlive(e)) continue;
                const EntityId parent = registry.getParent(e);
                if (parent == kInvalidEntity || !registry.isAlive(parent)) {
                    drawOutlinerNode(e, registry, editor, 0, visited);
                }
            }
        }

        // Drop target on blank area to unparent
        const ImVec2 rem = ImGui::GetContentRegionAvail();
        ImGui::Dummy(ImVec2(std::max(1.0f, rem.x), std::max(28.0f, rem.y)));
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("HELIOS_ENTITY_ID")) {
                const EntityId dragged = *static_cast<const EntityId*>(payload->Data);
                if (registry.isAlive(dragged)) {
                    registry.setParent(dragged, kInvalidEntity);
                    registry.updateHierarchy();
                }
            }
            ImGui::EndDragDropTarget();
        }
    }
    ImGui::EndChild();

    ImGui::End();
}

void EditorUI::drawOutlinerNode(EntityId entity, Registry& registry, EditorState& editor, int depth, std::vector<uint8_t>& visited) {
    if (depth > 32 || !registry.isAlive(entity)) return;
    if (entity < visited.size()) {
        if (visited[entity]) return;
        visited[entity] = 1;
    }

    const bool filtering = outlinerSearch_[0] != '\0';
    const auto& children = registry.getChildren(entity);
    const bool hasChildren = !filtering && !children.empty();
    const bool inMulti = std::find(editor.selectedEntities.begin(), editor.selectedEntities.end(), entity) != editor.selectedEntities.end();
    const bool selected = (editor.selectedEntity == entity) || inMulti;

    ImGui::PushID(static_cast<int>(entity));

    ImGuiTreeNodeFlags flags =
        ImGuiTreeNodeFlags_OpenOnArrow |
        ImGuiTreeNodeFlags_SpanAvailWidth |
        ImGuiTreeNodeFlags_AllowOverlap |
        ImGuiTreeNodeFlags_FramePadding;
    if (selected) flags |= ImGuiTreeNodeFlags_Selected;
    if (!hasChildren) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;

    // Eye toggle aligned to the right edge before label rendering
    const std::string name = registry.getName(entity);
    const ImVec4 typeColor = getEntityAccentColor(registry, entity);
    const char* glyph = getEntityKindGlyph(registry, entity);
    const bool hasMesh = registry.has<MeshRendererComponent>(entity);

    const float rowStartX = ImGui::GetCursorPosX();
    const float rowStartScreenX = ImGui::GetCursorScreenPos().x;
    const float availW = ImGui::GetContentRegionAvail().x;
    const float eyeOffsetX = rowStartX + availW - 22.0f;
    const float labelRightScreenX = rowStartScreenX + availW - (hasMesh ? 26.0f : 6.0f);

    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.898f, 0.663f, 0.231f, 0.24f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.898f, 0.663f, 0.231f, 0.14f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 3.0f));

    // Render empty TreeNodeEx label so highlight spans full width, then draw clipped icon + name
    char nodeId[64];
    std::snprintf(nodeId, sizeof(nodeId), "##Ent%u", entity);
    const bool opened = ImGui::TreeNodeEx(nodeId, flags);

    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);

    const ImVec2 itemMin = ImGui::GetItemRectMin();
    const ImVec2 itemMax = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float glyphX = rowStartScreenX + ImGui::GetTreeNodeToLabelSpacing() + 8.0f;
    const float midY = (itemMin.y + itemMax.y) * 0.5f;
    const float textStartX = glyphX + 10.0f;
    const float maxTextW = std::max(0.0f, labelRightScreenX - textStartX);

    std::string displayName = name;
    bool truncated = false;
    if (ImGui::CalcTextSize(displayName.c_str()).x > maxTextW) {
        truncated = true;
        const float ellipsisW = ImGui::CalcTextSize("...").x;
        const float targetW = std::max(0.0f, maxTextW - ellipsisW);
        while (!displayName.empty() && ImGui::CalcTextSize(displayName.c_str()).x > targetW) {
            displayName.pop_back();
        }
        displayName += "...";
    }

    dl->PushClipRect(ImVec2(std::min(glyphX - 8.0f, labelRightScreenX), itemMin.y), ImVec2(labelRightScreenX, itemMax.y), true);
    dl->AddCircleFilled(ImVec2(glyphX, midY), 5.5f, toU32(typeColor, 0.24f), 12);
    const ImVec2 gs = ImGui::CalcTextSize(glyph);
    dl->AddText(ImVec2(glyphX - gs.x * 0.5f, midY - gs.y * 0.5f), toU32(typeColor), glyph);
    if (maxTextW > 4.0f) {
        const ImVec2 ns = ImGui::CalcTextSize(displayName.c_str());
        dl->AddText(ImVec2(textStartX, midY - ns.y * 0.5f), toU32(selected ? kTextPrimary : ImVec4(0.84f, 0.86f, 0.90f, 1.0f)), displayName.c_str());
    }
    dl->PopClipRect();

    if (truncated && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", name.c_str());
    }

    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
        if (ImGui::GetIO().KeyCtrl) {
            auto it = std::find(editor.selectedEntities.begin(), editor.selectedEntities.end(), entity);
            if (it != editor.selectedEntities.end()) editor.selectedEntities.erase(it);
            else editor.selectedEntities.push_back(entity);
        } else {
            editor.selectedEntities.clear();
            editor.selectedEntities.push_back(entity);
        }
        editor.selectedEntity = entity;
    }

    // Drag-drop reparenting
    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
        ImGui::SetDragDropPayload("HELIOS_ENTITY_ID", &entity, sizeof(EntityId));
        ImGui::Text("Reparent '%s'", name.c_str());
        ImGui::EndDragDropSource();
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("HELIOS_ENTITY_ID")) {
            const EntityId dragged = *static_cast<const EntityId*>(payload->Data);
            if (dragged != entity && registry.isAlive(dragged)) {
                registry.setParent(dragged, entity);
                registry.updateHierarchy();
            }
        }
        ImGui::EndDragDropTarget();
    }

    // Context menu
    if (ImGui::BeginPopupContextItem("##EntityCtx")) {
        editor.selectedEntity = entity;
        if (ImGui::MenuItem("Focus Camera", "F")) {
            focusCameraOnEntity(entity, registry, editor);
        }
        if (ImGui::MenuItem("Rename...")) {
            renameTarget_ = entity;
            copyToBuffer(renameBuf_.data(), renameBuf_.size(), name);
            renameModal_ = true;
        }
        if (ImGui::MenuItem("Create Child Empty")) {
            const EntityId child = registry.createEntity("Child");
            registry.add<TransformComponent>(child);
            registry.setParent(child, entity);
            registry.updateHierarchy();
            editor.selectedEntity = child;
        }
        if (ImGui::MenuItem("Duplicate", "Ctrl+D")) {
            editor.requestDuplicateSelected = true;
        }
        if (ImGui::MenuItem("Save as Prefab...")) {
            prefabTarget_ = entity;
            copyToBuffer(prefabPathBuf_.data(), prefabPathBuf_.size(),
                "assets/prefabs/" + sanitizeFilename(name) + ".prefab.json");
            savePrefabModal_ = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Delete", "Delete")) {
            editor.requestDeleteSelected = true;
        }
        ImGui::EndPopup();
    }

    // Visibility eye toggle on right edge for MeshRenderer entities
    if (auto* mr = registry.tryGet<MeshRendererComponent>(entity)) {
        const ImVec2 savedCursor = ImGui::GetCursorPos();
        ImGui::SameLine();
        if (eyeOffsetX > rowStartX + 48.0f) {
            ImGui::SetCursorPosX(eyeOffsetX);
        }
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f);
        if (drawEyeToggle("##Eye", mr->visible)) {
            mr->visible = !mr->visible;
        }
        ImGui::SetCursorPos(savedCursor);
    }

    if (hasChildren && opened) {
        for (EntityId child : children) {
            drawOutlinerNode(child, registry, editor, depth + 1, visited);
        }
        ImGui::TreePop();
    }

    ImGui::PopID();
}

// -----------------------------------------------------------------------------
// Details Inspector (Right)
// -----------------------------------------------------------------------------
void EditorUI::drawDetailsInspector(Registry& registry, AssetLibrary& assets, EditorState& editor) {
    ImGui::Begin("Details");

    const EntityId ent = editor.selectedEntity;
    if (ent == kInvalidEntity || !registry.isAlive(ent)) {
        ImGui::Dummy(ImVec2(0.0f, 18.0f));
        ImGui::TextColored(kTextMuted, "No entity selected.");
        ImGui::Spacing();
        ImGui::TextWrapped("Click an object in the 3D Viewport or choose one in the Scene Outliner to inspect and edit its components.");
        ImGui::Spacing();
        ImGui::TextColored(kAccentAmber, "Quick Start");
        ImGui::Bullet();
        ImGui::TextWrapped("Use + Add in Scene Outliner to spawn blocks, spheres, columns, or lights.");
        ImGui::Bullet();
        ImGui::TextWrapped("Drop glTF/GLB, scene JSON, prefab, or Luau files onto the Viewport.");
        ImGui::Bullet();
        ImGui::TextWrapped("Open File -> Sunlit Valley Demo or Temple Courtyard Demo.");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::TextColored(kAccentAmber, "Scene Summary");
        ImGui::Text("Entities: %zu", registry.entityCount());
        ImGui::Text("Meshes: %zu", assets.meshes.size());
        ImGui::Text("Materials: %zu", assets.materials.size());
        ImGui::Text("Textures: %zu", assets.textures.size());
        ImGui::Text("Animations: %zu", assets.animations.size());
        ImGui::End();
        return;
    }

    // Sync inspector text buffers on selection change OR external edits (Undo/Redo/IPC) when idle
    const bool selectionChanged = (lastSelectedForRename_ != ent);
    if (selectionChanged || !ImGui::IsAnyItemActive()) {
        lastSelectedForRename_ = ent;
        const std::string liveName = registry.getName(ent);
        if (selectionChanged || liveName != inspectorNameBuf_.data()) {
            copyToBuffer(inspectorNameBuf_.data(), inspectorNameBuf_.size(), liveName);
        }
        const auto* tag = registry.tryGet<TagComponent>(ent);
        const std::string liveTag = tag ? tag->tag : "";
        if (selectionChanged || liveTag != inspectorTagBuf_.data()) {
            copyToBuffer(inspectorTagBuf_.data(), inspectorTagBuf_.size(), liveTag);
        }
        const auto* aud = registry.tryGet<AudioSourceComponent>(ent);
        const std::string liveClip = aud ? aud->clipName : "";
        if (selectionChanged || liveClip != inspectorAudioClipBuf_.data()) {
            copyToBuffer(inspectorAudioClipBuf_.data(), inspectorAudioClipBuf_.size(), liveClip);
        }
        const auto* sc = registry.tryGet<ScriptComponent>(ent);
        const std::string liveScript = sc ? sc->scriptPath : "";
        if (selectionChanged || liveScript != inspectorScriptPathBuf_.data()) {
            copyToBuffer(inspectorScriptPathBuf_.data(), inspectorScriptPathBuf_.size(), liveScript);
        }
    }

    // Header: Name + Entity ID pill + quick actions
    {
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 62.0f);
        if (ImGui::InputText("##EntName", inspectorNameBuf_.data(), inspectorNameBuf_.size())) {
            registry.setName(ent, inspectorNameBuf_.data());
        }
        ImGui::SameLine();
        char idBuf[24];
        std::snprintf(idBuf, sizeof(idBuf), "ID %u", ent);
        drawPillBadge(idBuf, kBgElevated, kAccentAmber, ImVec2(6.0f, 3.0f));

        // Tag row + Add Component button
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 118.0f);
        if (ImGui::InputTextWithHint("##EntTag", "Tag...", inspectorTagBuf_.data(), inspectorTagBuf_.size())) {
            if (!registry.has<TagComponent>(ent)) registry.add<TagComponent>(ent);
            registry.get<TagComponent>(ent).tag = inspectorTagBuf_.data();
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.898f, 0.663f, 0.231f, 0.18f));
        ImGui::PushStyleColor(ImGuiCol_Text, kAccentAmberHi);
        if (ImGui::Button("+ Component", ImVec2(110.0f, 0.0f))) {
            ImGui::OpenPopup("##AddComponentPopup");
        }
        ImGui::PopStyleColor(2);

        if (ImGui::BeginPopup("##AddComponentPopup")) {
            if (!registry.has<TransformComponent>(ent) && ImGui::MenuItem("Transform")) registry.add<TransformComponent>(ent);
            if (!registry.has<MeshRendererComponent>(ent) && ImGui::MenuItem("Mesh Renderer")) {
                auto& mr = registry.add<MeshRendererComponent>(ent);
                if (!assets.meshes.empty()) { mr.meshHandle = 1; mr.meshName = assets.meshes[0].name; }
                if (!assets.materials.empty()) { mr.materialHandle = 1; mr.materialName = assets.materials[0].name; }
            }
            if (!registry.has<LightComponent>(ent) && ImGui::MenuItem("Light")) registry.add<LightComponent>(ent);
            if (!registry.has<RigidBodyComponent>(ent) && ImGui::MenuItem("RigidBody")) registry.add<RigidBodyComponent>(ent);
            if (!registry.has<ColliderComponent>(ent) && ImGui::MenuItem("Collider")) registry.add<ColliderComponent>(ent);
            if (!registry.has<AudioSourceComponent>(ent) && ImGui::MenuItem("Audio Source")) {
                registry.add<AudioSourceComponent>(ent);
                inspectorAudioClipBuf_[0] = '\0';
            }
            if (!registry.has<ScriptComponent>(ent) && ImGui::MenuItem("Script")) {
                registry.add<ScriptComponent>(ent);
                inspectorScriptPathBuf_[0] = '\0';
            }
            if (!registry.has<CameraComponent>(ent) && ImGui::MenuItem("Camera")) registry.add<CameraComponent>(ent);
            if (!registry.has<PlayerControllerComponent>(ent) && ImGui::MenuItem("Player Controller")) registry.add<PlayerControllerComponent>(ent);
            ImGui::Separator();
            if (!registry.has<TerrainComponent>(ent) && ImGui::MenuItem("Terrain")) registry.add<TerrainComponent>(ent);
            if (!registry.has<FoliageComponent>(ent) && ImGui::MenuItem("Foliage")) registry.add<FoliageComponent>(ent);
            if (!registry.has<AnimatorComponent>(ent) && ImGui::MenuItem("Animator")) registry.add<AnimatorComponent>(ent);
            if (!registry.has<AudioReverbZoneComponent>(ent) && ImGui::MenuItem("Audio Reverb Zone")) registry.add<AudioReverbZoneComponent>(ent);
            if (!registry.has<JointComponent>(ent) && ImGui::MenuItem("Physics Joint")) registry.add<JointComponent>(ent);
            ImGui::EndPopup();
        }
    }

    ImGui::Separator();

    // 1. Transform Component
    if (auto* tr = registry.tryGet<TransformComponent>(ent)) {
        if (ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (drawVec3Control("Position", tr->position, 0.0f, 0.05f, "%.2f")) {
                tr->dirty = true;
                registry.updateHierarchy();
            }

            // Gimbal-safe Euler cache (guards zero/NaN quaternions)
            const glm::quat safeRot = safeNormalizeQuat(tr->rotation);
            const glm::quat safeCached = safeNormalizeQuat(cachedRotQuat_);
            const float quatDot = std::fabs(glm::dot(safeRot, safeCached));
            if (cachedRotEntity_ != ent || quatDot < 0.9995f) {
                tr->rotation = safeRot;
                cachedRotEntity_ = ent;
                cachedRotQuat_ = safeRot;
                cachedRotEulerDeg_ = tr->eulerDegrees();
            }
            if (drawVec3Control("Rotation", cachedRotEulerDeg_, 0.0f, 0.35f, "%.1f deg")) {
                tr->setEulerDegrees(cachedRotEulerDeg_);
                cachedRotQuat_ = tr->rotation;
                registry.updateHierarchy();
            }

            if (drawVec3Control("Scale", tr->scale, 1.0f, 0.02f, "%.2f")) {
                tr->scale = glm::max(tr->scale, glm::vec3(0.001f));
                tr->dirty = true;
                registry.updateHierarchy();
            }

            if (registry.getParent(ent) != kInvalidEntity) {
                const glm::vec3 wp = tr->worldPosition();
                ImGui::TextColored(kTextMuted, "World Pos: (%.2f, %.2f, %.2f)", wp.x, wp.y, wp.z);
            }
            if (ImGui::SmallButton("Reset Transform")) {
                tr->position = glm::vec3(0.0f);
                tr->rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                tr->scale = glm::vec3(1.0f);
                tr->dirty = true;
                cachedRotEntity_ = kInvalidEntity;
                registry.updateHierarchy();
            }
        }
    }

    // 2. MeshRenderer Component
    bool removeMesh = false;
    if (auto* mr = registry.tryGet<MeshRendererComponent>(ent)) {
        if (ImGui::CollapsingHeader("Mesh Renderer", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::Checkbox("Visible", &mr->visible);
            ImGui::SameLine();
            ImGui::Checkbox("Cast Shadows", &mr->castShadows);

            const char* currMesh = mr->meshName.empty() ? "<None>" : mr->meshName.c_str();
            if (ImGui::BeginCombo("Mesh", currMesh)) {
                for (size_t i = 0; i < assets.meshes.size(); ++i) {
                    const bool isSel = (mr->meshName == assets.meshes[i].name);
                    if (ImGui::Selectable(assets.meshes[i].name.c_str(), isSel)) {
                        mr->meshName = assets.meshes[i].name;
                        mr->meshHandle = static_cast<MeshHandle>(i + 1);
                    }
                    if (isSel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            const char* currMat = mr->materialName.empty() ? "<None>" : mr->materialName.c_str();
            if (ImGui::BeginCombo("Material", currMat)) {
                for (size_t i = 0; i < assets.materials.size(); ++i) {
                    const bool isSel = (mr->materialName == assets.materials[i].name);
                    if (ImGui::Selectable(assets.materials[i].name.c_str(), isSel)) {
                        mr->materialName = assets.materials[i].name;
                        mr->materialHandle = static_cast<MaterialHandle>(i + 1);
                    }
                    if (isSel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("HELIOS_PROC_MAT")) {
                    const char* matName = static_cast<const char*>(payload->Data);
                    const int32_t matIdx = assets.findMaterialIndex(matName);
                    if (matIdx >= 0) {
                        mr->materialName = matName;
                        mr->materialHandle = static_cast<MaterialHandle>(matIdx + 1);
                    }
                }
                ImGui::EndDragDropTarget();
            }

            ImGui::ColorEdit4("Albedo Tint", glm::value_ptr(mr->albedoTint));
            ImGui::SliderFloat("Roughness Mul", &mr->roughnessMul, 0.0f, 3.0f, "%.2f");
            ImGui::SliderFloat("Metallic Mul", &mr->metallicMul, 0.0f, 3.0f, "%.2f");
            ImGui::SliderFloat("Emissive Mul", &mr->emissiveMul, 0.0f, 5.0f, "%.2f");

            if (ImGui::SmallButton("Remove MeshRenderer")) removeMesh = true;
        }
    }
    if (removeMesh) registry.remove<MeshRendererComponent>(ent);

    // 3. Light Component
    bool removeLight = false;
    if (auto* light = registry.tryGet<LightComponent>(ent)) {
        if (ImGui::CollapsingHeader("Light", ImGuiTreeNodeFlags_DefaultOpen)) {
            const char* types[] = {"Directional", "Point", "Spot"};
            int typeIdx = static_cast<int>(light->type);
            if (ImGui::Combo("Type", &typeIdx, types, 3)) {
                light->type = static_cast<LightType>(typeIdx);
            }
            ImGui::ColorEdit3("Color", glm::value_ptr(light->color));
            ImGui::DragFloat("Intensity", &light->intensity, 0.25f, 0.0f, 500.0f, "%.2f");
            if (light->type != LightType::Directional) {
                ImGui::DragFloat("Range", &light->range, 0.2f, 0.1f, 200.0f, "%.1f m");
            }
            if (light->type == LightType::Spot) {
                float innerDeg = glm::degrees(light->innerCone);
                float outerDeg = glm::degrees(light->outerCone);
                if (ImGui::SliderFloat("Inner Cone", &innerDeg, 1.0f, 89.0f, "%.1f deg")) {
                    innerDeg = std::min(innerDeg, outerDeg);
                    light->innerCone = glm::radians(innerDeg);
                }
                if (ImGui::SliderFloat("Outer Cone", &outerDeg, 1.0f, 89.5f, "%.1f deg")) {
                    outerDeg = std::max(outerDeg, innerDeg);
                    light->outerCone = glm::radians(outerDeg);
                }
            }
            ImGui::Checkbox("Cast Shadows##Light", &light->castShadows);
            if (ImGui::SmallButton("Remove Light")) removeLight = true;
        }
    }
    if (removeLight) registry.remove<LightComponent>(ent);

    // 4. Physics (RigidBody & Collider)
    bool removeRb = false;
    bool removeCol = false;
    if (registry.has<RigidBodyComponent>(ent) || registry.has<ColliderComponent>(ent)) {
        if (ImGui::CollapsingHeader("Physics", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (auto* rb = registry.tryGet<RigidBodyComponent>(ent)) {
                ImGui::TextColored(kAccentAmber, "RigidBody");
                ImGui::Checkbox("Enabled##RB", &rb->enabled);
                const char* rbTypes[] = {"Static", "Dynamic", "Kinematic"};
                int rbIdx = static_cast<int>(rb->type);
                if (ImGui::Combo("Motion Type", &rbIdx, rbTypes, 3)) {
                    rb->type = static_cast<RigidBodyType>(rbIdx);
                }
                ImGui::DragFloat("Mass", &rb->mass, 0.1f, 0.01f, 10000.0f, "%.2f kg");
                ImGui::SliderFloat("Friction", &rb->friction, 0.0f, 2.0f, "%.2f");
                ImGui::SliderFloat("Restitution", &rb->restitution, 0.0f, 1.0f, "%.2f");
                ImGui::TextColored(kTextMuted, "Velocity: (%.2f, %.2f, %.2f)", rb->linearVelocity.x, rb->linearVelocity.y, rb->linearVelocity.z);
                if (ImGui::SmallButton("Remove RigidBody")) removeRb = true;
                ImGui::Spacing();
            }
            if (auto* col = registry.tryGet<ColliderComponent>(ent)) {
                ImGui::TextColored(kAccentAmber, "Collider");
                const char* colTypes[] = {"Box", "Sphere", "Capsule", "Mesh"};
                int colIdx = static_cast<int>(col->type);
                if (ImGui::Combo("Shape", &colIdx, colTypes, 4)) {
                    col->type = static_cast<ColliderType>(colIdx);
                }
                drawVec3Control("Offset", col->offset, 0.0f, 0.02f, "%.2f");
                if (col->type == ColliderType::Box) {
                    if (drawVec3Control("Half Ext", col->halfExtents, 0.5f, 0.02f, "%.2f", 0.01f, 100.0f)) {
                        col->halfExtents = glm::max(col->halfExtents, glm::vec3(0.01f));
                    }
                } else if (col->type == ColliderType::Sphere) {
                    ImGui::DragFloat("Radius", &col->radius, 0.02f, 0.01f, 100.0f, "%.2f m");
                } else if (col->type == ColliderType::Capsule) {
                    ImGui::DragFloat("Radius", &col->radius, 0.02f, 0.01f, 50.0f, "%.2f m");
                    ImGui::DragFloat("Height", &col->height, 0.02f, 0.05f, 100.0f, "%.2f m");
                }
                if (ImGui::SmallButton("Remove Collider")) removeCol = true;
            }
        }
    }
    if (removeRb) registry.remove<RigidBodyComponent>(ent);
    if (removeCol) registry.remove<ColliderComponent>(ent);

    // 5. AudioSource Component
    bool removeAudio = false;
    if (auto* aud = registry.tryGet<AudioSourceComponent>(ent)) {
        if (ImGui::CollapsingHeader("Audio Source", ImGuiTreeNodeFlags_DefaultOpen)) {
            const char* builtInClips[] = {
                "wind_ambience",
                "fire_brazier",
                "footstep_stone",
                "impact_stone",
                "impact_wood",
                "launch_whoosh",
                "relic_hum"
            };
            if (ImGui::BeginCombo("Clip Preset", aud->clipName.empty() ? "<Select>" : aud->clipName.c_str())) {
                for (const char* clip : builtInClips) {
                    if (ImGui::Selectable(clip, aud->clipName == clip)) {
                        aud->clipName = clip;
                        copyToBuffer(inspectorAudioClipBuf_.data(), inspectorAudioClipBuf_.size(), clip);
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::InputText("Clip Name", inspectorAudioClipBuf_.data(), inspectorAudioClipBuf_.size())) {
                aud->clipName = inspectorAudioClipBuf_.data();
            }
            ImGui::SliderFloat("Volume", &aud->volume, 0.0f, 2.0f, "%.2f");
            ImGui::DragFloat("Min Dist", &aud->minDist, 0.1f, 0.1f, 100.0f, "%.1f m");
            ImGui::DragFloat("Max Dist", &aud->maxDist, 0.5f, 0.5f, 300.0f, "%.1f m");
            if (aud->maxDist < aud->minDist) aud->maxDist = aud->minDist;
            ImGui::Checkbox("Spatial 3D", &aud->spatial);
            ImGui::SameLine();
            ImGui::Checkbox("Loop", &aud->loop);
            ImGui::SameLine();
            if (aud->playing) drawPillBadge("PLAYING", ImVec4(0.24f, 0.77f, 0.49f, 0.2f), kColorGreen);
            else drawPillBadge("IDLE", kBgElevated, kTextMuted);

            if (ImGui::SmallButton("Remove AudioSource")) removeAudio = true;
        }
    }
    if (removeAudio) registry.remove<AudioSourceComponent>(ent);

    // 6. Script Component
    bool removeScript = false;
    if (auto* sc = registry.tryGet<ScriptComponent>(ent)) {
        if (ImGui::CollapsingHeader("Script (Luau)", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::Checkbox("Enabled##Script", &sc->enabled);
            ImGui::SameLine();
            if (sc->errorState) {
                drawPillBadge("ERROR", ImVec4(0.88f, 0.35f, 0.35f, 0.25f), kColorRed);
            } else {
                drawPillBadge("OK", ImVec4(0.24f, 0.77f, 0.49f, 0.20f), kColorGreen);
            }

            if (ImGui::BeginCombo("Luau Script", sc->scriptPath.empty() ? "<Choose Script>" : fs::path(sc->scriptPath).filename().string().c_str())) {
                for (const auto& sp : discoveredScripts_) {
                    const bool isSel = (sc->scriptPath == sp);
                    if (ImGui::Selectable(sp.c_str(), isSel)) {
                        sc->scriptPath = sp;
                        sc->errorState = false;
                        sc->lastError.clear();
                        copyToBuffer(inspectorScriptPathBuf_.data(), inspectorScriptPathBuf_.size(), sp);
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::InputText("Path##ScriptPath", inspectorScriptPathBuf_.data(), inspectorScriptPathBuf_.size())) {
                sc->scriptPath = inspectorScriptPathBuf_.data();
            }

            if (ImGui::Button("Reload Scripts")) {
                sc->errorState = false;
                sc->lastError.clear();
                editor.requestReloadScripts = true;
            }
            ImGui::TextColored(kTextMuted, "Tip: Edit .luau externally & save to auto hot-reload.");
            if (sc->errorState && !sc->lastError.empty()) {
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.24f, 0.08f, 0.08f, 0.90f));
                ImGui::BeginChild("##ScriptErr", ImVec2(0.0f, 54.0f), kChildBorder);
                ImGui::TextColored(kColorRed, "%s", sc->lastError.c_str());
                ImGui::EndChild();
                ImGui::PopStyleColor();
            }
            if (ImGui::SmallButton("Remove Script")) removeScript = true;
        }
    }
    if (removeScript) registry.remove<ScriptComponent>(ent);

    // 7. Camera Component
    bool removeCam = false;
    if (auto* cam = registry.tryGet<CameraComponent>(ent)) {
        if (ImGui::CollapsingHeader("Camera", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::Checkbox("Primary", &cam->primary);
            ImGui::SliderFloat("FOV", &cam->fovDeg, 20.0f, 120.0f, "%.1f deg");
            ImGui::DragFloat("Near Plane", &cam->nearPlane, 0.01f, 0.01f, 10.0f, "%.2f");
            ImGui::DragFloat("Far Plane", &cam->farPlane, 1.0f, 10.0f, 5000.0f, "%.0f");
            if (ImGui::SmallButton("Remove Camera")) removeCam = true;
        }
    }
    if (removeCam) registry.remove<CameraComponent>(ent);

    // 8. PlayerController Component
    bool removePlayer = false;
    if (auto* pc = registry.tryGet<PlayerControllerComponent>(ent)) {
        if (ImGui::CollapsingHeader("Player Controller", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::DragFloat("Move Speed", &pc->moveSpeed, 0.1f, 0.5f, 30.0f, "%.2f m/s");
            ImGui::DragFloat("Sprint Mult", &pc->sprintMultiplier, 0.05f, 1.0f, 4.0f, "%.2fx");
            ImGui::DragFloat("Jump Speed", &pc->jumpSpeed, 0.1f, 0.5f, 25.0f, "%.2f m/s");
            ImGui::DragFloat("Height", &pc->height, 0.05f, 0.5f, 4.0f, "%.2f m");
            ImGui::DragFloat("Radius", &pc->radius, 0.02f, 0.1f, 2.0f, "%.2f m");
            ImGui::DragFloat("Eye Height", &pc->eyeHeight, 0.02f, 0.2f, 3.5f, "%.2f m");
            if (ImGui::SmallButton("Remove PlayerController")) removePlayer = true;
        }
    }
    if (removePlayer) registry.remove<PlayerControllerComponent>(ent);

    // 9. Terrain Component
    bool removeTerrain = false;
    if (auto* ter = registry.tryGet<TerrainComponent>(ent)) {
        if (ImGui::CollapsingHeader("Terrain", ImGuiTreeNodeFlags_DefaultOpen)) {
            const uint32_t resChoices[] = {64, 128, 256, 512};
            char currRes[16];
            std::snprintf(currRes, sizeof(currRes), "%u x %u", ter->resolution, ter->resolution);
            if (ImGui::BeginCombo("Resolution", currRes)) {
                for (uint32_t r : resChoices) {
                    char opt[16];
                    std::snprintf(opt, sizeof(opt), "%u x %u", r, r);
                    if (ImGui::Selectable(opt, ter->resolution == r)) {
                        ter->resolution = r;
                        ter->dirty = true;
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::DragFloat("World Size", &ter->worldSize, 1.0f, 16.0f, 512.0f, "%.0f m")) ter->dirty = true;
            if (ImGui::DragFloat("Max Height", &ter->maxHeight, 0.2f, 0.5f, 120.0f, "%.1f m")) ter->dirty = true;
            int seedInt = static_cast<int>(ter->seed);
            if (ImGui::InputInt("Seed", &seedInt)) {
                ter->seed = static_cast<uint32_t>(std::max(0, seedInt));
                ter->dirty = true;
            }
            ImGui::DragFloat("UV Tiling", &ter->uvTiling, 0.25f, 1.0f, 128.0f, "%.2f");
            ImGui::Checkbox("Cast Shadows##Terrain", &ter->castShadows);
            copyToBuffer(inspectorHeightmapBuf_.data(), inspectorHeightmapBuf_.size(), ter->heightmapPath);
            if (ImGui::InputText("Heightmap", inspectorHeightmapBuf_.data(), inspectorHeightmapBuf_.size())) {
                ter->heightmapPath = inspectorHeightmapBuf_.data();
                ter->dirty = true;
            }
            if (ImGui::SmallButton("Regenerate Terrain")) ter->dirty = true;
            ImGui::SameLine();
            if (ImGui::SmallButton("Remove Terrain")) removeTerrain = true;
        }
    }
    if (removeTerrain) registry.remove<TerrainComponent>(ent);

    // 10. Foliage Component
    bool removeFoliage = false;
    if (auto* fol = registry.tryGet<FoliageComponent>(ent)) {
        if (ImGui::CollapsingHeader("Foliage", ImGuiTreeNodeFlags_DefaultOpen)) {
            char instBuf[32];
            std::snprintf(instBuf, sizeof(instBuf), "%zu inst", fol->instances.size());
            drawPillBadge(instBuf, ImVec4(0.32f, 0.80f, 0.45f, 0.20f), kColorGreen);

            if (ImGui::BeginCombo("Mesh##Fol", fol->meshName.empty() ? "<Select>" : fol->meshName.c_str())) {
                for (const auto& m : assets.meshes) {
                    if (ImGui::Selectable(m.name.c_str(), fol->meshName == m.name)) {
                        fol->meshName = m.name;
                        fol->dirty = true;
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::BeginCombo("Material##Fol", fol->materialName.empty() ? "<Select>" : fol->materialName.c_str())) {
                for (const auto& mat : assets.materials) {
                    if (ImGui::Selectable(mat.name.c_str(), fol->materialName == mat.name)) {
                        fol->materialName = mat.name;
                        fol->dirty = true;
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::SliderFloat("Density", &fol->density, 0.01f, 5.0f, "%.2f")) fol->dirty = true;
            int maxInst = static_cast<int>(fol->maxInstances);
            if (ImGui::DragInt("Max Instances", &maxInst, 64, 1, 16384)) {
                fol->maxInstances = static_cast<uint32_t>(std::clamp(maxInst, 1, 16384));
                fol->dirty = true;
            }
            if (ImGui::DragFloat("Radius", &fol->radius, 0.5f, 1.0f, 200.0f, "%.1f m")) fol->dirty = true;
            if (ImGui::DragFloat("Min Scale", &fol->minScale, 0.02f, 0.1f, 5.0f, "%.2f")) fol->dirty = true;
            if (ImGui::DragFloat("Max Scale", &fol->maxScale, 0.02f, 0.1f, 8.0f, "%.2f")) fol->dirty = true;
            if (fol->maxScale < fol->minScale) fol->maxScale = fol->minScale;
            ImGui::SliderFloat("Wind Strength", &fol->windStrength, 0.0f, 2.0f, "%.2f");
            int seedInt = static_cast<int>(fol->seed);
            if (ImGui::InputInt("Seed##Fol", &seedInt)) {
                fol->seed = static_cast<uint32_t>(std::max(0, seedInt));
                fol->dirty = true;
            }
            if (ImGui::Checkbox("Align To Slope", &fol->alignToSlope)) fol->dirty = true;
            ImGui::SameLine();
            ImGui::Checkbox("Cast Shadows##Fol", &fol->castShadows);

            if (ImGui::Button("Re-scatter Foliage")) {
                fol->dirty = true;
                editor.reScatterEntity = ent;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Remove Foliage")) removeFoliage = true;
        }
    }
    if (removeFoliage) registry.remove<FoliageComponent>(ent);

    // 11. Skeleton & Animator Components
    if (const auto* skel = registry.tryGet<SkeletonComponent>(ent)) {
        if (ImGui::CollapsingHeader("Skeleton", ImGuiTreeNodeFlags_DefaultOpen)) {
            char jBuf[32];
            std::snprintf(jBuf, sizeof(jBuf), "%u bones", skel->jointCount);
            drawPillBadge(jBuf, ImVec4(0.66f, 0.49f, 0.90f, 0.22f), kColorPurple);
            if (!skel->boneNames.empty() && ImGui::TreeNode("Bone Hierarchy")) {
                const size_t shown = std::min<size_t>(skel->boneNames.size(), 64);
                for (size_t i = 0; i < shown; ++i) {
                    const int32_t p = i < skel->parentIndices.size() ? skel->parentIndices[i] : -1;
                    ImGui::TextColored(kTextMuted, "[%zu] %s (parent %d)", i, skel->boneNames[i].c_str(), p);
                }
                ImGui::TreePop();
            }
        }
    }
    bool removeAnim = false;
    if (auto* anim = registry.tryGet<AnimatorComponent>(ent)) {
        if (ImGui::CollapsingHeader("Animator", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (ImGui::BeginCombo("Clip", anim->clipName.empty() ? "<None>" : anim->clipName.c_str())) {
                for (const auto& clip : assets.animations) {
                    if (ImGui::Selectable(clip.name.c_str(), anim->clipName == clip.name)) {
                        anim->blendFromClip = anim->clipName;
                        anim->blendFromTime = anim->time;
                        anim->blendAlpha = 0.0f;
                        anim->clipName = clip.name;
                        anim->time = 0.0f;
                    }
                }
                ImGui::EndCombo();
            }
            const AnimationClip* activeClip = assets.findAnimation(anim->clipName);
            const float clipDur = activeClip ? std::max(0.05f, activeClip->duration) : 4.0f;
            ImGui::Checkbox("Playing", &anim->playing);
            ImGui::SameLine();
            ImGui::Checkbox("Loop##Anim", &anim->loop);
            ImGui::SliderFloat("Speed##Anim", &anim->speed, 0.0f, 4.0f, "%.2fx");
            ImGui::SliderFloat("Time##Anim", &anim->time, 0.0f, clipDur, "%.2f s");
            ImGui::SliderFloat("Blend Dur", &anim->blendDuration, 0.0f, 1.5f, "%.2f s");
            if (ImGui::SmallButton("Remove Animator")) removeAnim = true;
        }
    }
    if (removeAnim) registry.remove<AnimatorComponent>(ent);

    // 12. AudioReverbZone Component
    bool removeReverb = false;
    if (auto* rz = registry.tryGet<AudioReverbZoneComponent>(ent)) {
        if (ImGui::CollapsingHeader("Audio Reverb Zone", ImGuiTreeNodeFlags_DefaultOpen)) {
            drawVec3Control("Half Ext##RZ", rz->halfExtents, 8.0f, 0.1f, "%.1f m", 0.5f, 100.0f);
            ImGui::SliderFloat("Decay Time", &rz->decayTime, 0.1f, 8.0f, "%.2f s");
            ImGui::SliderFloat("Wet Mix", &rz->wetMix, 0.0f, 1.0f, "%.2f");
            ImGui::Checkbox("Occlusion", &rz->occlusion);
            if (ImGui::SmallButton("Remove ReverbZone")) removeReverb = true;
        }
    }
    if (removeReverb) registry.remove<AudioReverbZoneComponent>(ent);

    // 13. Physics Joint Component
    bool removeJoint = false;
    if (auto* jt = registry.tryGet<JointComponent>(ent)) {
        if (ImGui::CollapsingHeader("Physics Joint", ImGuiTreeNodeFlags_DefaultOpen)) {
            const char* jTypes[] = {"Fixed", "Hinge", "Distance"};
            int jIdx = static_cast<int>(jt->type);
            if (ImGui::Combo("Joint Type", &jIdx, jTypes, 3)) {
                jt->type = static_cast<JointType>(jIdx);
            }
            int connId = static_cast<int>(jt->connectedEntity);
            if (ImGui::InputInt("Connected ID", &connId)) {
                jt->connectedEntity = static_cast<EntityId>(std::max(0, connId));
            }
            drawVec3Control("Anchor", jt->anchorLocal, 0.0f, 0.02f, "%.2f");
            drawVec3Control("Axis", jt->axisLocal, 0.0f, 0.02f, "%.2f");
            if (jt->type == JointType::Hinge) {
                ImGui::DragFloat("Min Angle", &jt->minAngleDeg, 1.0f, -180.0f, 180.0f, "%.0f deg");
                ImGui::DragFloat("Max Angle", &jt->maxAngleDeg, 1.0f, -180.0f, 180.0f, "%.0f deg");
            } else if (jt->type == JointType::Distance) {
                ImGui::DragFloat("Min Dist", &jt->minDistance, 0.05f, 0.0f, 50.0f, "%.2f m");
                ImGui::DragFloat("Max Dist", &jt->maxDistance, 0.05f, 0.0f, 100.0f, "%.2f m");
            }
            if (ImGui::SmallButton("Remove Joint")) removeJoint = true;
        }
    }
    if (removeJoint) registry.remove<JointComponent>(ent);

    ImGui::End();
}

// -----------------------------------------------------------------------------
// Content Browser (Bottom Tab)
// -----------------------------------------------------------------------------
void EditorUI::drawContentBrowser(Registry& registry, AssetLibrary& assets, EditorState& editor) {
    ImGui::Begin("Content Browser");

    // Top bar: category filters + search + refresh
    const char* categories[] = {"All", "Scenes", "Prefabs", "Models", "Scripts", "Textures", "Built-in"};
    for (int i = 0; i < 7; ++i) {
        const bool active = (contentCategoryFilter_ == i);
        ImGui::PushStyleColor(ImGuiCol_Button, active ? ImVec4(0.898f, 0.663f, 0.231f, 0.24f) : kBgElevated);
        ImGui::PushStyleColor(ImGuiCol_Text, active ? kAccentAmberHi : kTextMuted);
        if (ImGui::Button(categories[i])) {
            contentCategoryFilter_ = i;
        }
        ImGui::PopStyleColor(2);
        ImGui::SameLine();
    }

    ImGui::SetNextItemWidth(std::max(90.0f, ImGui::GetContentRegionAvail().x - 166.0f));
    ImGui::InputTextWithHint("##ContentSearch", "Filter assets...", contentSearch_.data(), contentSearch_.size());
    ImGui::SameLine();
    if (ImGui::Button("+ Import GLB")) {
#ifdef _WIN32
        char pathBuf[512]{};
        OPENFILENAMEA ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.lpstrFilter = "glTF / GLB Models (*.glb;*.gltf)\0*.glb;*.gltf\0All Files (*.*)\0*.*\0";
        ofn.lpstrFile = pathBuf;
        ofn.nMaxFile = sizeof(pathBuf);
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameA(&ofn)) {
            editor.pendingGltfPath = pathBuf;
            editor.requestImportGltf = true;
        }
#else
        editor.statusMessage = "Drag-and-drop .glb/.gltf onto the viewport.";
#endif
    }
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) {
        refreshContentEntries(true);
    }

    ImGui::Separator();

    if (ImGui::BeginChild("##ContentGrid", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
        const float cardW = 112.0f;
        const float cardH = 66.0f;
        const float availW = ImGui::GetContentRegionAvail().x;
        const int cols = std::max(1, static_cast<int>(availW / (cardW + 8.0f)));
        int itemIdx = 0;
        const std::string needle(contentSearch_.data());

        auto beginCard = [&](const char* label, const char* badge, const ImVec4& accent, const char* sub) -> bool {
            if (itemIdx % cols != 0) ImGui::SameLine();
            ImGui::PushID(itemIdx);
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            const bool clicked = ImGui::InvisibleButton("##card", ImVec2(cardW, cardH));
            const bool hovered = ImGui::IsItemHovered();
            const bool dblClicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 pMax(pos.x + cardW, pos.y + cardH);

            dl->AddRectFilled(pos, pMax, toU32(hovered ? kBgHover : kBgElevated), 5.0f);
            dl->AddRect(pos, pMax, toU32(hovered ? accent : kBorderSubtle, hovered ? 0.90f : 0.65f), 5.0f);
            dl->AddRectFilled(ImVec2(pos.x, pos.y), ImVec2(pos.x + cardW, pos.y + 3.0f), toU32(accent, 0.92f), 2.0f);

            // Badge
            const ImVec2 bs = ImGui::CalcTextSize(badge);
            dl->AddRectFilled(ImVec2(pos.x + 6.0f, pos.y + 9.0f), ImVec2(pos.x + 14.0f + bs.x, pos.y + 9.0f + bs.y + 2.0f), toU32(accent, 0.22f), 3.0f);
            dl->AddText(ImVec2(pos.x + 10.0f, pos.y + 10.0f), toU32(accent), badge);

            // Truncated label
            std::string shown = label;
            if (shown.size() > 14) shown = shown.substr(0, 12) + "..";
            dl->AddText(ImVec2(pos.x + 7.0f, pos.y + 32.0f), toU32(kTextPrimary), shown.c_str());

            if (sub && sub[0] != '\0') {
                dl->AddText(ImVec2(pos.x + 7.0f, pos.y + 49.0f), toU32(kTextMuted), sub);
            }

            if (hovered) {
                ImGui::SetTooltip("%s", label);
            }
            (void)clicked;
            ++itemIdx;
            return dblClicked;
        };

        // File entries from assets/
        if (contentCategoryFilter_ != 6) {
            for (const auto& entry : contentEntries_) {
                if (contentCategoryFilter_ == 1 && entry.kind != ContentAssetKind::SceneJson) continue;
                if (contentCategoryFilter_ == 2 && entry.kind != ContentAssetKind::PrefabJson) continue;
                if (contentCategoryFilter_ == 3 && entry.kind != ContentAssetKind::GltfModel) continue;
                if (contentCategoryFilter_ == 4 && entry.kind != ContentAssetKind::LuauScript) continue;
                if (contentCategoryFilter_ == 5 && entry.kind != ContentAssetKind::ImageTexture && entry.kind != ContentAssetKind::HdrTexture) continue;
                if (!containsCaseInsensitive(entry.name, needle) && !containsCaseInsensitive(entry.relativePath, needle)) continue;

                const char* badge = "FILE";
                ImVec4 accent = kTextMuted;
                switch (entry.kind) {
                    case ContentAssetKind::SceneJson: badge = "SCENE"; accent = kAccentAmber; break;
                    case ContentAssetKind::PrefabJson: badge = "PREFAB"; accent = kColorPurple; break;
                    case ContentAssetKind::GltfModel: badge = "GLTF"; accent = kColorBlue; break;
                    case ContentAssetKind::LuauScript: badge = "LUAU"; accent = kColorPurple; break;
                    case ContentAssetKind::ImageTexture: badge = "IMG"; accent = kColorGreen; break;
                    case ContentAssetKind::HdrTexture: badge = "HDR"; accent = kColorTeal; break;
                    default: break;
                }
                const std::string sz = formatBytes(entry.fileSizeBytes);
                const bool dbl = beginCard(entry.name.c_str(), badge, accent, sz.c_str());

                if (ImGui::BeginDragDropSource()) {
                    ImGui::SetDragDropPayload("HELIOS_ASSET_PATH", entry.relativePath.c_str(), entry.relativePath.size() + 1);
                    ImGui::Text("%s (%s)", entry.name.c_str(), badge);
                    ImGui::EndDragDropSource();
                }

                if (dbl) {
                    if (entry.kind == ContentAssetKind::SceneJson) {
                        editor.pendingScenePath = entry.relativePath;
                        editor.requestLoadScene = true;
                    } else if (entry.kind == ContentAssetKind::PrefabJson || entry.kind == ContentAssetKind::GltfModel) {
                        editor.droppedFiles.push_back(entry.relativePath);
                    } else if (entry.kind == ContentAssetKind::LuauScript) {
                        if (editor.selectedEntity != kInvalidEntity && registry.isAlive(editor.selectedEntity)) {
                            if (!registry.has<ScriptComponent>(editor.selectedEntity)) {
                                registry.add<ScriptComponent>(editor.selectedEntity);
                            }
                            auto& sc = registry.get<ScriptComponent>(editor.selectedEntity);
                            sc.scriptPath = entry.relativePath;
                            sc.enabled = true;
                            sc.errorState = false;
                            sc.lastError.clear();
                            editor.requestReloadScripts = true;
                            HELIOS_INFO("Editor", "Attached script '{}' to '{}'", entry.relativePath, registry.getName(editor.selectedEntity));
                        }
                    }
                }
                ImGui::PopID();
            }
        }

        // Built-in procedural meshes & materials
        if (contentCategoryFilter_ == 0 || contentCategoryFilter_ == 6) {
            for (size_t i = 0; i < assets.meshes.size(); ++i) {
                const auto& m = assets.meshes[i];
                if (!containsCaseInsensitive(m.name, needle)) continue;
                char sub[32];
                std::snprintf(sub, sizeof(sub), "%s tris", formatCount(m.indices.size() / 3).c_str());
                const bool dbl = beginCard(m.name.c_str(), "MESH", kColorBlue, sub);
                if (ImGui::BeginDragDropSource()) {
                    ImGui::SetDragDropPayload("HELIOS_PROC_MESH", m.name.c_str(), m.name.size() + 1);
                    ImGui::Text("Spawn Mesh: %s", m.name.c_str());
                    ImGui::EndDragDropSource();
                }
                if (dbl) {
                    const EntityId id = registry.createEntity(m.name);
                    auto& tr = registry.add<TransformComponent>(id);
                    const glm::vec3 fwd(
                        -std::sin(editor.editorCamYaw) * std::cos(editor.editorCamPitch),
                        std::sin(editor.editorCamPitch),
                        -std::cos(editor.editorCamYaw) * std::cos(editor.editorCamPitch));
                    tr.position = editor.editorCamPos + fwd * 6.0f;
                    tr.dirty = true;
                    auto& mr = registry.add<MeshRendererComponent>(id);
                    mr.meshHandle = static_cast<MeshHandle>(i + 1);
                    mr.meshName = m.name;
                    if (!m.materialName.empty()) {
                        const int32_t matIdx = assets.findMaterialIndex(m.materialName);
                        if (matIdx >= 0) {
                            mr.materialHandle = static_cast<MaterialHandle>(matIdx + 1);
                            mr.materialName = m.materialName;
                        }
                    }
                    registry.updateHierarchy();
                    editor.selectedEntity = id;
                }
                ImGui::PopID();
            }

            for (size_t i = 0; i < assets.materials.size(); ++i) {
                const auto& mat = assets.materials[i];
                if (!containsCaseInsensitive(mat.name, needle)) continue;
                char sub[32];
                std::snprintf(sub, sizeof(sub), "R %.2f  M %.2f", mat.roughness, mat.metallic);
                const bool dbl = beginCard(mat.name.c_str(), "MAT", kColorTeal, sub);
                if (ImGui::BeginDragDropSource()) {
                    ImGui::SetDragDropPayload("HELIOS_PROC_MAT", mat.name.c_str(), mat.name.size() + 1);
                    ImGui::Text("Apply Material: %s", mat.name.c_str());
                    ImGui::EndDragDropSource();
                }
                if (dbl && editor.selectedEntity != kInvalidEntity && registry.isAlive(editor.selectedEntity)) {
                    if (auto* mr = registry.tryGet<MeshRendererComponent>(editor.selectedEntity)) {
                        mr->materialHandle = static_cast<MaterialHandle>(i + 1);
                        mr->materialName = mat.name;
                    }
                }
                ImGui::PopID();
            }
        }

        if (itemIdx == 0) {
            ImGui::TextColored(kTextMuted, "No matching assets found.");
        }
    }
    ImGui::EndChild();
    ImGui::End();
}

// -----------------------------------------------------------------------------
// Environment & Post-FX (Bottom Tab)
// -----------------------------------------------------------------------------
void EditorUI::drawEnvironmentPanel(RenderSettings& settings, EditorState& editor) {
    ImGui::Begin("Environment & Post-FX");

    if (ImGui::BeginTable("##EnvColumns", 3, ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchSame)) {
        // Column 1: Sky, Sun & Atmosphere
        ImGui::TableNextColumn();
        drawSectionHeader("SKY & SUN");
        const std::string todLabel = formatTimeOfDay(settings.timeOfDay);
        ImGui::SliderFloat("Time of Day", &settings.timeOfDay, 0.0f, 24.0f, todLabel.c_str(), ImGuiSliderFlags_AlwaysClamp);

        if (ImGui::SmallButton("Dawn")) settings.timeOfDay = 6.4f;
        ImGui::SameLine();
        if (ImGui::SmallButton("Morning")) settings.timeOfDay = 8.3f;
        ImGui::SameLine();
        if (ImGui::SmallButton("Noon")) settings.timeOfDay = 12.5f;
        ImGui::SameLine();
        if (ImGui::SmallButton("Sunset")) settings.timeOfDay = 18.2f;
        ImGui::SameLine();
        if (ImGui::SmallButton("Night")) settings.timeOfDay = 23.0f;

        ImGui::SliderFloat("Sun Azimuth", &settings.sunAzimuth, 0.0f, 360.0f, "%.0f deg");
        ImGui::SliderFloat("Sun Intensity", &settings.sunIntensity, 0.0f, 25.0f, "%.2f");
        ImGui::ColorEdit3("Sky Tint", glm::value_ptr(settings.skyTint));
        ImGui::Checkbox("IBL Sky Lighting", &settings.iblEnabled);

        drawSectionHeader("FOG & WATER");
        ImGui::Checkbox("Exponential Fog", &settings.fogEnabled);
        ImGui::SliderFloat("Fog Density", &settings.fogDensity, 0.0f, 0.06f, "%.4f");
        ImGui::SliderFloat("Height Falloff", &settings.fogHeightFalloff, 0.01f, 0.6f, "%.2f");
        ImGui::SliderFloat("God-Rays", &settings.volumetricIntensity, 0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Water Level", &settings.waterLevel, -2.5f, 4.0f, "%.2f m");
        ImGui::Checkbox("Floating Dust Motes", &settings.dustEnabled);

        // Column 2: GI, AO, Reflections & Shadows
        ImGui::TableNextColumn();
        drawSectionHeader("LIGHTING & GI");
        ImGui::Checkbox("Cascaded Shadows", &settings.shadowsEnabled);
        ImGui::SliderFloat("GTAO Strength", &settings.gtaoStrength, 0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("SSGI Bounce", &settings.ssgiStrength, 0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("SSR Reflections", &settings.ssrStrength, 0.0f, 2.0f, "%.2f");

        drawSectionHeader("POST-PROCESSING");
        const char* tonemappers[] = {"AgX (Punchy)", "ACES Fitted"};
        ImGui::Combo("Tonemapper", &settings.tonemapMode, tonemappers, 2);
        ImGui::Checkbox("Auto-Exposure", &settings.autoExposure);
        ImGui::SliderFloat("Exposure Bias", &settings.exposureBias, -4.0f, 4.0f, "%.2f EV");
        ImGui::SliderFloat("Bloom Intensity", &settings.bloomIntensity, 0.0f, 1.0f, "%.2f");
        ImGui::Checkbox("TAA Anti-Aliasing", &settings.taaEnabled);

        // Column 3: Quality, RT, Upscaler & World
        ImGui::TableNextColumn();
        drawSectionHeader("HARDWARE RAY TRACING");
        ImGui::Checkbox("Ray Tracing Enabled", &settings.rayTracingEnabled);
        ImGui::BeginDisabled(!settings.rayTracingEnabled);
        ImGui::Checkbox("RT Shadows", &settings.rtShadows);
        ImGui::SameLine();
        ImGui::Checkbox("RT Reflections", &settings.rtReflections);
        ImGui::Checkbox("RT 1-Bounce GI", &settings.rtGi);
        ImGui::EndDisabled();

        drawSectionHeader("UPSCALER & QUALITY");
        const char* presets[] = {"Performance", "Balanced", "Quality", "Ultra RT"};
        int presetIdx = std::clamp(settings.qualityPreset, 0, 3);
        if (ImGui::Combo("Quality Preset", &presetIdx, presets, 4)) {
            applyQualityPreset(settings, presetIdx);
        }
        const char* upscalers[] = {"Native", "Helios TSR", "CAS"};
        ImGui::Combo("Upscaler", &settings.upscalerMode, upscalers, 3);
        int scalePct = static_cast<int>(std::round(settings.renderScale * 100.0f));
        if (ImGui::SliderInt("Render Scale", &scalePct, 50, 100, "%d%%")) {
            settings.renderScale = std::clamp(static_cast<float>(scalePct) / 100.0f, 0.5f, 1.0f);
        }
        ImGui::Checkbox("Dynamic Resolution", &settings.dynamicRes);
        ImGui::SliderFloat("Target FPS", &settings.targetFps, 30.0f, 144.0f, "%.0f fps");
        ImGui::Checkbox("VSync", &settings.vsync);

        drawSectionHeader("WORLD & CULLING");
        ImGui::Checkbox("Clustered Lighting", &settings.clusteredLighting);
        ImGui::SameLine();
        ImGui::Checkbox("Meshlet Culling", &settings.meshletCulling);
        ImGui::Checkbox("Foliage Enabled", &settings.foliageEnabled);
        ImGui::SliderFloat("Wind Speed", &settings.windSpeed, 0.0f, 5.0f, "%.2f");
        ImGui::SliderFloat("Wind Direction", &settings.windDirectionDeg, 0.0f, 360.0f, "%.0f deg");
        if (ImGui::SmallButton("Re-scatter All Foliage")) {
            editor.requestScatterAllFoliage = true;
        }

        drawSectionHeader("DEBUG & TOOLS");
        ImGui::Checkbox("Wireframe", &settings.wireframe);
        ImGui::SameLine();
        ImGui::Checkbox("Debug Bounds", &settings.showDebugBounds);
        if (ImGui::Button("Reload Shaders", ImVec2(126.0f, 0.0f))) {
            editor.requestReloadShaders = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("Reload Scripts", ImVec2(126.0f, 0.0f))) {
            editor.requestReloadScripts = true;
        }

        ImGui::EndTable();
    }

    if (editor.voxelWorldActive) {
        drawSectionHeader("VOXEL OPEN WORLD");
        const char* biome = editor.voxelBiomeName.empty() ? "Unknown" : editor.voxelBiomeName.c_str();
        drawPillBadge(biome, ImVec4(0.24f, 0.77f, 0.49f, 0.20f), kColorGreen, ImVec2(8.0f, 3.0f));
        ImGui::SameLine();
        char vStat[96];
        std::snprintf(vStat, sizeof(vStat), "Loaded: %u  |  Cached: %u  |  Greedy Savings: %.1f%%",
            editor.voxelLoadedChunks, editor.voxelCachedMeshes, editor.voxelGreedyReductionPct);
        ImGui::TextColored(kTextMuted, "%s", vStat);

        if (ImGui::BeginTable("##VoxelControls", 3, ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(editor.isPlaying);
            int seedInt = static_cast<int>(editor.voxelSeed);
            if (ImGui::InputInt("Seed##Vox", &seedInt)) {
                editor.voxelSeed = static_cast<uint32_t>(std::max(0, seedInt));
            }
            ImGui::SliderInt("Render Dist##Vox", &editor.voxelRenderDistance, 2, 10, "%d chunks");
            ImGui::EndDisabled();

            ImGui::TableNextColumn();
            ImGui::BeginDisabled(editor.isPlaying);
            ImGui::Checkbox("Greedy Meshing##Vox", &editor.voxelGreedyMeshing);
            ImGui::SliderFloat("AO Strength##Vox", &editor.voxelAoStrength, 0.0f, 1.0f, "%.2f");
            ImGui::EndDisabled();

            ImGui::TableNextColumn();
            int blk = static_cast<int>(editor.voxelSelectedBlock);
            if (ImGui::SliderInt("Play Block##Vox", &blk, 1, 9, "Slot %d")) {
                editor.voxelSelectedBlock = static_cast<uint32_t>(std::clamp(blk, 1, 9));
            }
            ImGui::BeginDisabled(editor.isPlaying);
            if (ImGui::Button("Regenerate World", ImVec2(150.0f, 0.0f))) {
                editor.requestVoxelRegenerate = true;
            }
            if (editor.isPlaying && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Stop Play mode before regenerating the voxel world.");
            }
            ImGui::EndDisabled();
            ImGui::EndTable();
        }
    }

    ImGui::End();
}

// -----------------------------------------------------------------------------
// Material Editor (Bottom Tab: Live PBR + Visual Node-Channel Preview)
// -----------------------------------------------------------------------------
void EditorUI::drawMaterialEditorPanel(AssetLibrary& assets, EditorState& editor) {
    ImGui::Begin("Material Editor");

    if (assets.materials.empty()) {
        ImGui::TextColored(kTextMuted, "No materials loaded.");
        ImGui::End();
        return;
    }

    selectedMaterialIndex_ = std::clamp(selectedMaterialIndex_, 0, static_cast<int>(assets.materials.size()) - 1);

    if (ImGui::BeginTable("##MatEditorLayout", 3, ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("List", ImGuiTableColumnFlags_WidthStretch, 0.20f);
        ImGui::TableSetupColumn("Params", ImGuiTableColumnFlags_WidthStretch, 0.34f);
        ImGui::TableSetupColumn("Graph", ImGuiTableColumnFlags_WidthStretch, 0.46f);

        // Col 1: Material selector
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##MatSearch", "Filter...", materialSearch_.data(), materialSearch_.size());
        if (ImGui::BeginChild("##MatList", ImVec2(0.0f, 0.0f), kChildBorder)) {
            const std::string needle(materialSearch_.data());
            for (int i = 0; i < static_cast<int>(assets.materials.size()); ++i) {
                const auto& m = assets.materials[static_cast<size_t>(i)];
                if (!containsCaseInsensitive(m.name, needle)) continue;
                const bool sel = (i == selectedMaterialIndex_);
                ImGui::PushID(i);
                const ImVec4 sw(m.baseColor.r, m.baseColor.g, m.baseColor.b, 1.0f);
                ImGui::ColorButton("##sw", sw, ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder, ImVec2(12.0f, 12.0f));
                ImGui::SameLine();
                if (ImGui::Selectable(m.name.c_str(), sel)) {
                    selectedMaterialIndex_ = i;
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();

        // Col 2: Live PBR tuning
        MaterialDesc& mat = assets.materials[static_cast<size_t>(selectedMaterialIndex_)];
        ImGui::TableNextColumn();
        drawSectionHeader(mat.name.c_str());
        bool changed = false;
        changed |= ImGui::ColorEdit4("Base Color", glm::value_ptr(mat.baseColor));
        changed |= ImGui::SliderFloat("Roughness", &mat.roughness, 0.02f, 1.0f, "%.2f");
        changed |= ImGui::SliderFloat("Metallic", &mat.metallic, 0.0f, 1.0f, "%.2f");
        changed |= ImGui::ColorEdit3("Emissive Color", glm::value_ptr(mat.emissiveColor));
        changed |= ImGui::DragFloat("Emissive Int", &mat.emissiveIntensity, 0.25f, 0.0f, 80.0f, "%.2f");
        changed |= ImGui::SliderFloat("Normal Scale", &mat.normalScale, 0.0f, 3.0f, "%.2f");
        changed |= ImGui::SliderFloat("AO Strength", &mat.aoStrength, 0.0f, 2.0f, "%.2f");
        changed |= ImGui::DragFloat("UV Scale", &mat.uvScale, 0.1f, 0.1f, 64.0f, "%.2f");
        changed |= ImGui::Checkbox("Alpha Cutout", &mat.alphaCutout);
        if (mat.alphaCutout) {
            ImGui::SameLine();
            changed |= ImGui::SliderFloat("Cutoff", &mat.alphaCutoff, 0.05f, 0.95f, "%.2f");
        }
        changed |= ImGui::Checkbox("Double Sided", &mat.doubleSided);
        ImGui::SameLine();
        changed |= ImGui::Checkbox("Water", &mat.isWater);
        if (changed) {
            ++assets.version;
        }
        ImGui::Spacing();
        if (ImGui::SmallButton("Reload Shaders##MatEd")) {
            editor.requestReloadShaders = true;
        }

        // Col 3: Visual Node-Channel Graph Preview
        ImGui::TableNextColumn();
        const ImVec2 canvasSize(std::max(180.0f, ImGui::GetContentRegionAvail().x - 4.0f), std::max(120.0f, ImGui::GetContentRegionAvail().y - 4.0f));
        const ImVec2 cMin = ImGui::GetCursorScreenPos();
        const ImVec2 cMax(cMin.x + canvasSize.x, cMin.y + canvasSize.y);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(cMin, cMax, true);
        dl->AddRectFilled(cMin, cMax, toU32(kBgDeepest), 5.0f);

        // Subtle dot grid
        for (float gx = cMin.x + 16.0f; gx < cMax.x; gx += 20.0f) {
            for (float gy = cMin.y + 16.0f; gy < cMax.y; gy += 20.0f) {
                dl->AddCircleFilled(ImVec2(gx, gy), 1.0f, toU32(kBorderSubtle, 0.45f));
            }
        }
        dl->AddRect(cMin, cMax, toU32(kBorderSubtle), 5.0f);

        const float nodeW = std::clamp(canvasSize.x * 0.34f, 108.0f, 165.0f);
        const float masterW = std::clamp(canvasSize.x * 0.36f, 118.0f, 175.0f);
        const float leftX = cMin.x + 14.0f;
        const float masterX = cMax.x - masterW - 14.0f;
        const float nodeH = 30.0f;
        const float gapY = std::max(6.0f, (canvasSize.y - 24.0f - nodeH * 4.0f) / 3.0f);
        const float startY = cMin.y + 12.0f;

        struct NodeSpec {
            const char* title;
            const char* detail;
            ImVec4 color;
        };
        const std::string albLabel = mat.albedoTexture.empty() ? "Factor Color" : mat.albedoTexture;
        const std::string nrmLabel = mat.normalTexture.empty() ? "Flat Normal" : mat.normalTexture;
        const std::string ormLabel = mat.ormTexture.empty() ? "Scalar R/M" : mat.ormTexture;
        const std::string emiLabel = mat.emissiveTexture.empty() ? "Color * Int" : mat.emissiveTexture;

        const NodeSpec inputs[4] = {
            {"Albedo", albLabel.c_str(), ImVec4(mat.baseColor.r, mat.baseColor.g, mat.baseColor.b, 1.0f)},
            {"Normal", nrmLabel.c_str(), kColorBlue},
            {"ORM", ormLabel.c_str(), kColorTeal},
            {"Emissive", emiLabel.c_str(), ImVec4(std::min(1.0f, mat.emissiveColor.r + 0.15f), std::min(1.0f, mat.emissiveColor.g + 0.10f), std::min(1.0f, mat.emissiveColor.b + 0.05f), 1.0f)}
        };

        const float masterH = std::min(canvasSize.y - 22.0f, 146.0f);
        const float masterY = cMin.y + (canvasSize.y - masterH) * 0.5f;
        const ImVec2 mMin(masterX, masterY);
        const ImVec2 mMax(masterX + masterW, masterY + masterH);

        // Draw Bezier wires behind nodes
        for (int i = 0; i < 4; ++i) {
            const float ny = startY + static_cast<float>(i) * (nodeH + gapY);
            const ImVec2 p0(leftX + nodeW, ny + nodeH * 0.5f);
            const ImVec2 p3(masterX, masterY + 34.0f + static_cast<float>(i) * ((masterH - 48.0f) / 3.0f));
            const float cx = (p3.x - p0.x) * 0.5f;
            dl->AddBezierCubic(p0, ImVec2(p0.x + cx, p0.y), ImVec2(p3.x - cx, p3.y), p3, toU32(inputs[i].color, 0.85f), 2.2f);
            dl->AddCircleFilled(p0, 3.5f, toU32(inputs[i].color));
            dl->AddCircleFilled(p3, 3.5f, toU32(inputs[i].color));
        }

        // Draw input nodes
        for (int i = 0; i < 4; ++i) {
            const float ny = startY + static_cast<float>(i) * (nodeH + gapY);
            const ImVec2 nMin(leftX, ny);
            const ImVec2 nMax(leftX + nodeW, ny + nodeH);
            dl->AddRectFilled(nMin, nMax, toU32(kBgElevated, 0.96f), 4.0f);
            dl->AddRectFilled(nMin, ImVec2(nMin.x + 4.0f, nMax.y), toU32(inputs[i].color), 2.0f);
            dl->AddRect(nMin, nMax, toU32(kBorderSubtle), 4.0f);
            dl->AddText(ImVec2(nMin.x + 9.0f, nMin.y + 3.0f), toU32(kTextPrimary), inputs[i].title);
            std::string det = inputs[i].detail;
            if (det.size() > 16) det = det.substr(0, 14) + "..";
            dl->AddText(ImVec2(nMin.x + 9.0f, nMin.y + 16.0f), toU32(kTextMuted), det.c_str());
        }

        // Draw PBR Master node
        dl->AddRectFilled(mMin, mMax, toU32(kBgPanel, 0.98f), 5.0f);
        dl->AddRectFilled(mMin, ImVec2(mMax.x, mMin.y + 22.0f), toU32(kAccentAmber, 0.24f), 5.0f);
        dl->AddRect(mMin, mMax, toU32(kAccentAmber, 0.85f), 5.0f, 0, 1.4f);
        dl->AddText(ImVec2(mMin.x + 8.0f, mMin.y + 4.0f), toU32(kAccentAmberHi), "Helios PBR Master");

        const char* pins[4] = {"Base Color", "Normal", "Rough / Metal", "Emissive"};
        for (int i = 0; i < 4; ++i) {
            const float py = masterY + 34.0f + static_cast<float>(i) * ((masterH - 48.0f) / 3.0f);
            dl->AddText(ImVec2(mMin.x + 10.0f, py - 7.0f), toU32(kTextPrimary, 0.88f), pins[i]);
        }

        // Roughness/Metallic mini bar at bottom right of master node
        const float swW = std::max(20.0f, masterW - 18.0f);
        const ImVec2 barMin(mMin.x + 9.0f, mMax.y - 12.0f);
        dl->AddRectFilled(barMin, ImVec2(barMin.x + swW, barMin.y + 6.0f), toU32(kBgDeepest), 3.0f);
        dl->AddRectFilled(barMin, ImVec2(barMin.x + swW * std::clamp(mat.roughness, 0.0f, 1.0f), barMin.y + 3.0f), toU32(kColorTeal), 2.0f);
        dl->AddRectFilled(ImVec2(barMin.x, barMin.y + 3.0f), ImVec2(barMin.x + swW * std::clamp(mat.metallic, 0.0f, 1.0f), barMin.y + 6.0f), toU32(kAccentAmber), 2.0f);

        dl->PopClipRect();
        ImGui::Dummy(canvasSize);

        ImGui::EndTable();
    }

    ImGui::End();
}

// -----------------------------------------------------------------------------
// Sequencer / Timeline (Bottom Tab: Sun & Entity Keyframe Tracks)
// -----------------------------------------------------------------------------
void EditorUI::evaluateSequencer(Registry& registry, RenderSettings& settings) {
    if (!sunKeys_.empty()) {
        std::sort(sunKeys_.begin(), sunKeys_.end(), [](const SunKeyframe& a, const SunKeyframe& b) { return a.time < b.time; });
        if (seqTime_ <= sunKeys_.front().time) {
            settings.timeOfDay = sunKeys_.front().timeOfDay;
        } else if (seqTime_ >= sunKeys_.back().time) {
            settings.timeOfDay = sunKeys_.back().timeOfDay;
        } else {
            for (size_t i = 1; i < sunKeys_.size(); ++i) {
                if (seqTime_ <= sunKeys_[i].time) {
                    const float span = std::max(0.0001f, sunKeys_[i].time - sunKeys_[i - 1].time);
                    const float t = (seqTime_ - sunKeys_[i - 1].time) / span;
                    settings.timeOfDay = sunKeys_[i - 1].timeOfDay + (sunKeys_[i].timeOfDay - sunKeys_[i - 1].timeOfDay) * t;
                    break;
                }
            }
        }
    }

    if (seqEntity_ != kInvalidEntity && registry.isAlive(seqEntity_) && !entityKeys_.empty()) {
        if (auto* tr = registry.tryGet<TransformComponent>(seqEntity_)) {
            std::sort(entityKeys_.begin(), entityKeys_.end(), [](const TransformKeyframe& a, const TransformKeyframe& b) { return a.time < b.time; });
            if (seqTime_ <= entityKeys_.front().time) {
                tr->position = entityKeys_.front().position;
                tr->rotation = entityKeys_.front().rotation;
                tr->scale = entityKeys_.front().scale;
            } else if (seqTime_ >= entityKeys_.back().time) {
                tr->position = entityKeys_.back().position;
                tr->rotation = entityKeys_.back().rotation;
                tr->scale = entityKeys_.back().scale;
            } else {
                for (size_t i = 1; i < entityKeys_.size(); ++i) {
                    if (seqTime_ <= entityKeys_[i].time) {
                        const float span = std::max(0.0001f, entityKeys_[i].time - entityKeys_[i - 1].time);
                        const float t = (seqTime_ - entityKeys_[i - 1].time) / span;
                        tr->position = glm::mix(entityKeys_[i - 1].position, entityKeys_[i].position, t);
                        tr->rotation = safeNormalizeQuat(glm::slerp(
                            safeNormalizeQuat(entityKeys_[i - 1].rotation),
                            safeNormalizeQuat(entityKeys_[i].rotation),
                            t));
                        tr->scale = glm::mix(entityKeys_[i - 1].scale, entityKeys_[i].scale, t);
                        break;
                    }
                }
            }
            tr->dirty = true;
            registry.updateHierarchy();
        }
    }
}

void EditorUI::drawSequencerPanel(Registry& registry, RenderSettings& settings, EditorState& editor) {
    ImGui::Begin("Sequencer");

    if (!std::isfinite(seqDuration_) || seqDuration_ < 0.1f) {
        seqDuration_ = 20.0f;
    }
    seqTime_ = std::clamp(std::isfinite(seqTime_) ? seqTime_ : 0.0f, 0.0f, seqDuration_);

    if (seqPlaying_) {
        seqTime_ += ImGui::GetIO().DeltaTime * seqSpeed_;
        if (seqTime_ > seqDuration_) {
            if (seqLoop_) seqTime_ = std::fmod(seqTime_, std::max(0.1f, seqDuration_));
            else { seqTime_ = seqDuration_; seqPlaying_ = false; }
        }
        evaluateSequencer(registry, settings);
    }

    // Controls bar
    if (ImGui::Button(seqPlaying_ ? "Pause" : "Play")) seqPlaying_ = !seqPlaying_;
    ImGui::SameLine();
    if (ImGui::Button("Stop")) { seqPlaying_ = false; seqTime_ = 0.0f; evaluateSequencer(registry, settings); }
    ImGui::SameLine();
    ImGui::Checkbox("Loop", &seqLoop_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70.0f);
    ImGui::DragFloat("Dur", &seqDuration_, 0.5f, 1.0f, 300.0f, "%.1fs");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(65.0f);
    ImGui::SliderFloat("Spd", &seqSpeed_, 0.1f, 4.0f, "%.1fx");
    ImGui::SameLine();
    if (ImGui::Button("+ Sun Key")) {
        sunKeys_.push_back({seqTime_, settings.timeOfDay});
    }
    ImGui::SameLine();
    const bool hasEnt = editor.selectedEntity != kInvalidEntity && registry.isAlive(editor.selectedEntity) && registry.has<TransformComponent>(editor.selectedEntity);
    ImGui::BeginDisabled(!hasEnt);
    if (ImGui::Button("+ Ent Key")) {
        if (seqEntity_ != editor.selectedEntity) {
            seqEntity_ = editor.selectedEntity;
            entityKeys_.clear();
        }
        const auto& tr = registry.get<TransformComponent>(seqEntity_);
        entityKeys_.push_back({seqTime_, tr.position, tr.rotation, tr.scale});
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Clear Keys")) {
        sunKeys_.clear();
        entityKeys_.clear();
        seqEntity_ = kInvalidEntity;
    }
    ImGui::SameLine();
    ImGui::TextColored(kAccentAmberHi, "t = %.2fs", seqTime_);

    // Timeline canvas
    const ImVec2 tlSize(std::max(180.0f, ImGui::GetContentRegionAvail().x - 4.0f), std::max(72.0f, ImGui::GetContentRegionAvail().y - 6.0f));
    const ImVec2 tMin = ImGui::GetCursorScreenPos();
    const ImVec2 tMax(tMin.x + tlSize.x, tMin.y + tlSize.y);
    ImGui::InvisibleButton("##TimelineScrub", tlSize);
    const float labelW = 148.0f;
    const float trackX0 = tMin.x + labelW;
    const float trackW = std::max(40.0f, tlSize.x - labelW - 10.0f);
    if (ImGui::IsItemActive() || (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))) {
        const float mx = ImGui::GetMousePos().x;
        const float norm = std::clamp((mx - trackX0) / trackW, 0.0f, 1.0f);
        seqTime_ = norm * seqDuration_;
        evaluateSequencer(registry, settings);
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(tMin, tMax, toU32(kBgDeepest), 4.0f);
    dl->AddRect(tMin, tMax, toU32(kBorderSubtle), 4.0f);

    // Ruler
    const float rulerH = 22.0f;
    dl->AddRectFilled(tMin, ImVec2(tMax.x, tMin.y + rulerH), toU32(kBgPanel), 4.0f);
    const int tickCount = 8;
    for (int i = 0; i <= tickCount; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(tickCount);
        const float tx = trackX0 + u * trackW;
        dl->AddLine(ImVec2(tx, tMin.y + 12.0f), ImVec2(tx, tMax.y), toU32(kBorderSubtle, 0.40f));
        char tb[16];
        std::snprintf(tb, sizeof(tb), "%.1fs", u * seqDuration_);
        dl->AddText(ImVec2(tx + 3.0f, tMin.y + 3.0f), toU32(kTextMuted), tb);
    }

    auto drawTrack = [&](int row, const char* label, const ImVec4& col) -> float {
        const float y0 = tMin.y + rulerH + 6.0f + static_cast<float>(row) * 28.0f;
        const float yMid = y0 + 12.0f;
        dl->AddRectFilled(ImVec2(tMin.x + 2.0f, y0), ImVec2(tMax.x - 2.0f, y0 + 24.0f), toU32(kBgElevated, 0.55f), 3.0f);
        dl->AddText(ImVec2(tMin.x + 10.0f, yMid - 7.0f), toU32(col), label);
        return yMid;
    };

    const float sunY = drawTrack(0, "Sun Time-of-Day", kAccentAmber);
    std::string entTrackName = "Entity Transform";
    if (seqEntity_ != kInvalidEntity && registry.isAlive(seqEntity_)) {
        entTrackName = registry.getName(seqEntity_);
        if (entTrackName.size() > 16) entTrackName = entTrackName.substr(0, 14) + "..";
    }
    const float entY = drawTrack(1, entTrackName.c_str(), kColorTeal);

    auto drawDiamond = [&](float cx, float cy, const ImVec4& col) {
        const float r = 5.5f;
        ImVec2 pts[4] = {ImVec2(cx, cy - r), ImVec2(cx + r, cy), ImVec2(cx, cy + r), ImVec2(cx - r, cy)};
        dl->AddConvexPolyFilled(pts, 4, toU32(col));
        dl->AddPolyline(pts, 4, toU32(kTextPrimary, 0.7f), ImDrawFlags_Closed, 1.0f);
    };

    const float dur = std::max(0.1f, seqDuration_);
    for (const auto& k : sunKeys_) {
        drawDiamond(trackX0 + std::clamp(k.time / dur, 0.0f, 1.0f) * trackW, sunY, kAccentAmber);
    }
    for (const auto& k : entityKeys_) {
        drawDiamond(trackX0 + std::clamp(k.time / dur, 0.0f, 1.0f) * trackW, entY, kColorTeal);
    }

    // Playhead
    const float phX = trackX0 + std::clamp(seqTime_ / dur, 0.0f, 1.0f) * trackW;
    dl->AddLine(ImVec2(phX, tMin.y), ImVec2(phX, tMax.y), toU32(kAccentAmberHi), 2.0f);
    dl->AddTriangleFilled(ImVec2(phX - 5.0f, tMin.y), ImVec2(phX + 5.0f, tMin.y), ImVec2(phX, tMin.y + 8.0f), toU32(kAccentAmberHi));

    ImGui::End();
}

// -----------------------------------------------------------------------------
// GPU Profiler (Bottom Tab)
// -----------------------------------------------------------------------------
void EditorUI::recordProfilerSample(const FrameStats& stats) {
    if (stats.frameTimeMs <= 0.0f && stats.fps <= 0.0f) return;
    frameTimeHistory_[profilerCursor_] = stats.frameTimeMs;
    gpuTimeHistory_[profilerCursor_] = stats.gpuTimeMs;
    cpuTimeHistory_[profilerCursor_] = stats.cpuTimeMs;
    profilerCursor_ = (profilerCursor_ + 1) % kProfilerHistory;
    if (profilerCount_ < kProfilerHistory) ++profilerCount_;

    float peak = 16.67f;
    for (size_t i = 0; i < profilerCount_; ++i) {
        peak = std::max(peak, frameTimeHistory_[i]);
        peak = std::max(peak, gpuTimeHistory_[i]);
    }
    profilerPeakMs_ = std::max(10.0f, peak * 1.15f);
}

void EditorUI::drawProfilerPanel(const FrameStats& stats, const Registry& registry) {
    ImGui::Begin("GPU Profiler");

    // Top KPI card strip
    const uint32_t entityCount = stats.entityCount > 0 ? stats.entityCount : static_cast<uint32_t>(registry.entityCount());
    const ImVec4 fpsColor = stats.fps >= 58.0f ? kColorGreen : (stats.fps >= 30.0f ? kAccentAmber : kColorRed);

    int kpiIdx = 0;
    const float kpiW = 128.0f;
    const float kpiStep = kpiW + 7.0f;
    const int kpisPerRow = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x / kpiStep));
    auto drawKpi = [&](const char* label, const char* value, const ImVec4& accent) {
        if (kpiIdx > 0 && (kpiIdx % kpisPerRow) != 0) {
            ImGui::SameLine();
        }
        ImGui::BeginGroup();
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const ImVec2 size(kpiW, 42.0f);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), toU32(kBgElevated), 4.0f);
        dl->AddRectFilled(pos, ImVec2(pos.x + 3.0f, pos.y + size.y), toU32(accent), 2.0f);
        dl->PushClipRect(ImVec2(pos.x + 8.0f, pos.y), ImVec2(pos.x + size.x - 4.0f, pos.y + size.y), true);
        dl->AddText(ImVec2(pos.x + 10.0f, pos.y + 5.0f), toU32(kTextMuted), label);
        dl->AddText(ImVec2(pos.x + 10.0f, pos.y + 21.0f), toU32(kTextPrimary), value);
        dl->PopClipRect();
        ImGui::Dummy(size);
        ImGui::EndGroup();
        ++kpiIdx;
    };

    char bFps[32], bCpu[32], bGpu[32], bDraws[32], bTris[32], bEnt[32], bVram[32], bRes[48];
    char bRt[32], bMeshlet[32], bFroxel[32], bFol[32], bSkin[32];
    std::snprintf(bFps, sizeof(bFps), "%.1f (%.1fms)", stats.fps, stats.frameTimeMs);
    std::snprintf(bGpu, sizeof(bGpu), "%.2f ms", stats.gpuTimeMs);
    std::snprintf(bCpu, sizeof(bCpu), "%.2f ms", stats.cpuTimeMs);
    std::snprintf(bDraws, sizeof(bDraws), "%u (%u cull)", stats.drawCalls, stats.culledDrawCalls);
    std::snprintf(bTris, sizeof(bTris), "%s", formatCount(stats.triangleCount).c_str());
    std::snprintf(bEnt, sizeof(bEnt), "%u", entityCount);
    std::snprintf(bVram, sizeof(bVram), "%.0f MB", stats.vramUsedMB);
    std::snprintf(bRes, sizeof(bRes), "%ux%u->%up", stats.renderWidth, stats.renderHeight, stats.outputHeight);
    std::snprintf(bRt, sizeof(bRt), "%uB / %uT", stats.blasCount, stats.tlasInstances);
    const int cullPct = (stats.clusterCount > 0)
        ? static_cast<int>(std::round((static_cast<double>(stats.culledClusters) / static_cast<double>(stats.clusterCount)) * 100.0))
        : 0;
    std::snprintf(bMeshlet, sizeof(bMeshlet), "%u (%d%%)", stats.clusterCount, cullPct);
    std::snprintf(bFroxel, sizeof(bFroxel), "3456 (16x9x24)");
    std::snprintf(bFol, sizeof(bFol), "%s", formatCount(stats.foliageInstances).c_str());
    std::snprintf(bSkin, sizeof(bSkin), "%u", stats.skinnedEntities);

    drawKpi("FPS / FRAME", bFps, fpsColor);
    drawKpi("GPU TIME", bGpu, kAccentAmber);
    drawKpi("CPU TIME", bCpu, kColorBlue);
    drawKpi("DRAWS", bDraws, kColorTeal);
    drawKpi("TRIANGLES", bTris, kColorPurple);
    drawKpi("ENTITIES", bEnt, kTextMuted);
    drawKpi("VRAM", bVram, kAccentAmber);
    drawKpi("RENDER->OUT", bRes, kColorBlue);
    drawKpi("RT BLAS/TLAS", bRt, stats.rtEnabled ? kAccentAmber : kTextMuted);
    drawKpi("MESHLETS / CULL", bMeshlet, kColorTeal);
    drawKpi("LIGHT CLUSTERS", bFroxel, kColorBlue);
    drawKpi("FOLIAGE INST", bFol, kColorGreen);
    drawKpi("SKINNED", bSkin, kColorPurple);

    if (ImGui::BeginTable("##ProfilerSplit", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Graph", ImGuiTableColumnFlags_WidthStretch, 0.52f);
        ImGui::TableSetupColumn("Passes", ImGuiTableColumnFlags_WidthStretch, 0.48f);

        // Left: Custom Sparkline Frame-Time Graph with 60/120 FPS lines
        ImGui::TableNextColumn();
        drawSectionHeader("FRAME TIME HISTORY (ms)");
        const ImVec2 graphSize(std::max(120.0f, ImGui::GetContentRegionAvail().x - 4.0f), std::max(72.0f, ImGui::GetContentRegionAvail().y - 10.0f));
        const ImVec2 gMin = ImGui::GetCursorScreenPos();
        const ImVec2 gMax(gMin.x + graphSize.x, gMin.y + graphSize.y);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(gMin, gMax, toU32(kBgDeepest), 4.0f);
        dl->AddRect(gMin, gMax, toU32(kBorderSubtle), 4.0f);

        const auto yForMs = [&](float ms) -> float {
            const float norm = std::clamp(ms / profilerPeakMs_, 0.0f, 1.0f);
            return gMax.y - 4.0f - norm * (graphSize.y - 10.0f);
        };

        // 16.67ms (60 FPS) and 8.33ms (120 FPS) guide lines
        if (profilerPeakMs_ >= 8.33f) {
            const float y120 = yForMs(8.33f);
            dl->AddLine(ImVec2(gMin.x + 2.0f, y120), ImVec2(gMax.x - 2.0f, y120), toU32(kColorGreen, 0.35f), 1.0f);
            dl->AddText(ImVec2(gMin.x + 6.0f, y120 - 13.0f), toU32(kColorGreen, 0.70f), "120 FPS (8.3ms)");
        }
        if (profilerPeakMs_ >= 16.67f) {
            const float y60 = yForMs(16.67f);
            dl->AddLine(ImVec2(gMin.x + 2.0f, y60), ImVec2(gMax.x - 2.0f, y60), toU32(kAccentAmber, 0.38f), 1.0f);
            dl->AddText(ImVec2(gMin.x + 6.0f, y60 - 13.0f), toU32(kAccentAmber, 0.75f), "60 FPS (16.7ms)");
        }

        if (profilerCount_ >= 2) {
            const float dx = (graphSize.x - 8.0f) / static_cast<float>(kProfilerHistory - 1);
            const size_t start = (profilerCursor_ + kProfilerHistory - profilerCount_) % kProfilerHistory;
            for (size_t i = 1; i < profilerCount_; ++i) {
                const size_t prevIdx = (start + i - 1) % kProfilerHistory;
                const size_t currIdx = (start + i) % kProfilerHistory;
                const float x0 = gMin.x + 4.0f + static_cast<float>(kProfilerHistory - profilerCount_ + i - 1) * dx;
                const float x1 = x0 + dx;

                // Total frame line (subtle blue)
                dl->AddLine(
                    ImVec2(x0, yForMs(frameTimeHistory_[prevIdx])),
                    ImVec2(x1, yForMs(frameTimeHistory_[currIdx])),
                    toU32(kColorBlue, 0.75f), 1.4f);

                // GPU time line (bright amber)
                dl->AddLine(
                    ImVec2(x0, yForMs(gpuTimeHistory_[prevIdx])),
                    ImVec2(x1, yForMs(gpuTimeHistory_[currIdx])),
                    toU32(kAccentAmber, 0.95f), 1.8f);
            }
        }
        ImGui::Dummy(graphSize);

        // Right: Per-pass horizontal bar breakdown
        ImGui::TableNextColumn();
        drawSectionHeader("GPU PASS BREAKDOWN");
        if (stats.passTimingsMs.empty()) {
            ImGui::TextColored(kTextMuted, "Waiting for GPU timestamp queries...");
        } else {
            float totalPassMs = 0.0f;
            float maxPassMs = 0.001f;
            for (const auto& [passName, ms] : stats.passTimingsMs) {
                totalPassMs += ms;
                maxPassMs = std::max(maxPassMs, ms);
            }
            const float denom = std::max(totalPassMs, 0.001f);
            const ImVec4 passPalette[5] = {kAccentAmber, kColorTeal, kColorBlue, kColorPurple, kColorGreen};

            if (ImGui::BeginChild("##PassBars", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
                const float barMaxW = std::max(60.0f, ImGui::GetContentRegionAvail().x - 190.0f);
                for (size_t i = 0; i < stats.passTimingsMs.size(); ++i) {
                    const auto& [passName, ms] = stats.passTimingsMs[i];
                    const float pct = (ms / denom) * 100.0f;
                    const float barFrac = std::clamp(ms / maxPassMs, 0.0f, 1.0f);
                    const ImVec4 col = passPalette[i % 5];

                    const ImVec2 rowPos = ImGui::GetCursorScreenPos();
                    const float rowH = 18.0f;
                    ImDrawList* pdl = ImGui::GetWindowDrawList();
                    pdl->AddText(ImVec2(rowPos.x, rowPos.y + 1.0f), toU32(kTextPrimary, 0.90f), passName.c_str());

                    const float bx = rowPos.x + 128.0f;
                    const ImVec2 bMin(bx, rowPos.y + 3.0f);
                    const ImVec2 bMax(bx + barMaxW, rowPos.y + rowH - 3.0f);
                    pdl->AddRectFilled(bMin, bMax, toU32(kBgDeepest), 3.0f);
                    pdl->AddRectFilled(bMin, ImVec2(bx + std::max(2.0f, barMaxW * barFrac), bMax.y), toU32(col, 0.88f), 3.0f);

                    char valBuf[32];
                    std::snprintf(valBuf, sizeof(valBuf), "%.2fms %2.0f%%", ms, pct);
                    pdl->AddText(ImVec2(bx + barMaxW + 8.0f, rowPos.y + 1.0f), toU32(kTextMuted), valBuf);

                    ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, rowH));
                }
            }
            ImGui::EndChild();
        }

        ImGui::EndTable();
    }

    ImGui::End();
}

// -----------------------------------------------------------------------------
// Console Log (Bottom Tab)
// -----------------------------------------------------------------------------
void EditorUI::drawConsolePanel() {
    ImGui::Begin("Console Log");

    const std::vector<LogEntry> entries = Log::snapshot();
    size_t countInfo = 0, countWarn = 0, countErr = 0, countTrace = 0;
    for (const auto& e : entries) {
        switch (e.level) {
            case LogLevel::Trace: ++countTrace; break;
            case LogLevel::Info: ++countInfo; break;
            case LogLevel::Warn: ++countWarn; break;
            case LogLevel::Error: ++countErr; break;
        }
    }

    auto togglePill = [](const char* label, bool& flag, const ImVec4& col) {
        ImGui::PushStyleColor(ImGuiCol_Button, flag ? ImVec4(col.x * 0.25f, col.y * 0.25f, col.z * 0.25f, 1.0f) : kBgElevated);
        ImGui::PushStyleColor(ImGuiCol_Text, flag ? col : kTextMuted);
        if (ImGui::Button(label)) flag = !flag;
        ImGui::PopStyleColor(2);
        ImGui::SameLine();
    };

    char bInfo[32], bWarn[32], bErr[32], bTrace[32];
    std::snprintf(bInfo, sizeof(bInfo), "Info (%zu)", countInfo);
    std::snprintf(bWarn, sizeof(bWarn), "Warn (%zu)", countWarn);
    std::snprintf(bErr, sizeof(bErr), "Error (%zu)", countErr);
    std::snprintf(bTrace, sizeof(bTrace), "Trace (%zu)", countTrace);

    togglePill(bInfo, logShowInfo_, kColorBlue);
    togglePill(bWarn, logShowWarn_, kAccentAmber);
    togglePill(bErr, logShowError_, kColorRed);
    togglePill(bTrace, logShowTrace_, kTextMuted);

    ImGui::SetNextItemWidth(std::max(90.0f, ImGui::GetContentRegionAvail().x - 165.0f));
    ImGui::InputTextWithHint("##LogFilter", "Filter logs...", logSearch_.data(), logSearch_.size());
    ImGui::SameLine();
    ImGui::Checkbox("Auto", &logAutoScroll_);
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        Log::clear();
        lastLogCount_ = 0;
    }

    ImGui::Separator();

    // Filter entries into index list so ImGuiListClipper stays fast
    const std::string needle(logSearch_.data());
    std::vector<size_t> filtered;
    filtered.reserve(entries.size());
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        if (e.level == LogLevel::Trace && !logShowTrace_) continue;
        if (e.level == LogLevel::Info && !logShowInfo_) continue;
        if (e.level == LogLevel::Warn && !logShowWarn_) continue;
        if (e.level == LogLevel::Error && !logShowError_) continue;
        if (!needle.empty() && !containsCaseInsensitive(e.message, needle) && !containsCaseInsensitive(e.category, needle)) continue;
        filtered.push_back(i);
    }

    if (ImGui::BeginChild("##ConsoleScroll", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar)) {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(filtered.size()));
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const LogEntry& e = entries[filtered[row]];
                const char* lvlText = "INFO";
                ImVec4 lvlCol = kColorBlue;
                switch (e.level) {
                    case LogLevel::Trace: lvlText = "TRC"; lvlCol = kTextMuted; break;
                    case LogLevel::Info: lvlText = "INF"; lvlCol = kColorBlue; break;
                    case LogLevel::Warn: lvlText = "WRN"; lvlCol = kAccentAmber; break;
                    case LogLevel::Error: lvlText = "ERR"; lvlCol = kColorRed; break;
                }
                const std::string ts = formatTimestamp(e.timestampSec);
                ImGui::PushID(row);
                drawPillBadge(lvlText, ImVec4(lvlCol.x * 0.22f, lvlCol.y * 0.22f, lvlCol.z * 0.22f, 0.9f), lvlCol, ImVec2(5.0f, 1.0f));
                ImGui::SameLine();
                ImGui::TextColored(kTextMuted, "[%s] [%s]", ts.c_str(), e.category.c_str());
                ImGui::SameLine();
                ImGui::TextColored(e.level == LogLevel::Error ? kColorRed : (e.level == LogLevel::Warn ? kAccentAmberHi : kTextPrimary), "%s", e.message.c_str());
                ImGui::PopID();
            }
        }
        if (logAutoScroll_ && entries.size() != lastLogCount_) {
            ImGui::SetScrollHereY(1.0f);
        }
        lastLogCount_ = entries.size();
    }
    ImGui::EndChild();

    ImGui::End();
}

// -----------------------------------------------------------------------------
// Script Debugger (Bottom Tab: Breakpoints, Call Stack, Variables, Errors)
// -----------------------------------------------------------------------------
void EditorUI::drawDebuggerPanel(EditorState& editor) {
    ImGui::Begin("Script Debugger");
    auto& dbg = editor.scriptDebugger;
    const bool paused = dbg.paused;
    if (!paused) debugSelectedFrame_ = 0;

    // --- Status + transport header ---
    const char* statusText = "STOPPED";
    ImVec4 statusCol = kTextMuted;
    if (paused) {
        statusText = "PAUSED";
        statusCol = kAccentAmber;
    } else if (!dbg.active) {
        statusText = "INACTIVE";
        statusCol = kTextMuted;
    } else if (editor.isPlaying) {
        statusText = "RUNNING";
        statusCol = kColorGreen;
    }
    const ImVec4 statusBg(statusCol.x * 0.20f, statusCol.y * 0.20f, statusCol.z * 0.20f, 0.95f);
    drawPillBadge(statusText, statusBg, statusCol, ImVec2(8.0f, 2.5f));
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (paused) {
        if (!dbg.pausedScript.empty()) {
            ImGui::TextColored(kAccentAmberHi, "%s:%d", dbg.pausedScript.c_str(), dbg.pausedLine);
            if (!dbg.pausedFunction.empty()) {
                ImGui::SameLine();
                ImGui::TextColored(kTextMuted, "in %s()", dbg.pausedFunction.c_str());
            }
        } else {
            ImGui::TextColored(kTextMuted, "Script execution suspended");
        }
        ImGui::SameLine();
        ImGui::TextColored(kTextMuted, "  |  BP hits %u", dbg.breakpointHits);
    } else if (editor.isPlaying) {
        ImGui::TextColored(kTextMuted, "Scripts running  |  BP hits %u", dbg.breakpointHits);
    } else {
        ImGui::TextColored(kTextMuted, "Press F5 to enter Play mode. Breakpoints trigger while scripts run.");
    }

    auto drawAction = [&](const char* label, const char* tip, bool enabled, bool accent, auto&& fn) {
        if (!enabled) ImGui::BeginDisabled();
        if (accent) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.898f, 0.663f, 0.231f, 0.24f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.898f, 0.663f, 0.231f, 0.36f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.898f, 0.663f, 0.231f, 0.46f));
            ImGui::PushStyleColor(ImGuiCol_Text, kAccentAmberHi);
        }
        if (ImGui::Button(label, ImVec2(0.0f, 25.0f))) fn();
        if (accent) ImGui::PopStyleColor(4);
        if (enabled && tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
        if (!enabled) ImGui::EndDisabled();
    };

    if (paused) {
        drawAction("Continue  F6", "Resume execution until the next breakpoint", true, true, [&] { dbg.requestContinue = true; });
        ImGui::SameLine();
        drawAction("Step Into  F7", "Step into the next function call", true, false, [&] { dbg.requestStepInto = true; });
        ImGui::SameLine();
        drawAction("Step Over  F8", "Step to the next line in this frame (or its caller)", true, false, [&] { dbg.requestStepOver = true; });
        ImGui::SameLine();
        drawAction("Step Out  Shift+F8", "Run until the current function returns", true, false, [&] { dbg.requestStepOut = true; });
        ImGui::SameLine();
        drawAction("Abort", "Abort the paused script and reset debugger frame work", true, false, [&] { dbg.requestAbort = true; });

        if (!dbg.pausedScript.empty() && dbg.pausedLine > 0) {
            ImGui::SameLine();
            bool hasBreakpoint = false;
            for (const auto& bp : dbg.breakpoints) {
                if (bp.line == dbg.pausedLine && sameScriptFile(bp.script, dbg.pausedScript)) {
                    hasBreakpoint = true;
                    break;
                }
            }
            if (ImGui::Button(hasBreakpoint ? "Remove Breakpoint  F9" : "Add Breakpoint  F9", ImVec2(0.0f, 25.0f))) {
                if (hasBreakpoint) {
                    for (size_t i = 0; i < dbg.breakpoints.size(); ++i) {
                        const auto& bp = dbg.breakpoints[i];
                        if (bp.line == dbg.pausedLine && sameScriptFile(bp.script, dbg.pausedScript)) {
                            dbg.breakpoints.erase(dbg.breakpoints.begin() + static_cast<std::ptrdiff_t>(i));
                            break;
                        }
                    }
                    editor.statusMessage = "Breakpoint removed at " + dbg.pausedScript + ":" + std::to_string(dbg.pausedLine);
                } else {
                    dbg.breakpoints.push_back(ScriptBreakpoint{dbg.pausedScript, dbg.pausedLine, true, false});
                    editor.statusMessage = "Breakpoint added at " + dbg.pausedScript + ":" + std::to_string(dbg.pausedLine);
                }
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toggle a breakpoint at the paused line (F9)");
        }
    } else {
        drawAction("Pause  F6", "Request a pause on the next executed script instruction", editor.isPlaying && dbg.active, false, [&] { dbg.requestPause = true; });
        if (editor.isPlaying && dbg.active) {
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(kTextMuted, "Set breakpoints below; F9 while paused toggles the paused line.");
        }
    }

    // --- Body: 4 resizable columns ---
    const float bodyH = std::max(110.0f, ImGui::GetContentRegionAvail().y - 4.0f);
    const float colH = std::max(60.0f, bodyH - 32.0f);
    ImGuiTableFlags tableFlags = ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV;
    if (ImGui::BeginTable("##DebuggerColumns", 4, tableFlags, ImVec2(0.0f, bodyH))) {
        ImGui::TableSetupColumn("Breakpoints", ImGuiTableColumnFlags_WidthStretch, 0.29f);
        ImGui::TableSetupColumn("Call Stack", ImGuiTableColumnFlags_WidthStretch, 0.22f);
        ImGui::TableSetupColumn("Variables", ImGuiTableColumnFlags_WidthStretch, 0.27f);
        ImGui::TableSetupColumn("Errors & Scripts", ImGuiTableColumnFlags_WidthStretch, 0.22f);
        ImGui::TableHeadersRow();

        // Column 1: Breakpoints editor + list
        ImGui::TableNextColumn();
        if (ImGui::BeginChild("##DbgColBreakpoints", ImVec2(0.0f, colH), false)) {
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint("##BpScript", "Script path or file name (e.g. spin.luau)",
                debugBreakpointScriptBuf_.data(), debugBreakpointScriptBuf_.size());
            ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x - 72.0f));
            if (ImGui::InputInt("##BpLine", &debugBreakpointLine_, 0, 0)) {
                debugBreakpointLine_ = std::max(1, debugBreakpointLine_);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Line number (1-based)");
            ImGui::SameLine();
            if (ImGui::Button("Add", ImVec2(56.0f, 0.0f))) {
                const std::string script = normalizeScriptPath(debugBreakpointScriptBuf_.data());
                const int line = std::max(1, debugBreakpointLine_);
                if (!script.empty()) {
                    bool exists = false;
                    for (auto& bp : dbg.breakpoints) {
                        if (bp.line == line && sameScriptFile(bp.script, script)) {
                            bp.enabled = true;
                            exists = true;
                            break;
                        }
                    }
                    if (!exists) dbg.breakpoints.push_back(ScriptBreakpoint{script, line, true, false});
                    editor.statusMessage = "Breakpoint set: " + script + ":" + std::to_string(line);
                }
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add breakpoint to the list");
            ImGui::Spacing();
            if (ImGui::BeginChild("##BpList", ImVec2(0.0f, 0.0f), kChildBorder)) {
                if (dbg.breakpoints.empty()) {
                    ImGui::TextColored(kTextMuted, "No breakpoints.\nEnter a script and line above, or press F9 while paused.");
                } else {
                    for (size_t i = 0; i < dbg.breakpoints.size(); ) {
                        ImGui::PushID(static_cast<int>(i));
                        auto& bp = dbg.breakpoints[i];
                        ImGui::Checkbox("##BpEnabled", &bp.enabled);
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Enable / disable breakpoint");
                        ImGui::SameLine();
                        if (ImGui::SmallButton("x")) {
                            dbg.breakpoints.erase(dbg.breakpoints.begin() + static_cast<std::ptrdiff_t>(i));
                            ImGui::PopID();
                            continue;
                        }
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove breakpoint");
                        ImGui::SameLine();
                        const char* tag = !bp.enabled ? "off" : (bp.verified ? "ok" : "?");
                        const ImVec4 tagCol = !bp.enabled ? kTextMuted : (bp.verified ? kColorGreen : kAccentAmber);
                        ImGui::TextColored(tagCol, "[%s]", tag);
                        ImGui::SameLine();
                        const std::string label = bp.script + ":" + std::to_string(bp.line);
                        if (ImGui::Selectable(label.c_str(), false)) {
                            copyToBuffer(debugBreakpointScriptBuf_.data(), debugBreakpointScriptBuf_.size(), bp.script);
                            debugBreakpointLine_ = bp.line;
                        }
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nClick to edit script and line.", label.c_str());
                        ImGui::PopID();
                        ++i;
                    }
                }
            }
            ImGui::EndChild();
        }
        ImGui::EndChild();

        // Column 2: Call stack
        ImGui::TableNextColumn();
        if (ImGui::BeginChild("##DbgColStack", ImVec2(0.0f, colH), false)) {
            if (!paused || dbg.callStack.empty()) {
                ImGui::TextColored(kTextMuted, "%s", paused ? "No Lua frames." : "Not paused.");
            } else {
                debugSelectedFrame_ = std::clamp(debugSelectedFrame_, 0, static_cast<int>(dbg.callStack.size()) - 1);
                for (int i = 0; i < static_cast<int>(dbg.callStack.size()); ++i) {
                    const auto& frame = dbg.callStack[static_cast<size_t>(i)];
                    ImGui::PushID(i);
                    const std::string file = fs::path(frame.script).filename().string();
                    const std::string funcName = frame.function.empty() ? std::string("<chunk>") : frame.function;
                    const std::string fileLabel = file.empty() ? std::string("<native>") : file;
                    const std::string label = funcName + "()  " + fileLabel + ":" + std::to_string(frame.line);
                    if (ImGui::Selectable(label.c_str(), i == debugSelectedFrame_, ImGuiSelectableFlags_SpanAvailWidth)) {
                        debugSelectedFrame_ = i;
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("%s()\n%s:%d%s", funcName.c_str(), frame.script.c_str(), frame.line, frame.isNative ? " (native)" : "");
                    }
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();

        // Column 3: Locals & upvalues for selected frame
        ImGui::TableNextColumn();
        if (ImGui::BeginChild("##DbgColVars", ImVec2(0.0f, colH), false)) {
            if (!paused || dbg.callStack.empty()) {
                ImGui::TextColored(kTextMuted, "No paused frame.");
            } else {
                debugSelectedFrame_ = std::clamp(debugSelectedFrame_, 0, static_cast<int>(dbg.callStack.size()) - 1);
                const auto& frame = dbg.callStack[static_cast<size_t>(debugSelectedFrame_)];
                ImGui::TextColored(kTextMuted, "%s  |  %s:%d",
                    frame.function.empty() ? "<chunk>" : frame.function.c_str(),
                    fs::path(frame.script).filename().string().c_str(), frame.line);
                auto drawValues = [](const char* title, const std::vector<ScriptDebugValue>& values) {
                    ImGui::Spacing();
                    ImGui::TextColored(kColorBlue, "%s (%zu)", title, values.size());
                    if (values.empty()) {
                        ImGui::TextColored(kTextMuted, "  (none)");
                        return;
                    }
                    for (size_t i = 0; i < values.size(); ++i) {
                        const auto& v = values[i];
                        ImGui::PushID(static_cast<int>(i));
                        ImGui::TextColored(kAccentAmberHi, "  %s", v.name.c_str());
                        ImGui::SameLine();
                        if (!v.type.empty()) {
                            ImGui::TextColored(kTextMuted, "(%s)", v.type.c_str());
                            ImGui::SameLine();
                        }
                        ImGui::TextUnformatted(v.value.c_str());
                        ImGui::PopID();
                    }
                };
                drawValues("Locals", frame.locals);
                drawValues("Upvalues", frame.upvalues);
            }
        }
        ImGui::EndChild();

        // Column 4: Runtime errors + loaded scripts
        ImGui::TableNextColumn();
        if (ImGui::BeginChild("##DbgColErrors", ImVec2(0.0f, colH), false)) {
            const float innerH = ImGui::GetContentRegionAvail().y;
            const float errH = std::max(48.0f, innerH * 0.42f);
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(kColorRed, "Runtime Errors (%zu)", dbg.errors.size());
            ImGui::SameLine();
            ImGui::BeginDisabled(dbg.errors.empty());
            if (ImGui::SmallButton("Clear")) dbg.requestClearErrors = true;
            ImGui::EndDisabled();
            if (ImGui::BeginChild("##DbgErrList", ImVec2(0.0f, errH), kChildBorder)) {
                if (dbg.errors.empty()) {
                    ImGui::TextColored(kTextMuted, "No script errors.");
                } else {
                    for (size_t i = 0; i < dbg.errors.size(); ++i) {
                        const auto& err = dbg.errors[i];
                        ImGui::PushID(static_cast<int>(i));
                        const std::string loc = (err.script.empty() ? std::string("<script>") : fs::path(err.script).filename().string()) +
                            ":" + std::to_string(err.line);
                        ImGui::TextColored(kAccentAmber, "%s", loc.c_str());
                        if (!err.function.empty()) {
                            ImGui::SameLine();
                            ImGui::TextColored(kTextMuted, "in %s()", err.function.c_str());
                        }
                        ImGui::PushStyleColor(ImGuiCol_Text, kColorRed);
                        ImGui::TextWrapped("%s", err.message.c_str());
                        ImGui::PopStyleColor();
                        if (i + 1 < dbg.errors.size()) ImGui::Separator();
                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndChild();
            ImGui::Spacing();
            ImGui::TextColored(kAccentAmber, "Loaded Scripts (%zu)", dbg.loadedScripts.size());
            if (ImGui::BeginChild("##DbgScriptList", ImVec2(0.0f, 0.0f), kChildBorder)) {
                if (dbg.loadedScripts.empty()) {
                    ImGui::TextColored(kTextMuted, "No scripts loaded.");
                } else {
                    for (size_t i = 0; i < dbg.loadedScripts.size(); ++i) {
                        const auto& script = dbg.loadedScripts[i];
                        ImGui::PushID(static_cast<int>(i) + 10000);
                        if (ImGui::Selectable(script.c_str(), false, ImGuiSelectableFlags_SpanAvailWidth)) {
                            copyToBuffer(debugBreakpointScriptBuf_.data(), debugBreakpointScriptBuf_.size(), script);
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("%s\nClick to use in the breakpoint editor.", script.c_str());
                        }
                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndChild();
        }
        ImGui::EndChild();

        ImGui::EndTable();
    }
    ImGui::End();
}

// -----------------------------------------------------------------------------
// Modals & Popups
// -----------------------------------------------------------------------------
void EditorUI::drawPopupsAndModals(Registry& registry, EditorState& editor) {
    if (openSceneModal_) {
        ImGui::OpenPopup("Open Scene");
        openSceneModal_ = false;
    }
    if (ImGui::BeginPopupModal("Open Scene", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(kTextMuted, "Available JSON scenes:");
        ImGui::BeginChild("##SceneList", ImVec2(420.0f, 160.0f), kChildBorder);
        for (const auto& sp : discoveredScenes_) {
            if (ImGui::Selectable(sp.c_str(), std::string(scenePathBuf_.data()) == sp)) {
                copyToBuffer(scenePathBuf_.data(), scenePathBuf_.size(), sp);
            }
        }
        if (discoveredScenes_.empty()) {
            ImGui::TextColored(kTextMuted, "No .json scene files found under assets/.");
        }
        ImGui::EndChild();
        ImGui::InputText("Path", scenePathBuf_.data(), scenePathBuf_.size());
        if (ImGui::Button("Open", ImVec2(100.0f, 0.0f))) {
            editor.pendingScenePath = scenePathBuf_.data();
            editor.requestLoadScene = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (saveSceneAsModal_) {
        ImGui::OpenPopup("Save Scene As");
        saveSceneAsModal_ = false;
    }
    if (ImGui::BeginPopupModal("Save Scene As", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Scene JSON destination:");
        ImGui::SetNextItemWidth(420.0f);
        ImGui::InputText("##SavePath", scenePathBuf_.data(), scenePathBuf_.size());
        if (ImGui::Button("Save", ImVec2(100.0f, 0.0f))) {
            editor.pendingScenePath = scenePathBuf_.data();
            editor.requestSaveScene = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (screenshotModal_) {
        ImGui::OpenPopup("Capture Screenshot");
        screenshotModal_ = false;
    }
    if (ImGui::BeginPopupModal("Capture Screenshot", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Output PNG path:");
        ImGui::SetNextItemWidth(420.0f);
        ImGui::InputText("##ShotPath", screenshotPathBuf_.data(), screenshotPathBuf_.size());
        const std::string shotPath = trimAscii(screenshotPathBuf_.data());
        const bool shotValid = !shotPath.empty() && !containsAnyChar(shotPath, "<>\"|?*");
        if (!shotValid) {
            ImGui::TextColored(kColorRed, "Enter a valid output PNG file path.");
        }
        ImGui::BeginDisabled(!shotValid);
        if (ImGui::Button("Capture", ImVec2(100.0f, 0.0f))) {
            editor.screenshotPath = shotPath;
            editor.requestCaptureScreenshot = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (renameModal_) {
        ImGui::OpenPopup("Rename Entity");
        renameModal_ = false;
    }
    if (ImGui::BeginPopupModal("Rename Entity", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::SetNextItemWidth(300.0f);
        const bool enter = ImGui::InputText("##RenameInput", renameBuf_.data(), renameBuf_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
        if (enter || ImGui::Button("Apply", ImVec2(90.0f, 0.0f))) {
            if (renameTarget_ != kInvalidEntity && registry.isAlive(renameTarget_)) {
                registry.setName(renameTarget_, renameBuf_.data());
                if (lastSelectedForRename_ == renameTarget_) {
                    copyToBuffer(inspectorNameBuf_.data(), inspectorNameBuf_.size(), renameBuf_.data());
                }
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(90.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (shortcutsModal_) {
        ImGui::OpenPopup("Controls & Shortcuts");
        shortcutsModal_ = false;
    }
    if (ImGui::BeginPopupModal("Controls & Shortcuts", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        drawSectionHeader("EDITOR CAMERA");
        ImGui::Text("Hold RMB + WASD/Q/E   Fly camera");
        ImGui::Text("Mouse Wheel (RMB)     Adjust camera speed");
        ImGui::Text("F                     Focus on selected entity");
        drawSectionHeader("GIZMO & EDITING");
        ImGui::Text("Q / W / E / R         Select / Translate / Rotate / Scale");
        ImGui::Text("Ctrl+D                Duplicate selected entity");
        ImGui::Text("Delete                Delete selected entity");
        ImGui::Text("Ctrl+S                Save scene JSON");
        drawSectionHeader("PLAY MODE");
        ImGui::Text("F5                    Enter / Exit Play mode");
        ImGui::Text("WASD / Shift / Space  Move / Sprint / Jump");
        ImGui::Text("LMB                   Launch physics sphere");
        ImGui::Text("Esc                   Release cursor lock");
        ImGui::Text("F11                   Toggle borderless fullscreen");
        drawSectionHeader("SCRIPT DEBUGGER");
        ImGui::Text("F6                    Pause scripts / Continue when paused");
        ImGui::Text("F7                    Step Into");
        ImGui::Text("F8                    Step Over");
        ImGui::Text("Shift+F8              Step Out");
        ImGui::Text("F9                    Toggle breakpoint at paused line");
        ImGui::Text("Panel                 View -> Script Debugger (breakpoints, stack, locals)");
        ImGui::Spacing();
        if (ImGui::Button("Close", ImVec2(100.0f, 0.0f))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (exportGameModal_) {
        ImGui::OpenPopup("Export Standalone Game");
        exportGameModal_ = false;
    }
    if (ImGui::BeginPopupModal("Export Standalone Game", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Package active scene with helios_runtime.exe (< 50 MB target):");
        ImGui::SetNextItemWidth(380.0f);
        ImGui::InputText("Game Title", exportTitleBuf_.data(), exportTitleBuf_.size());
        ImGui::SetNextItemWidth(380.0f);
        ImGui::InputText("Output Dir", exportDirBuf_.data(), exportDirBuf_.size());
        ImGui::TextColored(kTextMuted, "Scene: %s", editor.activeScenePath.empty() ? "<current in-memory scene>" : editor.activeScenePath.c_str());

        const std::string titleTrim = trimAscii(exportTitleBuf_.data());
        const std::string dirTrim = trimAscii(exportDirBuf_.data());
        const char* exportErr = nullptr;
        if (titleTrim.empty()) exportErr = "Game Title cannot be empty.";
        else if (containsAnyChar(titleTrim, "<>:\"/\\|?*")) exportErr = "Game Title contains invalid filename characters.";
        else if (dirTrim.empty()) exportErr = "Output Dir cannot be empty.";
        else if (containsAnyChar(dirTrim, "<>\"|?*")) exportErr = "Output Dir contains invalid path characters.";
        if (exportErr) {
            ImGui::TextColored(kColorRed, "%s", exportErr);
        }

        ImGui::Spacing();
        ImGui::BeginDisabled(exportErr != nullptr);
        if (ImGui::Button("Export", ImVec2(100.0f, 0.0f))) {
            editor.exportGameTitle = titleTrim;
            editor.exportGameDir = dirTrim;
            editor.requestExportGame = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (savePrefabModal_) {
        ImGui::OpenPopup("Save as Prefab");
        savePrefabModal_ = false;
    }
    if (ImGui::BeginPopupModal("Save as Prefab", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Save entity hierarchy as .prefab.json:");
        ImGui::SetNextItemWidth(400.0f);
        ImGui::InputText("##PrefabPath", prefabPathBuf_.data(), prefabPathBuf_.size());
        const std::string pPath = trimAscii(prefabPathBuf_.data());
        const bool pTargetAlive = prefabTarget_ != kInvalidEntity && registry.isAlive(prefabTarget_);
        const bool pValid = pTargetAlive && !pPath.empty() && !containsAnyChar(pPath, "<>\"|?*");
        if (!pTargetAlive) {
            ImGui::TextColored(kColorRed, "Target entity no longer exists.");
        } else if (!pValid) {
            ImGui::TextColored(kColorRed, "Enter a valid prefab output path.");
        }
        ImGui::BeginDisabled(!pValid);
        if (ImGui::Button("Save Prefab", ImVec2(110.0f, 0.0f))) {
            editor.pendingPrefabEntity = prefabTarget_;
            editor.pendingPrefabPath = pPath;
            editor.requestSavePrefab = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (aboutModal_) {
        ImGui::OpenPopup("About Helios Engine");
        aboutModal_ = false;
    }
    if (ImGui::BeginPopupModal("About Helios Engine", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        drawPillBadge("HELIOS ENGINE", ImVec4(0.898f, 0.663f, 0.231f, 0.20f), kAccentAmber, ImVec2(10.0f, 4.0f));
        ImGui::Spacing();
        ImGui::Text("Custom C++20 + Vulkan 1.3 Real-Time 3D Engine");
        ImGui::TextColored(kTextMuted, "GPU: %s", editor.gpuName.empty() ? "Vulkan 1.3 Device" : editor.gpuName.c_str());
        ImGui::TextColored(kTextMuted, "UI: Dear ImGui (docking) + ImGuizmo");
        ImGui::TextColored(kTextMuted, "Pipeline: Vulkan 1.3 HW RT, Clustered, Meshlets, Foliage, TSR, AgX");
        ImGui::Spacing();
        if (ImGui::Button("Close", ImVec2(100.0f, 0.0f))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// -----------------------------------------------------------------------------
// Entity Presets & Utilities
// -----------------------------------------------------------------------------
EntityId EditorUI::spawnPresetEntity(const std::string& preset, Registry& registry, AssetLibrary& assets, EditorState& editor) {
    const glm::vec3 camFwd(
        -std::sin(editor.editorCamYaw) * std::cos(editor.editorCamPitch),
        std::sin(editor.editorCamPitch),
        -std::cos(editor.editorCamYaw) * std::cos(editor.editorCamPitch));
    const glm::vec3 spawnPos = editor.editorCamPos + camFwd * 6.5f;

    const std::vector<std::string> meshNames = gatherMeshNames(assets);
    const std::vector<std::string> matNames = gatherMaterialNames(assets);

    auto attachMeshByKeywords = [&](EntityId id, const std::vector<std::string>& meshKws, const std::vector<std::string>& matKws) {
        const int32_t mIdx = findAssetByKeywords(meshNames, meshKws);
        if (mIdx < 0) return;
        auto& mr = registry.add<MeshRendererComponent>(id);
        mr.meshHandle = static_cast<MeshHandle>(mIdx + 1);
        mr.meshName = assets.meshes[mIdx].name;

        int32_t matIdx = -1;
        if (!assets.meshes[mIdx].materialName.empty()) {
            matIdx = assets.findMaterialIndex(assets.meshes[mIdx].materialName);
        }
        if (matIdx < 0 && !matKws.empty()) {
            matIdx = findAssetByKeywords(matNames, matKws);
        }
        if (matIdx < 0 && !assets.materials.empty()) {
            matIdx = 0;
        }
        if (matIdx >= 0) {
            mr.materialHandle = static_cast<MaterialHandle>(matIdx + 1);
            mr.materialName = assets.materials[matIdx].name;
        }
    };

    EntityId id = kInvalidEntity;
    if (preset == "empty") {
        id = registry.createEntity("Empty");
        auto& tr = registry.add<TransformComponent>(id);
        tr.position = spawnPos;
    } else if (preset == "block") {
        id = registry.createEntity("StoneBlock");
        auto& tr = registry.add<TransformComponent>(id);
        tr.position = spawnPos;
        attachMeshByKeywords(id, {"stone_block", "block", "cube", "crate"}, {"moss", "stone", "travertine", "marble"});
        auto& rb = registry.add<RigidBodyComponent>(id);
        rb.type = RigidBodyType::Dynamic;
        rb.mass = 15.0f;
        auto& col = registry.add<ColliderComponent>(id);
        col.type = ColliderType::Box;
        col.halfExtents = glm::vec3(0.5f);
    } else if (preset == "sphere") {
        id = registry.createEntity("Sphere");
        auto& tr = registry.add<TransformComponent>(id);
        tr.position = spawnPos;
        attachMeshByKeywords(id, {"sphere", "orb", "ball"}, {"bronze", "gold", "marble"});
        auto& rb = registry.add<RigidBodyComponent>(id);
        rb.type = RigidBodyType::Dynamic;
        rb.mass = 8.0f;
        auto& col = registry.add<ColliderComponent>(id);
        col.type = ColliderType::Sphere;
        col.radius = 0.5f;
    } else if (preset == "column") {
        id = registry.createEntity("Column");
        auto& tr = registry.add<TransformComponent>(id);
        tr.position = glm::vec3(spawnPos.x, 0.0f, spawnPos.z);
        attachMeshByKeywords(id, {"fluted_column", "column"}, {"marble", "travertine", "stone"});
        auto& rb = registry.add<RigidBodyComponent>(id);
        rb.type = RigidBodyType::Static;
        auto& col = registry.add<ColliderComponent>(id);
        col.type = ColliderType::Capsule;
        col.radius = 0.55f;
        col.height = 5.0f;
    } else if (preset == "brazier") {
        id = registry.createEntity("Brazier");
        auto& tr = registry.add<TransformComponent>(id);
        tr.position = glm::vec3(spawnPos.x, 0.0f, spawnPos.z);
        attachMeshByKeywords(id, {"brazier"}, {"bronze", "patina", "gold"});
        auto& light = registry.add<LightComponent>(id);
        light.type = LightType::Point;
        light.color = glm::vec3(1.0f, 0.58f, 0.22f);
        light.intensity = 18.0f;
        light.range = 14.0f;
        auto& rb = registry.add<RigidBodyComponent>(id);
        rb.type = RigidBodyType::Static;
        auto& col = registry.add<ColliderComponent>(id);
        col.type = ColliderType::Capsule;
        col.radius = 0.45f;
        col.height = 1.1f;
    } else if (preset == "point_light") {
        id = registry.createEntity("PointLight");
        auto& tr = registry.add<TransformComponent>(id);
        tr.position = spawnPos;
        auto& light = registry.add<LightComponent>(id);
        light.type = LightType::Point;
        light.color = glm::vec3(1.0f, 0.84f, 0.58f);
        light.intensity = 15.0f;
        light.range = 16.0f;
    } else if (preset == "spot_light") {
        id = registry.createEntity("SpotLight");
        auto& tr = registry.add<TransformComponent>(id);
        tr.position = spawnPos;
        tr.setEulerDegrees(glm::vec3(-45.0f, 0.0f, 0.0f));
        auto& light = registry.add<LightComponent>(id);
        light.type = LightType::Spot;
        light.color = glm::vec3(1.0f, 0.94f, 0.80f);
        light.intensity = 30.0f;
        light.range = 24.0f;
        light.innerCone = glm::radians(18.0f);
        light.outerCone = glm::radians(34.0f);
    } else if (preset == "dir_light") {
        id = registry.createEntity("DirectionalLight");
        auto& tr = registry.add<TransformComponent>(id);
        tr.position = glm::vec3(0.0f, 10.0f, 0.0f);
        tr.setEulerDegrees(glm::vec3(-40.0f, 35.0f, 0.0f));
        auto& light = registry.add<LightComponent>(id);
        light.type = LightType::Directional;
        light.color = glm::vec3(1.0f, 0.96f, 0.88f);
        light.intensity = 5.0f;
        light.castShadows = true;
    }

    if (id != kInvalidEntity) {
        registry.updateHierarchy();
        editor.selectedEntity = id;
        HELIOS_INFO("Editor", "Created entity '{}' (id={})", registry.getName(id), id);
    }
    return id;
}

void EditorUI::focusCameraOnEntity(EntityId entity, const Registry& registry, EditorState& editor) {
    if (entity == kInvalidEntity || !registry.isAlive(entity)) return;
    const auto* tr = registry.tryGet<TransformComponent>(entity);
    if (!tr) return;
    const glm::vec3 target = tr->worldPosition();
    const glm::vec3 fwd(
        -std::sin(editor.editorCamYaw) * std::cos(editor.editorCamPitch),
        std::sin(editor.editorCamPitch),
        -std::cos(editor.editorCamYaw) * std::cos(editor.editorCamPitch));
    const float dist = std::clamp(glm::length(tr->scale) * 3.8f, 3.0f, 22.0f);
    editor.editorCamPos = target - fwd * dist;
}

std::string EditorUI::resolveAssetsRoot() {
    std::error_code ec;
    const char* candidates[] = {"assets", "../assets", "../../assets", "engine/assets"};
    for (const char* c : candidates) {
        const fs::path p(c);
        if (fs::exists(p, ec) && fs::is_directory(p, ec)) {
            return p.generic_string();
        }
    }
    return {};
}

void EditorUI::refreshContentEntries(bool force) {
    const double now = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0;
    if (!force && (now - lastContentScanTime_) < 4.0) return;
    lastContentScanTime_ = now;

    if (assetsRoot_.empty()) {
        assetsRoot_ = resolveAssetsRoot();
        if (assetsRoot_.empty()) return;
    }

    contentEntries_.clear();
    discoveredScripts_.clear();
    discoveredScenes_.clear();
    discoveredPrefabs_.clear();

    std::error_code ec;
    for (const auto& dirEntry : fs::recursive_directory_iterator(assetsRoot_, fs::directory_options::skip_permission_denied, ec)) {
        if (!dirEntry.is_regular_file(ec)) continue;
        const fs::path p = dirEntry.path();
        const std::string ext = toLowerCopy(p.extension().string());
        const std::string fnameLower = toLowerCopy(p.filename().string());

        ContentAssetKind kind = ContentAssetKind::Other;
        if (fnameLower.size() > 12 && fnameLower.compare(fnameLower.size() - 12, 12, ".prefab.json") == 0) {
            kind = ContentAssetKind::PrefabJson;
        }
        else if (ext == ".json") kind = ContentAssetKind::SceneJson;
        else if (ext == ".gltf" || ext == ".glb") kind = ContentAssetKind::GltfModel;
        else if (ext == ".luau") kind = ContentAssetKind::LuauScript;
        else if (ext == ".png" || ext == ".jpg" || ext == ".jpeg") kind = ContentAssetKind::ImageTexture;
        else if (ext == ".hdr") kind = ContentAssetKind::HdrTexture;
        else continue;

        ContentEntry entry;
        entry.name = p.filename().string();
        entry.fullPath = p.generic_string();
        entry.relativePath = p.generic_string();
        entry.extension = ext;
        entry.kind = kind;
        entry.fileSizeBytes = dirEntry.file_size(ec);
        contentEntries_.push_back(std::move(entry));

        if (kind == ContentAssetKind::LuauScript) {
            discoveredScripts_.push_back(p.generic_string());
        } else if (kind == ContentAssetKind::SceneJson) {
            discoveredScenes_.push_back(p.generic_string());
        } else if (kind == ContentAssetKind::PrefabJson) {
            discoveredPrefabs_.push_back(p.generic_string());
        }
    }

    std::sort(contentEntries_.begin(), contentEntries_.end(), [](const ContentEntry& a, const ContentEntry& b) {
        if (a.kind != b.kind) return static_cast<int>(a.kind) < static_cast<int>(b.kind);
        return a.name < b.name;
    });
    std::sort(discoveredScripts_.begin(), discoveredScripts_.end());
    std::sort(discoveredScenes_.begin(), discoveredScenes_.end());
    std::sort(discoveredPrefabs_.begin(), discoveredPrefabs_.end());
}

// -----------------------------------------------------------------------------
// Built-in AI Assistant Panel (NVIDIA NIM + Hugging Face + Offline Recipes)
// -----------------------------------------------------------------------------
void EditorUI::drawAssistantPanel(
    Registry& registry,
    AssetLibrary& assets,
    RenderSettings& settings,
    EditorState& editor) {
    ImGui::SetNextWindowSize(ImVec2(370.0f, 580.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("AI Assistant", &showAssistant_)) {
        ImGui::End();
        return;
    }

    // 2-line header: Row 1 = Provider pill + Mode pill + Clear; Row 2 = Full model ID + live status
    const std::string provLabel = assistant_.activeProviderLabel();
    const ImVec4 badgeFg =
        assistant_.provider == AssistantProviderKind::NvidiaNim ? kColorGreen :
        assistant_.provider == AssistantProviderKind::HuggingFace ? kColorTeal : kAccentAmber;
    drawPillBadge(provLabel.c_str(), ImVec4(badgeFg.x * 0.22f, badgeFg.y * 0.22f, badgeFg.z * 0.22f, 0.95f), badgeFg, ImVec2(7.0f, 3.0f));
    ImGui::SameLine();
    drawPillBadge(assistant_.activeModeLabel(), kBgElevated, kAccentAmberHi, ImVec2(6.0f, 3.0f));
    const float clearW = 46.0f;
    const float hdrAvail = ImGui::GetContentRegionAvail().x;
    if (hdrAvail > clearW + 8.0f) {
        ImGui::SameLine(ImGui::GetCursorPosX() + hdrAvail - clearW);
        if (ImGui::SmallButton("Clear")) assistant_.clearConversation();
    }

    const std::string modelId = assistant_.activeModelId();
    if (assistant_.isBusy()) {
        ImGui::TextColored(kAccentAmberHi, "%s %.1fs", assistant_.streamTokens ? "Streaming" : "Thinking", assistant_.activeRequestElapsedSec());
        ImGui::SameLine();
        ImGui::TextDisabled("| %s", modelId.c_str());
    } else if (!assistant_.hasActiveKey()) {
        ImGui::TextColored(kColorRed, "Key needed");
        ImGui::SameLine();
        ImGui::TextDisabled("| %s", modelId.c_str());
    } else {
        ImGui::TextDisabled("%s", modelId.c_str());
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Active model: %s", modelId.c_str());

    // Collapsible API Keys & Model drawer
    if (ImGui::CollapsingHeader("API Keys & Model", assistant_.settingsExpanded ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
        assistant_.settingsExpanded = true;
        int provIdx = static_cast<int>(assistant_.provider);
        const char* provNames[] = {"NVIDIA NIM (nvapi-...)", "Hugging Face (hf_...)", "Offline Recipes (No Key)"};
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::Combo("##AiProvider", &provIdx, provNames, 3)) {
            assistant_.provider = static_cast<AssistantProviderKind>(provIdx);
            assistant_.configDirty = true;
        }

        int modeIdx = static_cast<int>(assistant_.mode);
        const char* modeNames[] = {"Mode: Builder (Scene & Props)", "Mode: Luau Coder", "Mode: LookDev & Lighting", "Mode: Debugger"};
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::Combo("##AiMode", &modeIdx, modeNames, 4)) {
            assistant_.mode = static_cast<AssistantMode>(modeIdx);
            assistant_.configDirty = true;
        }

        if (assistant_.provider == AssistantProviderKind::NvidiaNim ||
            assistant_.provider == AssistantProviderKind::HuggingFace) {
            const bool isNim = (assistant_.provider == AssistantProviderKind::NvidiaNim);
            // Auto-fetch live catalog once when drawer is opened for a provider with no cached catalog yet
            if (assistant_.activeLiveModels().empty() && !assistant_.isFetchingModels()) {
                bool& already = isNim ? assistant_.autoFetchedNim_ : assistant_.autoFetchedHf_;
                if (!already) {
                    already = true;
                    assistant_.fetchLiveModels();
                }
            }

            std::string& selectedModel = isNim ? assistant_.selectedNimModel : assistant_.selectedHfModel;
            int curatedCnt = 0;
            const char* const* curated = isNim
                ? EditorAssistant::nvidiaModels(curatedCnt)
                : EditorAssistant::huggingFaceModels(curatedCnt);
            const auto& liveModels = assistant_.activeLiveModels();

            const float fetchBtnW = 50.0f;
            const float testBtnW = 42.0f;
            ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x - fetchBtnW - testBtnW - 12.0f));
            if (ImGui::BeginCombo("##AiModelCombo", selectedModel.c_str())) {
                ImGui::SetNextItemWidth(-1.0f);
                ImGui::InputTextWithHint("##ModelFilter", "Filter models...",
                                         assistant_.modelFilterBuf_.data(), assistant_.modelFilterBuf_.size());
                const std::string filterStr(assistant_.modelFilterBuf_.data());

                ImGui::Separator();
                ImGui::TextDisabled("Curated Flagships");
                int shownCurated = 0;
                for (int i = 0; i < curatedCnt; ++i) {
                    const std::string id(curated[i]);
                    if (!filterStr.empty() && !containsCaseInsensitive(id, filterStr)) continue;
                    const bool isSel = (selectedModel == id);
                    if (ImGui::Selectable(id.c_str(), isSel)) {
                        selectedModel = id;
                        assistant_.useCustomModel = false;
                        assistant_.configDirty = true;
                    }
                    if (isSel) ImGui::SetItemDefaultFocus();
                    ++shownCurated;
                }
                if (shownCurated == 0) ImGui::TextDisabled("  (no curated matches)");

                if (!liveModels.empty()) {
                    ImGui::Separator();
                    ImGui::TextDisabled("Live Catalog (%zu)", liveModels.size());
                    int shownLive = 0;
                    for (const std::string& id : liveModels) {
                        if (!filterStr.empty() && !containsCaseInsensitive(id, filterStr)) continue;
                        const bool isSel = (selectedModel == id);
                        ImGui::PushID(id.c_str());
                        if (ImGui::Selectable(id.c_str(), isSel)) {
                            selectedModel = id;
                            assistant_.useCustomModel = false;
                            assistant_.configDirty = true;
                        }
                        if (isSel) ImGui::SetItemDefaultFocus();
                        ImGui::PopID();
                        ++shownLive;
                    }
                    if (shownLive == 0) ImGui::TextDisabled("  (no live matches)");
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(assistant_.isFetchingModels());
            if (ImGui::Button(assistant_.isFetchingModels() ? "...##FetchModels" : "Fetch", ImVec2(fetchBtnW, 0.0f))) {
                assistant_.fetchLiveModels();
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Query live /v1/models catalog from %s", isNim ? "build.nvidia.com (NIM)" : "Hugging Face Router");
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(assistant_.isFetchingModels());
            if (ImGui::Button("Test", ImVec2(testBtnW, 0.0f))) {
                assistant_.testConnection();
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Verify API reachability & measure latency");
            }
            if (!assistant_.liveModelsStatus.empty()) {
                ImGui::TextColored(kColorTeal, "%s", assistant_.liveModelsStatus.c_str());
            }
        }

        if (assistant_.provider != AssistantProviderKind::OfflineRecipes) {
            ImGui::Checkbox("Custom Model ID", &assistant_.useCustomModel);
            if (assistant_.useCustomModel) {
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::InputTextWithHint("##CustomModel", "e.g. moonshotai/kimi-k3.1-pro",
                                             assistant_.customModelBuf_.data(), assistant_.customModelBuf_.size())) {
                    assistant_.configDirty = true;
                }
            }
        }

        const ImGuiInputTextFlags keyFlags = assistant_.showKeys ? 0 : ImGuiInputTextFlags_Password;
        ImGui::TextDisabled("NVIDIA NIM Key (or env NVIDIA_API_KEY):");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##NimKey", "nvapi-...", assistant_.nimKeyBuf_.data(), assistant_.nimKeyBuf_.size(), keyFlags)) {
            assistant_.configDirty = true;
        }
        ImGui::TextDisabled("Hugging Face Token (or env HF_TOKEN):");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##HfKey", "hf_...", assistant_.hfKeyBuf_.data(), assistant_.hfKeyBuf_.size(), keyFlags)) {
            assistant_.configDirty = true;
        }

        ImGui::Checkbox("Stream", &assistant_.streamTokens);
        ImGui::SameLine();
        ImGui::Checkbox("Show Keys", &assistant_.showKeys);
        ImGui::SameLine();
        ImGui::Checkbox("Auto-Apply", &assistant_.autoApply);

        if (ImGui::SmallButton("Save Keys (.helios/)")) {
            assistant_.saveConfig();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear Keys")) {
            assistant_.clearSavedKeys();
        }
        if (!assistant_.configStatus.empty()) {
            ImGui::TextWrapped("%s", assistant_.configStatus.c_str());
        }
    } else {
        assistant_.settingsExpanded = false;
    }

    ImGui::Separator();

    // Compact live context readout
    const std::string selName = (editor.selectedEntity != kInvalidEntity && registry.isAlive(editor.selectedEntity))
        ? registry.getName(editor.selectedEntity)
        : std::string("None");
    ImGui::TextDisabled("Ctx: %zu ent | Sel: %s | Err: %zu",
                        registry.entityCount(), selName.c_str(), editor.scriptDebugger.errors.size());

    // 2 compact rows of quick-action prompt chips (no clipping at narrow dock widths)
    if (ImGui::SmallButton("Sunset")) {
        assistant_.sendPrompt("Apply a cinematic golden-hour sunset lighting preset.", registry, assets, settings, editor);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Neon Night")) {
        assistant_.sendPrompt("Set twilight neon night mood with glowing cyan and magenta pylons.", registry, assets, settings, editor);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Build Shrine")) {
        assistant_.sendPrompt("Build a glowing solar shrine with custom gold material in front of the camera and focus on it.", registry, assets, settings, editor);
    }
    if (ImGui::SmallButton("Physics Tower")) {
        assistant_.sendPrompt("Spawn a 4-high dynamic physics crate tower in front of the camera.", registry, assets, settings, editor);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Spin Script")) {
        assistant_.sendPrompt("Create a Luau spin script and attach it to the selected entity.", registry, assets, settings, editor);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Fix Err")) {
        assistant_.sendPrompt("Diagnose and fix any current script or console error.", registry, assets, settings, editor);
    }

    ImGui::Separator();

    // Scrollable chat transcript + per-action proposal cards
    const float footerH = 74.0f;
    if (ImGui::BeginChild("##AssistantHistory", ImVec2(0.0f, -footerH), kChildBorder)) {
        const size_t msgCount = assistant_.messages.size();
        for (size_t i = 0; i < msgCount; ++i) {
            auto& msg = assistant_.messages[i];
            const bool isStreamingHere = assistant_.isBusy() && (i + 1 == msgCount) && !msg.isUser;
            ImGui::PushID(static_cast<int>(i));

            if (msg.isUser) {
                ImGui::TextColored(kAccentAmberHi, "You");
                ImGui::TextWrapped("%s", msg.text.c_str());
            } else {
                ImGui::TextColored(msg.isError ? kColorRed : kColorTeal, "%s", msg.providerLabel.c_str());
                if (!isStreamingHere) {
                    const float copyBtnW = 42.0f;
                    const float rowRem = ImGui::GetContentRegionAvail().x;
                    if (rowRem > copyBtnW + 8.0f) {
                        ImGui::SameLine(ImGui::GetCursorPosX() + rowRem - copyBtnW);
                        if (ImGui::SmallButton("Copy")) {
                            ImGui::SetClipboardText(msg.text.c_str());
                        }
                    }
                }
                if (!msg.modelLabel.empty()) {
                    ImGui::TextDisabled("%s", msg.modelLabel.c_str());
                }
                if (!msg.reasoning.empty()) {
                    if (ImGui::TreeNode("Reasoning")) {
                        ImGui::PushStyleColor(ImGuiCol_Text, kTextMuted);
                        ImGui::TextWrapped("%s", msg.reasoning.c_str());
                        ImGui::PopStyleColor();
                        ImGui::TreePop();
                    }
                }
                if (isStreamingHere) {
                    const bool cursorOn = (static_cast<int>(ImGui::GetTime() * 2.5) % 2) == 0;
                    const std::string liveTxt = msg.text.empty()
                        ? (cursorOn ? "Streaming... |" : "Streaming...")
                        : (msg.text + (cursorOn ? " |" : ""));
                    ImGui::TextWrapped("%s", liveTxt.c_str());
                } else {
                    ImGui::TextWrapped("%s", msg.text.c_str());
                }

                if (msg.isError && !assistant_.isBusy() && !assistant_.lastUserPrompt.empty()) {
                    if (ImGui::SmallButton("Retry")) {
                        assistant_.retryLastPrompt(registry, assets, settings, editor);
                    }
                }

                if (!msg.proposals.empty()) {
                    ImGui::Spacing();
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.14f, 0.17f, 0.21f, 0.96f));
                    const float cardH = std::min(220.0f, 58.0f + static_cast<float>(msg.proposals.size()) * 23.0f);
                    if (ImGui::BeginChild("##ProposalCard", ImVec2(0.0f, cardH), kChildBorder)) {
                        size_t enabledCount = 0;
                        for (const auto& p : msg.proposals) if (p.enabled) ++enabledCount;
                        ImGui::TextColored(kAccentAmberHi, "Proposed Actions (%zu/%zu):", enabledCount, msg.proposals.size());
                        for (size_t pi = 0; pi < msg.proposals.size(); ++pi) {
                            auto& prop = msg.proposals[pi];
                            ImGui::PushID(static_cast<int>(pi));
                            if (!msg.proposalsHandled) {
                                ImGui::Checkbox("##En", &prop.enabled);
                                ImGui::SameLine();
                                ImGui::TextWrapped("%s", prop.summary.c_str());
                            } else {
                                ImGui::BulletText("%s%s", prop.enabled ? "" : "[skip] ", prop.summary.c_str());
                            }
                            ImGui::PopID();
                        }
                        if (!msg.proposalsHandled) {
                            ImGui::BeginDisabled(enabledCount == 0);
                            if (ImGui::SmallButton("Apply Selected (Undoable)")) {
                                assistant_.applyProposal(i, editor);
                            }
                            ImGui::EndDisabled();
                            ImGui::SameLine();
                            if (ImGui::SmallButton("Discard")) {
                                assistant_.discardProposal(i);
                            }
                        } else if (msg.proposalsApplied) {
                            ImGui::TextColored(kColorGreen, "Applied (Ctrl+Z to undo)");
                            for (const auto& r : msg.applyResults) {
                                ImGui::TextWrapped("  %s", r.c_str());
                            }
                        } else {
                            ImGui::TextDisabled("Discarded");
                        }
                    }
                    ImGui::EndChild();
                    ImGui::PopStyleColor();
                }
            }
            ImGui::Separator();
            ImGui::PopID();
        }
        if (assistant_.isBusy() || ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 24.0f) {
            ImGui::SetScrollHereY(1.0f);
        }
    }
    ImGui::EndChild();

    // Multi-line composer bar (Ctrl+Enter to send)
    const float sendBtnW = 58.0f;
    const float composerH = 46.0f;
    ImGui::BeginDisabled(assistant_.isBusy());
    ImGui::InputTextMultiline(
        "##AssistantInput",
        assistant_.inputBuf_.data(), assistant_.inputBuf_.size(),
        ImVec2(std::max(80.0f, ImGui::GetContentRegionAvail().x - sendBtnW - 6.0f), composerH),
        ImGuiInputTextFlags_WordWrap);
    const bool ctrlEnter = ImGui::IsItemFocused() && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Enter);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (assistant_.isBusy()) {
        if (ImGui::Button("Stop", ImVec2(sendBtnW, composerH))) {
            assistant_.cancelRequest();
        }
    } else {
        const bool clicked = ImGui::Button("Send", ImVec2(sendBtnW, composerH));
        if ((ctrlEnter || clicked) && assistant_.inputBuf_[0] != '\0') {
            assistant_.sendPrompt(assistant_.inputBuf_.data(), registry, assets, settings, editor);
            assistant_.inputBuf_.fill('\0');
        }
    }
    ImGui::TextDisabled("Ctrl+Enter to send");

    ImGui::End();
}

} // namespace helios
