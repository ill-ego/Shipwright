#include "soh/util.h"
#include "soh/SohGui/UIWidgets.hpp"
#include "soh/SohGui/SohGui.hpp"
#include <libultraship/bridge/resourcebridge.h>
#include <ship/resource/ResourceManager.h>
#include <fast/resource/ResourceType.h>
#include <fast/resource/type/DisplayList.h>
#include "soh/OTRGlobals.h"
#include "soh/ShipInit.hpp"
#include "soh/Enhancements/game-interactor/GameInteractor.h"

#include <map>
#include <string>
#include "dlViewer.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <exception>
#include <set>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif
extern "C" {
#include <z64.h>
#include "functions.h"
#include "macros.h"

extern PlayState* gPlayState;
}

extern "C" {
void TextureInspectorRuntimeClear();

int TextureInspectorRuntimeGetTextureCount();
const char* TextureInspectorRuntimeGetTextureAt(int index);

int TextureInspectorRuntimeGetDisplayListCount();
const char* TextureInspectorRuntimeGetDisplayListAt(int index);
}

#define CVAR_TEXTURE_INSPECTOR_HOTKEY CVAR_DEVELOPER_TOOLS("TextureInspectorHotkey")
#define CVAR_TEXTURE_INSPECTOR_HOTKEY_VALUE CVarGetInteger(CVAR_TEXTURE_INSPECTOR_HOTKEY, 1)

char searchString[64] = "";
std::string activeDisplayList = "";
std::vector<std::string> displayListSearchResults;
int16_t searchDebounceFrames = -1;
bool doSearch = false;
static std::string gTextureInspectorLastStatus = "";
static std::vector<std::string> gTextureInspectorFrozenRuntimeTextures;
static std::vector<std::string> gTextureInspectorFrozenRuntimeDisplayLists;
static bool gTextureInspectorUseFrozenRuntimeSnapshot = false;
static bool gTextureInspectorBurstCaptureActive = false;
static int gTextureInspectorBurstCaptureFramesRemaining = 0;
static int gTextureInspectorBurstCaptureFrameCount = 3;

enum class TextureInspectorBurstCapturePurpose {
    FrozenSnapshot,
    Baseline,
    DifferentialTarget,
};

static TextureInspectorBurstCapturePurpose gTextureInspectorBurstCapturePurpose =
    TextureInspectorBurstCapturePurpose::FrozenSnapshot;
static std::vector<std::string> gTextureInspectorBaselineTextures;
static std::vector<std::string> gTextureInspectorBaselineDisplayLists;
static std::vector<std::string> gTextureInspectorDifferentialTextures;
static std::vector<std::string> gTextureInspectorDifferentialDisplayLists;
static bool gTextureInspectorUseDifferentialSnapshot = false;

struct TextureInspectorActorScreenCandidate {
    uintptr_t actorAddress = 0;
    int actorId = -1;
    int category = -1;
    int params = 0;
    int room = -1;
    int screenX = 0;
    int screenY = 0;
    float centerDistancePx = 0.0f;
    float worldDistance = 0.0f;
};

static std::vector<TextureInspectorActorScreenCandidate> gTextureInspectorLiveActorCandidates;
static TextureInspectorActorScreenCandidate gTextureInspectorCapturedActorTarget;
static bool gTextureInspectorHasCapturedActorTarget = false;

// Actor draw-scope capture: command ranges emitted specifically while the captured
// centre-screen actor is drawing. These are populated by two C-linkage bridge
// functions called around Actor_Draw() in z_actor.c.
static std::vector<std::string> gTextureInspectorActorScopeTextures;
static std::vector<std::string> gTextureInspectorActorScopeDisplayLists;
static uintptr_t gTextureInspectorActorScopeCapturedAddress = 0;
static Gfx* gTextureInspectorActorScopeOpaStart = nullptr;
static Gfx* gTextureInspectorActorScopeXluStart = nullptr;
static bool gTextureInspectorActorScopeArmed = false;
static bool gTextureInspectorActorScopeAvailable = false;
static size_t gTextureInspectorActorScopeOpaCommandCount = 0;
static size_t gTextureInspectorActorScopeXluCommandCount = 0;
static size_t gTextureInspectorActorScopeRawGdlRoots = 0;
static size_t gTextureInspectorActorScopeRawGdlVisited = 0;

struct TextureInspectorRankedCandidate {
    std::string path;
    int score = 0;
    size_t originalOrder = 0;
    std::string confidence;
    std::vector<std::string> reasons;
};

static std::vector<TextureInspectorRankedCandidate> gTextureInspectorRankedCandidates;
std::map<int, std::string> cmdMap = {
    { G_SETPRIMCOLOR, "gsDPSetPrimColor" },
    { G_SETENVCOLOR, "gsDPSetEnvColor" },
    { G_RDPPIPESYNC, "gsDPPipeSync" },
    { G_SETGRAYSCALE, "gsSPGrayscale" },
    { G_SETINTENSITY, "gsDPSetGrayscaleColor" },
    { G_LOADTLUT, "gsDPLoadTLUT" },
    { G_ENDDL, "gsSPEndDisplayList" },
    { G_TEXTURE, "gsSPTexture" },
    { G_SETTIMG, "gsDPSetTextureImage" },
    { G_SETTIMG_OTR_HASH, "gsDPSetTextureImage" },
    { G_SETTIMG_OTR_FILEPATH, "gsDPSetTextureImage" },
    { G_RDPTILESYNC, "gsDPTileSync" },
    { G_SETTILE, "gsDPSetTile" },
    { G_RDPLOADSYNC, "gsDPLoadSync" },
    { G_LOADBLOCK, "gsDPLoadBlock" },
    { G_SETTILESIZE, "gsDPSetTileSize" },
    { G_DL, "gsSPDisplayList" },
    { G_DL_OTR_FILEPATH, "gsSPDisplayList" },
    { G_DL_OTR_HASH, "gsSPDisplayList" },
    { G_MTX, "gsSPMatrix" },
    { G_MTX_OTR, "gsSPMatrix" },
    { G_VTX, "gsSPVertex" },
    { G_VTX_OTR_FILEPATH, "gsSPVertex" },
    { G_VTX_OTR_HASH, "gsSPVertex" },
    { G_GEOMETRYMODE, "gsSPSetGeometryMode" },
    { G_SETOTHERMODE_H, "gsSPSetOtherMode_H" },
    { G_SETOTHERMODE_L, "gsSPSetOtherMode_L" },
    { G_TRI1, "gsSP1Triangle" },
    { G_TRI1_OTR, "gsSP1Triangle" },
    { G_TRI2, "gsSP2Triangles" },
    { G_SETCOMBINE, "gsDPSetCombineLERP" },
    { G_CULLDL, "gsSPCullDisplayList" },
    { G_NOOP, "gsDPNoOp" },
    { G_SPNOOP, "gsSPNoOp" },
    { G_MARKER, "LUS Custom Marker" },
};

void PerformDisplayListSearch() {
    auto result = Ship::Context::GetRawInstance()->GetResourceManager()->GetArchiveManager()->ListFiles(
        "*" + std::string(searchString) + "*DL*");

    displayListSearchResults.clear();

    // Filter the file results even further as StormLib can only use wildcard searching
    for (size_t i = 0; i < result->size(); i++) {
        std::string val = result->at(i);
        if (val.ends_with("DL") || val.find("DL_") != std::string::npos) {
            displayListSearchResults.push_back(val);
        }
    }

    // Sort the final list
    std::sort(displayListSearchResults.begin(), displayListSearchResults.end(),
              [](const std::string& a, const std::string& b) {
                  return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [](char c1, char c2) {
                      return std::tolower(c1) < std::tolower(c2);
                  });
              });
}

static void TextureInspectorReloadResource(const std::string& resourcePath);

static std::string TextureInspectorCleanResourcePath(const std::string& input) {
    std::string path = input;

    std::replace(path.begin(), path.end(), '\\', '/');

    if (path.rfind("alt/", 0) == 0) {
        path = path.substr(4);
    }

    return path;
}
static void TextureInspectorAddTexturePath(const char* textureName, std::vector<std::string>& foundTextures,
                                           std::set<std::string>& seenTextures) {
    if (textureName == nullptr || textureName[0] == '\0') {
        return;
    }

    std::string cleanTextureName = TextureInspectorCleanResourcePath(textureName);

    if (cleanTextureName.empty()) {
        return;
    }

    if (seenTextures.insert(cleanTextureName).second) {
        foundTextures.push_back(cleanTextureName);
    }
}

static void TextureInspectorCollectTexturesFromDisplayList(const std::string& displayListPath,
                                                           std::vector<std::string>& foundTextures,
                                                           std::set<std::string>& seenTextures,
                                                           std::set<std::string>& visitedDisplayLists, int depth = 0) {
    if (displayListPath.empty()) {
        return;
    }

    // Avoid loops or runaway recursion.
    if (depth > 12) {
        return;
    }

    std::string cleanDisplayListPath = TextureInspectorCleanResourcePath(displayListPath);

    if (!visitedDisplayLists.insert(cleanDisplayListPath).second) {
        return;
    }

    try {
        auto resourceManager = Ship::Context::GetRawInstance()->GetResourceManager();

        auto res = std::static_pointer_cast<Fast::DisplayList>(resourceManager->LoadResource(cleanDisplayListPath));

        if (res == nullptr || res->GetInitData()->Type != static_cast<uint32_t>(Fast::ResourceType::DisplayList)) {
            return;
        }

        for (size_t i = 0; i < res->Instructions.size(); i++) {
            Gfx* gfx = (Gfx*)&res->Instructions[i];
            int cmd = static_cast<int>(gfx->words.w0 >> 24);

            if (cmd == G_SETTIMG_OTR_HASH && i + 1 < res->Instructions.size()) {
                Gfx* hashGfx = (Gfx*)&res->Instructions[i + 1];
                uint64_t hash = ((uint64_t)hashGfx->words.w0 << 32) + (uint64_t)hashGfx->words.w1;
                const char* textureName = ResourceGetNameByCrc(hash);

                TextureInspectorAddTexturePath(textureName, foundTextures, seenTextures);

                i++;
                continue;
            }

            if (cmd == G_SETTIMG_OTR_FILEPATH) {
                const char* textureName = (const char*)gfx->words.w1;

                TextureInspectorAddTexturePath(textureName, foundTextures, seenTextures);

                continue;
            }

            if (cmd == G_DL_OTR_HASH && i + 1 < res->Instructions.size()) {
                Gfx* hashGfx = (Gfx*)&res->Instructions[i + 1];
                uint64_t hash = ((uint64_t)hashGfx->words.w0 << 32) + (uint64_t)hashGfx->words.w1;
                const char* childDisplayListName = ResourceGetNameByCrc(hash);

                if (childDisplayListName != nullptr && childDisplayListName[0] != '\0') {
                    TextureInspectorCollectTexturesFromDisplayList(childDisplayListName, foundTextures, seenTextures,
                                                                   visitedDisplayLists, depth + 1);
                }

                i++;
                continue;
            }

            if (cmd == G_DL_OTR_FILEPATH) {
                const char* childDisplayListName = (const char*)gfx->words.w1;

                if (childDisplayListName != nullptr && childDisplayListName[0] != '\0') {
                    TextureInspectorCollectTexturesFromDisplayList(childDisplayListName, foundTextures, seenTextures,
                                                                   visitedDisplayLists, depth + 1);
                }

                continue;
            }
        }
    } catch (...) {
        // Keep the inspector non-fatal. Some resources may not load cleanly from here.
        return;
    }
}

static void TextureInspectorAddDisplayListPath(const char* displayListName,
                                               std::vector<std::string>& foundDisplayLists,
                                               std::set<std::string>& seenDisplayLists) {
    if (displayListName == nullptr || displayListName[0] == '\0') {
        return;
    }

    std::string cleanPath = TextureInspectorCleanResourcePath(displayListName);
    if (cleanPath.empty()) {
        return;
    }

    if (seenDisplayLists.insert(cleanPath).second) {
        foundDisplayLists.push_back(cleanPath);
    }
}

static bool TextureInspectorLooksLikeHostDisplayListPointer(uintptr_t rawPointer) {
    if (rawPointer == 0) {
        return false;
    }

#if UINTPTR_MAX > 0xFFFFFFFFu
    // N64 segmented addresses and other 32-bit display-list addresses are not directly
    // dereferenceable host pointers. Resolved libultraship resource pointers on a 64-bit
    // host are above this range.
    if (rawPointer <= 0xFFFFFFFFu) {
        return false;
    }
#endif

    return (rawPointer % alignof(Gfx)) == 0;
}

static void TextureInspectorCollectActorScopeFromRawDisplayList(
    Gfx* displayList, std::vector<std::string>& foundTextures, std::set<std::string>& seenTextures,
    std::vector<std::string>& foundDisplayLists, std::set<std::string>& seenDisplayLists,
    std::set<uintptr_t>& visitedRawDisplayLists, std::set<std::string>& visitedNamedDisplayLists,
    int depth = 0) {
    if (displayList == nullptr || depth > 16) {
        return;
    }

    const uintptr_t rawAddress = reinterpret_cast<uintptr_t>(displayList);
    if (!TextureInspectorLooksLikeHostDisplayListPointer(rawAddress)) {
        return;
    }

    if (!visitedRawDisplayLists.insert(rawAddress).second) {
        return;
    }

    gTextureInspectorActorScopeRawGdlVisited++;

    // A defensive cap protects the inspector if a malformed list lacks G_ENDDL.
    constexpr size_t kMaxRawDisplayListInstructions = 50000;

    for (size_t i = 0; i < kMaxRawDisplayListInstructions; i++) {
        Gfx* gfx = displayList + i;
        const int cmd = static_cast<int>(gfx->words.w0 >> 24);

        if (cmd == G_ENDDL) {
            return;
        }

        if (cmd == G_SETTIMG_OTR_HASH) {
            Gfx* hashGfx = gfx + 1;
            const uint64_t hash = ((uint64_t)hashGfx->words.w0 << 32) + (uint64_t)hashGfx->words.w1;
            TextureInspectorAddTexturePath(ResourceGetNameByCrc(hash), foundTextures, seenTextures);
            i++;
            continue;
        }

        if (cmd == G_SETTIMG_OTR_FILEPATH) {
            TextureInspectorAddTexturePath((const char*)gfx->words.w1, foundTextures, seenTextures);
            continue;
        }

        if (cmd == G_DL_OTR_HASH) {
            Gfx* hashGfx = gfx + 1;
            const uint64_t hash = ((uint64_t)hashGfx->words.w0 << 32) + (uint64_t)hashGfx->words.w1;
            const char* displayListName = ResourceGetNameByCrc(hash);

            TextureInspectorAddDisplayListPath(displayListName, foundDisplayLists, seenDisplayLists);
            if (displayListName != nullptr && displayListName[0] != '\0') {
                TextureInspectorCollectTexturesFromDisplayList(displayListName, foundTextures, seenTextures,
                                                               visitedNamedDisplayLists);
            }

            i++;
            continue;
        }

        if (cmd == G_DL_OTR_FILEPATH) {
            const char* displayListName = (const char*)gfx->words.w1;

            TextureInspectorAddDisplayListPath(displayListName, foundDisplayLists, seenDisplayLists);
            if (displayListName != nullptr && displayListName[0] != '\0') {
                TextureInspectorCollectTexturesFromDisplayList(displayListName, foundTextures, seenTextures,
                                                               visitedNamedDisplayLists);
            }
            continue;
        }

        if (cmd == G_DL) {
            const uintptr_t childRawAddress = static_cast<uintptr_t>(gfx->words.w1);
            if (TextureInspectorLooksLikeHostDisplayListPointer(childRawAddress)) {
                TextureInspectorCollectActorScopeFromRawDisplayList(
                    reinterpret_cast<Gfx*>(childRawAddress), foundTextures, seenTextures,
                    foundDisplayLists, seenDisplayLists, visitedRawDisplayLists,
                    visitedNamedDisplayLists, depth + 1);
            }
        }
    }
}

static void TextureInspectorCollectActorScopeFromCommandSpan(
    Gfx* begin, Gfx* end, std::vector<std::string>& foundTextures, std::set<std::string>& seenTextures,
    std::vector<std::string>& foundDisplayLists, std::set<std::string>& seenDisplayLists) {
    if (begin == nullptr || end == nullptr || end < begin) {
        return;
    }

    // A defensive upper bound prevents a corrupt pointer pair from turning the
    // inspector into an unbounded scan. Normal actor spans are far smaller.
    const std::ptrdiff_t instructionCount = end - begin;
    if (instructionCount < 0 || instructionCount > 200000) {
        return;
    }

    std::set<std::string> visitedDisplayLists;
    std::set<uintptr_t> visitedRawDisplayLists;

    for (Gfx* gfx = begin; gfx < end; gfx++) {
        const int cmd = static_cast<int>(gfx->words.w0 >> 24);

        if (cmd == G_SETTIMG_OTR_HASH && (gfx + 1) < end) {
            Gfx* hashGfx = gfx + 1;
            const uint64_t hash = ((uint64_t)hashGfx->words.w0 << 32) + (uint64_t)hashGfx->words.w1;
            TextureInspectorAddTexturePath(ResourceGetNameByCrc(hash), foundTextures, seenTextures);
            gfx++;
            continue;
        }

        if (cmd == G_SETTIMG_OTR_FILEPATH) {
            TextureInspectorAddTexturePath((const char*)gfx->words.w1, foundTextures, seenTextures);
            continue;
        }

        if (cmd == G_DL_OTR_HASH && (gfx + 1) < end) {
            Gfx* hashGfx = gfx + 1;
            const uint64_t hash = ((uint64_t)hashGfx->words.w0 << 32) + (uint64_t)hashGfx->words.w1;
            const char* displayListName = ResourceGetNameByCrc(hash);

            TextureInspectorAddDisplayListPath(displayListName, foundDisplayLists, seenDisplayLists);
            if (displayListName != nullptr && displayListName[0] != '\0') {
                TextureInspectorCollectTexturesFromDisplayList(displayListName, foundTextures, seenTextures,
                                                               visitedDisplayLists);
            }

            gfx++;
            continue;
        }

        if (cmd == G_DL_OTR_FILEPATH) {
            const char* displayListName = (const char*)gfx->words.w1;

            TextureInspectorAddDisplayListPath(displayListName, foundDisplayLists, seenDisplayLists);
            if (displayListName != nullptr && displayListName[0] != '\0') {
                TextureInspectorCollectTexturesFromDisplayList(displayListName, foundTextures, seenTextures,
                                                               visitedDisplayLists);
            }
            continue;
        }

        // Skeletal actors commonly emit ordinary G_DL commands whose word1 is a
        // resolved host pointer to a limb display list. The previous implementation
        // ignored these, so the actor span could be correctly identified yet still
        // yield zero named OTR resources. Follow those resolved lists recursively and
        // collect any OTR texture/DList references found inside them.
        if (cmd == G_DL) {
            const uintptr_t childRawAddress = static_cast<uintptr_t>(gfx->words.w1);
            if (TextureInspectorLooksLikeHostDisplayListPointer(childRawAddress)) {
                gTextureInspectorActorScopeRawGdlRoots++;
                TextureInspectorCollectActorScopeFromRawDisplayList(
                    reinterpret_cast<Gfx*>(childRawAddress), foundTextures, seenTextures,
                    foundDisplayLists, seenDisplayLists, visitedRawDisplayLists,
                    visitedDisplayLists);
            }
        }
    }
}

extern "C" void TextureInspectorActorDrawScopeBegin(Actor* actor, Gfx* opaStart, Gfx* xluStart) {
    if (actor == nullptr || !gTextureInspectorHasCapturedActorTarget) {
        return;
    }

    const uintptr_t actorAddress = reinterpret_cast<uintptr_t>(actor);
    if (actorAddress != gTextureInspectorCapturedActorTarget.actorAddress) {
        return;
    }

    gTextureInspectorActorScopeOpaStart = opaStart;
    gTextureInspectorActorScopeXluStart = xluStart;
    gTextureInspectorActorScopeArmed = true;
}

extern "C" void TextureInspectorActorDrawScopeEnd(Actor* actor, Gfx* opaEnd, Gfx* xluEnd) {
    if (!gTextureInspectorActorScopeArmed || actor == nullptr) {
        return;
    }

    const uintptr_t actorAddress = reinterpret_cast<uintptr_t>(actor);
    if (!gTextureInspectorHasCapturedActorTarget ||
        actorAddress != gTextureInspectorCapturedActorTarget.actorAddress) {
        gTextureInspectorActorScopeArmed = false;
        return;
    }

    std::vector<std::string> textures;
    std::set<std::string> seenTextures;
    std::vector<std::string> displayLists;
    std::set<std::string> seenDisplayLists;

    gTextureInspectorActorScopeOpaCommandCount =
        (gTextureInspectorActorScopeOpaStart != nullptr && opaEnd >= gTextureInspectorActorScopeOpaStart)
            ? static_cast<size_t>(opaEnd - gTextureInspectorActorScopeOpaStart)
            : 0;
    gTextureInspectorActorScopeXluCommandCount =
        (gTextureInspectorActorScopeXluStart != nullptr && xluEnd >= gTextureInspectorActorScopeXluStart)
            ? static_cast<size_t>(xluEnd - gTextureInspectorActorScopeXluStart)
            : 0;
    gTextureInspectorActorScopeRawGdlRoots = 0;
    gTextureInspectorActorScopeRawGdlVisited = 0;

    TextureInspectorCollectActorScopeFromCommandSpan(
        gTextureInspectorActorScopeOpaStart, opaEnd, textures, seenTextures, displayLists, seenDisplayLists);
    TextureInspectorCollectActorScopeFromCommandSpan(
        gTextureInspectorActorScopeXluStart, xluEnd, textures, seenTextures, displayLists, seenDisplayLists);

    gTextureInspectorActorScopeTextures = std::move(textures);
    gTextureInspectorActorScopeDisplayLists = std::move(displayLists);
    gTextureInspectorActorScopeCapturedAddress = actorAddress;
    gTextureInspectorActorScopeAvailable = true;
    gTextureInspectorActorScopeArmed = false;
}

static std::filesystem::path TextureInspectorGetLooseAltFolder(const std::string& resourcePath) {
    std::filesystem::path resourceFsPath(resourcePath);

    return std::filesystem::absolute(std::filesystem::path("mods_dev") / "alt" / resourceFsPath.parent_path());
}

static void TextureInspectorOpenFolder(const std::filesystem::path& folderPath) {
    std::filesystem::create_directories(folderPath);

#ifdef _WIN32
    ShellExecuteA(nullptr, "open", folderPath.string().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
}
static std::string TextureInspectorJoinPaths(const std::vector<std::string>& texturePaths, bool useAltPrefix) {
    std::string joinedPaths = "";

    for (const std::string& texturePath : texturePaths) {
        std::string cleanPath = TextureInspectorCleanResourcePath(texturePath);

        if (useAltPrefix) {
            joinedPaths += "alt/" + cleanPath;
        } else {
            joinedPaths += cleanPath;
        }

        joinedPaths += "\n";
    }

    return joinedPaths;
}

static void TextureInspectorCreateAllLooseAltFolders(const std::vector<std::string>& texturePaths) {
    size_t folderCount = 0;

    for (const std::string& texturePath : texturePaths) {
        std::string cleanPath = TextureInspectorCleanResourcePath(texturePath);
        std::filesystem::path folderPath = TextureInspectorGetLooseAltFolder(cleanPath);

        std::filesystem::create_directories(folderPath);
        folderCount++;
    }

    gTextureInspectorLastStatus = "Created loose alt folders for " + std::to_string(folderCount) + " texture(s).";
}

static std::filesystem::path TextureInspectorGetDevAltRoot() {
    return std::filesystem::absolute(std::filesystem::path("mods_dev") / "alt");
}
static void DrawTextureInspectorButtons(const char* fileName, const std::string& id) {
    if (fileName == nullptr || fileName[0] == '\0') {
        return;
    }

    std::string resourcePath = TextureInspectorCleanResourcePath(fileName);
    std::string altPath = "alt/" + resourcePath;
    std::filesystem::path looseAltFolder = TextureInspectorGetLooseAltFolder(resourcePath);

    ImGui::Indent();

    ImGui::Text("Texture Inspector:");
    ImGui::SameLine();

    if (ImGui::SmallButton(("Copy Resource##TextureInspectorRes" + id).c_str())) {
        ImGui::SetClipboardText(resourcePath.c_str());
    }

    ImGui::SameLine();

    if (ImGui::SmallButton(("Copy Alt##TextureInspectorAlt" + id).c_str())) {
        ImGui::SetClipboardText(altPath.c_str());
    }

    ImGui::SameLine();

    if (ImGui::SmallButton(("Open Folder##TextureInspectorOpen" + id).c_str())) {
        TextureInspectorOpenFolder(looseAltFolder);
    }

    ImGui::SameLine();

    if (ImGui::SmallButton(("Reload Resource##TextureInspectorReload" + id).c_str())) {
        TextureInspectorReloadResource(resourcePath);
    }

    ImGui::Text("Resource: %s", resourcePath.c_str());
    ImGui::Text("Alt: %s", altPath.c_str());
    ImGui::Text("Loose Folder: %s", looseAltFolder.string().c_str());

    if (!gTextureInspectorLastStatus.empty()) {
        ImGui::Text("Status: %s", gTextureInspectorLastStatus.c_str());
    }

    ImGui::Unindent();
}

static void TextureInspectorReloadResource(const std::string& resourcePath) {
    if (resourcePath.empty()) {
        gTextureInspectorLastStatus = "Reload failed: empty resource path.";
        return;
    }

    try {
        auto resourceManager = Ship::Context::GetRawInstance()->GetResourceManager();

        resourceManager->DirtyResources(resourcePath);
        resourceManager->UnloadResources(resourcePath);

        gTextureInspectorLastStatus = "Reload requested for: " + resourcePath;
    } catch (const std::exception& e) {
        gTextureInspectorLastStatus = std::string("Reload failed: ") + e.what();
    } catch (...) { gTextureInspectorLastStatus = "Reload failed: unknown exception."; }
}
static std::vector<std::string> TextureInspectorGetRuntimeTextureSnapshot(int limit = 64) {
    std::vector<std::string> snapshot;
    std::set<std::string> seen;

    int textureCount = TextureInspectorRuntimeGetTextureCount();

    for (int i = 0; i < textureCount && i < limit; i++) {
        const char* texturePath = TextureInspectorRuntimeGetTextureAt(i);

        if (texturePath == nullptr || texturePath[0] == '\0') {
            continue;
        }

        std::string cleanPath = TextureInspectorCleanResourcePath(texturePath);

        if (cleanPath.empty()) {
            continue;
        }

        if (seen.insert(cleanPath).second) {
            snapshot.push_back(cleanPath);
        }
    }

    return snapshot;
}

static std::vector<std::string> TextureInspectorGetRuntimeDisplayListSnapshot(int limit = 64) {
    std::vector<std::string> snapshot;
    std::set<std::string> seen;

    int displayListCount = TextureInspectorRuntimeGetDisplayListCount();

    for (int i = 0; i < displayListCount && i < limit; i++) {
        const char* displayListPath = TextureInspectorRuntimeGetDisplayListAt(i);

        if (displayListPath == nullptr || displayListPath[0] == '\0') {
            continue;
        }

        std::string cleanPath = TextureInspectorCleanResourcePath(displayListPath);

        if (cleanPath.empty()) {
            continue;
        }

        if (seen.insert(cleanPath).second) {
            snapshot.push_back(cleanPath);
        }
    }

    return snapshot;
}

static std::vector<std::string> TextureInspectorSubtractSnapshot(
    const std::vector<std::string>& target, const std::vector<std::string>& baseline) {
    std::set<std::string> baselineSet(baseline.begin(), baseline.end());
    std::vector<std::string> difference;

    for (const std::string& path : target) {
        if (!baselineSet.contains(path)) {
            difference.push_back(path);
        }
    }

    return difference;
}


static std::string TextureInspectorToLower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

static std::string TextureInspectorGetResourceGroup(const std::string& path) {
    std::filesystem::path fsPath(path);
    std::vector<std::string> parts;

    for (const auto& part : fsPath) {
        parts.push_back(part.string());
    }

    if (parts.size() >= 2 && parts[0] == "objects") {
        return parts[0] + "/" + parts[1];
    }

    if (parts.size() >= 3 && parts[0] == "scenes") {
        return parts[0] + "/" + parts[1] + "/" + parts[2];
    }

    if (parts.size() >= 2 && parts[0] == "textures") {
        return parts[0] + "/" + parts[1];
    }

    return fsPath.parent_path().generic_string();
}

static std::string TextureInspectorJoinReasons(const std::vector<std::string>& reasons) {
    std::string joined;

    for (size_t i = 0; i < reasons.size(); i++) {
        if (i > 0) {
            joined += "; ";
        }
        joined += reasons[i];
    }

    return joined;
}

static std::vector<TextureInspectorRankedCandidate> TextureInspectorRankDifferentialCandidates(
    const std::vector<std::string>& textures,
    const std::vector<std::string>& displayLists) {
    std::set<std::string> texturesReferencedByNewDisplayLists;
    std::map<std::string, int> resourceGroupCounts;

    for (const std::string& texturePath : textures) {
        resourceGroupCounts[TextureInspectorGetResourceGroup(texturePath)]++;
    }

    // Strongest signal available without GPU picking: a texture is recursively
    // referenced by a display list that itself appeared only in the target burst.
    for (const std::string& displayListPath : displayLists) {
        std::vector<std::string> dlTextures;
        std::set<std::string> seenTextures;
        std::set<std::string> visitedDisplayLists;

        TextureInspectorCollectTexturesFromDisplayList(
            displayListPath, dlTextures, seenTextures, visitedDisplayLists);

        texturesReferencedByNewDisplayLists.insert(dlTextures.begin(), dlTextures.end());
    }

    std::vector<TextureInspectorRankedCandidate> ranked;
    ranked.reserve(textures.size());

    for (size_t i = 0; i < textures.size(); i++) {
        const std::string& path = textures[i];
        const std::string lowerPath = TextureInspectorToLower(path);
        const std::string group = TextureInspectorGetResourceGroup(path);

        TextureInspectorRankedCandidate candidate;
        candidate.path = path;
        candidate.originalOrder = i;
        candidate.score = 35;

        if (texturesReferencedByNewDisplayLists.contains(path)) {
            candidate.score += 45;
            candidate.reasons.push_back("referenced by new target DList");
        }

        if (path.rfind("objects/object_", 0) == 0) {
            candidate.score += 15;
            candidate.reasons.push_back("object-specific asset");
        } else if (path.rfind("scenes/", 0) == 0) {
            candidate.score += 5;
            candidate.reasons.push_back("scene asset");
        }

        auto groupCount = resourceGroupCounts.find(group);
        if (groupCount != resourceGroupCounts.end() && groupCount->second > 1) {
            candidate.score += std::min(12, (groupCount->second - 1) * 3);
            candidate.reasons.push_back("part of target resource cluster");
        }

        // The runtime recorder keeps most-recent paths first, so use only a small
        // recency bonus. It must never outweigh DList association.
        const int recencyBonus = std::max(0, 8 - static_cast<int>(i / 2));
        candidate.score += recencyBonus;
        if (recencyBonus >= 5) {
            candidate.reasons.push_back("recent in target burst");
        }

        if (lowerPath.find("gameplay_keep") != std::string::npos) {
            candidate.score -= 18;
            candidate.reasons.push_back("shared gameplay asset");
        }

        if (lowerPath.find("shadow") != std::string::npos) {
            candidate.score -= 18;
            candidate.reasons.push_back("shadow utility texture");
        }

        if (lowerPath.find("glow") != std::string::npos ||
            lowerPath.find("flare") != std::string::npos ||
            lowerPath.find("effect") != std::string::npos) {
            candidate.score -= 10;
            candidate.reasons.push_back("effect-like texture");
        }

        if (lowerPath.find("parameter_static") != std::string::npos ||
            lowerPath.find("icon_item_static") != std::string::npos ||
            lowerPath.find("map_i_static") != std::string::npos) {
            candidate.score -= 20;
            candidate.reasons.push_back("UI/static asset");
        }

        if (lowerPath.find("tlut") != std::string::npos) {
            candidate.score -= 4;
            candidate.reasons.push_back("palette/TLUT companion");
        }

        if (path.rfind("scenes/", 0) == 0 &&
            !texturesReferencedByNewDisplayLists.contains(path)) {
            candidate.score -= 8;
            candidate.reasons.push_back("unassociated scene texture");
        }

        candidate.score = std::clamp(candidate.score, 0, 100);

        if (candidate.score >= 75) {
            candidate.confidence = "HIGH";
        } else if (candidate.score >= 50) {
            candidate.confidence = "MEDIUM";
        } else {
            candidate.confidence = "LOW";
        }

        if (candidate.reasons.empty()) {
            candidate.reasons.push_back("differential-only texture");
        }

        ranked.push_back(std::move(candidate));
    }

    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        if (a.score != b.score) {
            return a.score > b.score;
        }
        return a.originalOrder < b.originalOrder;
    });

    return ranked;
}

static const char* TextureInspectorActorCategoryName(int category) {
    switch (category) {
        case ACTORCAT_SWITCH:
            return "Switch";
        case ACTORCAT_BG:
            return "Background";
        case ACTORCAT_PLAYER:
            return "Player";
        case ACTORCAT_EXPLOSIVE:
            return "Explosive";
        case ACTORCAT_NPC:
            return "NPC";
        case ACTORCAT_ENEMY:
            return "Enemy";
        case ACTORCAT_PROP:
            return "Prop";
        case ACTORCAT_ITEMACTION:
            return "Item/Action";
        case ACTORCAT_MISC:
            return "Misc";
        case ACTORCAT_BOSS:
            return "Boss";
        case ACTORCAT_DOOR:
            return "Door";
        case ACTORCAT_CHEST:
            return "Chest";
        default:
            return "Unknown";
    }
}

static constexpr float kTextureInspectorActorTargetRadiusPx = 90.0f;

static int TextureInspectorActorTargetTier(int category) {
    switch (category) {
        // Foreground subjects the player is most likely deliberately inspecting.
        case ACTORCAT_NPC:
        case ACTORCAT_ENEMY:
        case ACTORCAT_BOSS:
            return 0;

        // Interactive foreground objects.
        case ACTORCAT_PROP:
        case ACTORCAT_DOOR:
        case ACTORCAT_CHEST:
            return 1;

        // Smaller gameplay interactables.
        case ACTORCAT_SWITCH:
        case ACTORCAT_EXPLOSIVE:
            return 2;

        // Environmental actors remain targetable, but should not beat a nearby
        // foreground character merely because their origin projects a few pixels
        // closer to the exact mathematical centre of the screen.
        case ACTORCAT_BG:
            return 3;

        // Helpers/effects are lowest priority. Visible child helpers are already
        // filtered separately below when a visible parent is available.
        case ACTORCAT_ITEMACTION:
        case ACTORCAT_MISC:
            return 4;

        default:
            return 5;
    }
}

static std::vector<TextureInspectorActorScreenCandidate> TextureInspectorFindScreenCenterActors() {
    std::vector<TextureInspectorActorScreenCandidate> candidates;

    if (gPlayState == nullptr) {
        return candidates;
    }

    const float centerX = static_cast<float>(SCREEN_WIDTH) * 0.5f;
    const float centerY = static_cast<float>(SCREEN_HEIGHT) * 0.5f;

    for (int category = 0; category < ACTORCAT_MAX; category++) {
        // The player is nearly always near the centre of a third-person view and would
        // otherwise dominate the list. The inspector is intended to identify scene targets.
        if (category == ACTORCAT_PLAYER) {
            continue;
        }

        Actor* actor = gPlayState->actorCtx.actorLists[category].head;

        while (actor != nullptr) {
            // Many visible characters own small helper/effect child actors. A pure
            // centre-distance ranking can accidentally select the helper because its
            // focus point sits directly over the parent character. Prefer the visible
            // parent for Item/Action and Misc helper children.
            const bool isLikelyHelperChild =
                actor->parent != nullptr &&
                actor->parent->draw != nullptr &&
                actor->parent->isDrawn &&
                (actor->category == ACTORCAT_ITEMACTION || actor->category == ACTORCAT_MISC);

            if (actor->draw != nullptr && actor->isDrawn && !isLikelyHelperChild) {
                s16 screenX = 0;
                s16 screenY = 0;
                Actor_GetScreenPos(gPlayState, actor, &screenX, &screenY);

                const bool onScreen = screenX >= 0 && screenX <= SCREEN_WIDTH &&
                                      screenY >= 0 && screenY <= SCREEN_HEIGHT;

                if (onScreen) {
                    const float dx = static_cast<float>(screenX) - centerX;
                    const float dy = static_cast<float>(screenY) - centerY;

                    TextureInspectorActorScreenCandidate candidate;
                    candidate.actorAddress = reinterpret_cast<uintptr_t>(actor);
                    candidate.actorId = actor->id;
                    candidate.category = actor->category;
                    candidate.params = actor->params;
                    candidate.room = actor->room;
                    candidate.screenX = screenX;
                    candidate.screenY = screenY;
                    candidate.centerDistancePx = std::sqrt((dx * dx) + (dy * dy));
                    candidate.worldDistance = std::sqrt(std::max(0.0f, actor->xyzDistToPlayerSq));
                    candidates.push_back(candidate);
                }
            }

            actor = actor->next;
        }
    }

    std::stable_sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
        const bool aInsideTargetRadius = a.centerDistancePx <= kTextureInspectorActorTargetRadiusPx;
        const bool bInsideTargetRadius = b.centerDistancePx <= kTextureInspectorActorTargetRadiusPx;

        // First prefer actors that are plausibly under the player's centre-screen aim.
        if (aInsideTargetRadius != bInsideTargetRadius) {
            return aInsideTargetRadius;
        }

        if (aInsideTargetRadius && bInsideTargetRadius) {
            const int aTier = TextureInspectorActorTargetTier(a.category);
            const int bTier = TextureInspectorActorTargetTier(b.category);

            if (aTier != bTier) {
                return aTier < bTier;
            }
        }

        // Within the same targeting tier, or outside the targeting radius, preserve
        // geometric intent: closest to screen centre first, then nearest in world space.
        if (a.centerDistancePx != b.centerDistancePx) {
            return a.centerDistancePx < b.centerDistancePx;
        }
        return a.worldDistance < b.worldDistance;
    });

    return candidates;
}

static void TextureInspectorCaptureScreenCenterActorTarget() {
    gTextureInspectorLiveActorCandidates = TextureInspectorFindScreenCenterActors();

    if (gTextureInspectorLiveActorCandidates.empty()) {
        gTextureInspectorHasCapturedActorTarget = false;
        return;
    }

    const uintptr_t previousTargetAddress =
        gTextureInspectorHasCapturedActorTarget ? gTextureInspectorCapturedActorTarget.actorAddress : 0;

    gTextureInspectorCapturedActorTarget = gTextureInspectorLiveActorCandidates.front();
    gTextureInspectorHasCapturedActorTarget = true;

    if (previousTargetAddress != gTextureInspectorCapturedActorTarget.actorAddress) {
        gTextureInspectorActorScopeTextures.clear();
        gTextureInspectorActorScopeDisplayLists.clear();
        gTextureInspectorActorScopeCapturedAddress = 0;
        gTextureInspectorActorScopeAvailable = false;
        gTextureInspectorActorScopeArmed = false;
        gTextureInspectorActorScopeOpaCommandCount = 0;
        gTextureInspectorActorScopeXluCommandCount = 0;
        gTextureInspectorActorScopeRawGdlRoots = 0;
        gTextureInspectorActorScopeRawGdlVisited = 0;
    }
}

static const char* TextureInspectorActorTargetConfidence(float centerDistancePx) {
    if (centerDistancePx <= 20.0f) {
        return "HIGH";
    }
    if (centerDistancePx <= 60.0f) {
        return "MEDIUM";
    }
    return "LOW";
}

static void TextureInspectorCaptureBaselineFromRuntime() {
    gTextureInspectorBaselineTextures = TextureInspectorGetRuntimeTextureSnapshot();
    gTextureInspectorBaselineDisplayLists = TextureInspectorGetRuntimeDisplayListSnapshot();

    gTextureInspectorLastStatus =
        "Captured differential baseline: " +
        std::to_string(gTextureInspectorBaselineTextures.size()) +
        " texture(s), " +
        std::to_string(gTextureInspectorBaselineDisplayLists.size()) +
        " display list(s). Now face the target and press F8.";
}

static void TextureInspectorCaptureDifferentialFromRuntime() {
    std::vector<std::string> targetTextures = TextureInspectorGetRuntimeTextureSnapshot();
    std::vector<std::string> targetDisplayLists = TextureInspectorGetRuntimeDisplayListSnapshot();

    gTextureInspectorDifferentialTextures =
        TextureInspectorSubtractSnapshot(targetTextures, gTextureInspectorBaselineTextures);
    gTextureInspectorDifferentialDisplayLists =
        TextureInspectorSubtractSnapshot(targetDisplayLists, gTextureInspectorBaselineDisplayLists);

    gTextureInspectorRankedCandidates = TextureInspectorRankDifferentialCandidates(
        gTextureInspectorDifferentialTextures, gTextureInspectorDifferentialDisplayLists);

    gTextureInspectorUseFrozenRuntimeSnapshot = false;
    gTextureInspectorUseDifferentialSnapshot = true;

    gTextureInspectorLastStatus =
        "Differential target captured: " +
        std::to_string(gTextureInspectorDifferentialTextures.size()) +
        " new texture(s), " +
        std::to_string(gTextureInspectorDifferentialDisplayLists.size()) +
        " new display list(s).";
}

static void TextureInspectorClearDifferentialCapture() {
    gTextureInspectorBaselineTextures.clear();
    gTextureInspectorBaselineDisplayLists.clear();
    gTextureInspectorDifferentialTextures.clear();
    gTextureInspectorDifferentialDisplayLists.clear();
    gTextureInspectorRankedCandidates.clear();
    gTextureInspectorUseDifferentialSnapshot = false;

    gTextureInspectorLastStatus = "Cleared differential baseline and result.";
}

static void TextureInspectorCaptureRuntimeSnapshot() {
    gTextureInspectorFrozenRuntimeTextures = TextureInspectorGetRuntimeTextureSnapshot();
    gTextureInspectorFrozenRuntimeDisplayLists = TextureInspectorGetRuntimeDisplayListSnapshot();

    gTextureInspectorUseFrozenRuntimeSnapshot = true;
    gTextureInspectorUseDifferentialSnapshot = false;

    gTextureInspectorLastStatus =
        "Captured runtime snapshot: " +
        std::to_string(gTextureInspectorFrozenRuntimeTextures.size()) +
        " texture(s), " +
        std::to_string(gTextureInspectorFrozenRuntimeDisplayLists.size()) +
        " display list(s).";
}

static void TextureInspectorClearFrozenRuntimeSnapshot() {
    gTextureInspectorFrozenRuntimeTextures.clear();
    gTextureInspectorFrozenRuntimeDisplayLists.clear();
    gTextureInspectorUseFrozenRuntimeSnapshot = false;

    gTextureInspectorLastStatus = "Cleared frozen runtime snapshot.";
}

static void TextureInspectorStartBurstCapture(TextureInspectorBurstCapturePurpose purpose) {
    TextureInspectorRuntimeClear();

    gTextureInspectorBurstCapturePurpose = purpose;
    gTextureInspectorBurstCaptureActive = true;
    gTextureInspectorBurstCaptureFramesRemaining = gTextureInspectorBurstCaptureFrameCount;
    gTextureInspectorUseFrozenRuntimeSnapshot = false;
    gTextureInspectorUseDifferentialSnapshot = false;

    const char* purposeLabel = "snapshot";
    if (purpose == TextureInspectorBurstCapturePurpose::Baseline) {
        purposeLabel = "baseline";
    } else if (purpose == TextureInspectorBurstCapturePurpose::DifferentialTarget) {
        purposeLabel = "differential target";
    }

    gTextureInspectorLastStatus =
        std::string("Burst capture started for ") + purposeLabel + ": collecting " +
        std::to_string(gTextureInspectorBurstCaptureFrameCount) +
        " frame(s) of rendering.";
}

static void TextureInspectorAdvanceBurstCapture() {
    if (!gTextureInspectorBurstCaptureActive) {
        return;
    }

    gTextureInspectorBurstCaptureFramesRemaining--;

    if (gTextureInspectorBurstCaptureFramesRemaining <= 0) {
        switch (gTextureInspectorBurstCapturePurpose) {
            case TextureInspectorBurstCapturePurpose::Baseline:
                TextureInspectorCaptureBaselineFromRuntime();
                break;
            case TextureInspectorBurstCapturePurpose::DifferentialTarget:
                if (gTextureInspectorBaselineTextures.empty() &&
                    gTextureInspectorBaselineDisplayLists.empty()) {
                    TextureInspectorCaptureRuntimeSnapshot();
                    gTextureInspectorLastStatus +=
                        " No baseline existed, so F8 produced a normal frozen snapshot.";
                } else {
                    TextureInspectorCaptureDifferentialFromRuntime();
                }
                break;
            case TextureInspectorBurstCapturePurpose::FrozenSnapshot:
            default:
                TextureInspectorCaptureRuntimeSnapshot();
                gTextureInspectorLastStatus += " Temporal burst complete.";
                break;
        }

        gTextureInspectorBurstCaptureActive = false;
        gTextureInspectorBurstCaptureFramesRemaining = 0;
    }
}

static void TextureInspectorPollCaptureHotkey() {
#ifdef _WIN32
    // Ctrl+F8 captures a baseline burst. Plain F8 captures the target burst and
    // shows only paths that were absent from the baseline. Without a baseline,
    // plain F8 falls back to the normal frozen temporal snapshot.
    if ((GetAsyncKeyState(VK_F8) & 1) != 0) {
        const bool controlHeld = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;

        if (!controlHeld) {
            // Freeze the actor nearest the screen centre at the same moment as the target burst.
            TextureInspectorCaptureScreenCenterActorTarget();
        }

        TextureInspectorStartBurstCapture(
            controlHeld ? TextureInspectorBurstCapturePurpose::Baseline
                        : TextureInspectorBurstCapturePurpose::DifferentialTarget);
        return;
    }
#endif

    // Each game-frame update advances the temporal capture window. The runtime
    // interpreter recorder continues accumulating paths between these updates.
    TextureInspectorAdvanceBurstCapture();
}

static void RegisterTextureInspectorHotkeyHook() {
    COND_HOOK(OnGameFrameUpdate, CVAR_TEXTURE_INSPECTOR_HOTKEY_VALUE, []() {
        TextureInspectorPollCaptureHotkey();
    });
}

static RegisterShipInitFunc textureInspectorHotkeyInitFunc(
    RegisterTextureInspectorHotkeyHook,
    { CVAR_TEXTURE_INSPECTOR_HOTKEY }
);

static void TextureInspectorReloadRuntimeTextures(const std::vector<std::string>& texturePaths) {
    size_t reloadCount = 0;

    for (const std::string& texturePath : texturePaths) {
        if (texturePath.empty()) {
            continue;
        }

        TextureInspectorReloadResource(texturePath);
        reloadCount++;
    }

    gTextureInspectorLastStatus = "Reload requested for " + std::to_string(reloadCount) + " runtime texture(s).";
}
static std::vector<std::string> TextureInspectorGetLikelyCandidatePaths(int minimumScore = 50) {
    std::vector<std::string> likelyPaths;

    for (const auto& candidate : gTextureInspectorRankedCandidates) {
        if (candidate.score >= minimumScore) {
            likelyPaths.push_back(candidate.path);
        }
    }

    return likelyPaths;
}

static void DrawTextureInspectorActorTargetPanel() {
    if (!ImGui::CollapsingHeader("Screen-Centre Actor Inspector", ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }

    if (ImGui::SmallButton("Capture Centre Actor##TextureInspectorCaptureCentreActor")) {
        TextureInspectorCaptureScreenCenterActorTarget();
        if (gTextureInspectorHasCapturedActorTarget) {
            gTextureInspectorLastStatus =
                "Captured best centre-target actor: ID " +
                std::to_string(gTextureInspectorCapturedActorTarget.actorId) + ".";
        } else {
            gTextureInspectorLastStatus = "No drawn on-screen actor candidate found.";
        }
    }

    ImGui::SameLine();
    ImGui::Text("F8 freezes the best centre-target candidate at target-capture time.");

    if (gTextureInspectorHasCapturedActorTarget) {
        const auto& target = gTextureInspectorCapturedActorTarget;
        ImGui::Separator();
        ImGui::Text("Captured target: [%s] actor ID %d (0x%04X)",
                    TextureInspectorActorTargetConfidence(target.centerDistancePx),
                    target.actorId, static_cast<unsigned int>(target.actorId & 0xFFFF));
        ImGui::Text("Category: %s (%d) | Params: %d (0x%04X) | Room: %d",
                    TextureInspectorActorCategoryName(target.category), target.category,
                    target.params, static_cast<unsigned int>(target.params & 0xFFFF), target.room);
        ImGui::Text("Screen: (%d, %d) | Centre distance: %.1f px | World distance: %.1f",
                    target.screenX, target.screenY, target.centerDistancePx, target.worldDistance);
        ImGui::Text("Actor address: %p", reinterpret_cast<void*>(target.actorAddress));
        ImGui::TextDisabled(
            "Targeting radius %.0f px: foreground actors outrank Background/Item/Misc candidates inside this radius.",
            kTextureInspectorActorTargetRadiusPx);
        ImGui::TextDisabled("Helper Item/Action and Misc child actors are skipped when their visible parent is available.");
    } else {
        ImGui::Text("Captured target: none yet.");
    }

    if (gTextureInspectorHasCapturedActorTarget) {
        ImGui::Separator();
        ImGui::Text("Actor Draw-Scope Manifest");

        const bool scopeMatchesTarget =
            gTextureInspectorActorScopeAvailable &&
            gTextureInspectorActorScopeCapturedAddress == gTextureInspectorCapturedActorTarget.actorAddress;

        if (!scopeMatchesTarget) {
            ImGui::Text("Waiting for the captured actor to draw after target selection...");
        } else {
            ImGui::Text("Captured directly from this actor's POLY_OPA/POLY_XLU command spans: %zu texture(s), %zu named display list(s).",
                        gTextureInspectorActorScopeTextures.size(),
                        gTextureInspectorActorScopeDisplayLists.size());
            ImGui::TextDisabled(
                "Span diagnostics: OPA %zu cmd(s), XLU %zu cmd(s), %zu raw G_DL root(s), %zu raw DList(s) traversed.",
                gTextureInspectorActorScopeOpaCommandCount,
                gTextureInspectorActorScopeXluCommandCount,
                gTextureInspectorActorScopeRawGdlRoots,
                gTextureInspectorActorScopeRawGdlVisited);

            if (ImGui::SmallButton("Copy Actor Resources##TextureInspectorCopyActorResources")) {
                std::string joined = TextureInspectorJoinPaths(gTextureInspectorActorScopeTextures, false);
                ImGui::SetClipboardText(joined.c_str());
                gTextureInspectorLastStatus =
                    "Copied " + std::to_string(gTextureInspectorActorScopeTextures.size()) +
                    " actor-scoped resource path(s).";
            }

            ImGui::SameLine();
            if (ImGui::SmallButton("Copy Actor Alt Paths##TextureInspectorCopyActorAltPaths")) {
                std::string joined = TextureInspectorJoinPaths(gTextureInspectorActorScopeTextures, true);
                ImGui::SetClipboardText(joined.c_str());
                gTextureInspectorLastStatus =
                    "Copied " + std::to_string(gTextureInspectorActorScopeTextures.size()) +
                    " actor-scoped alt path(s).";
            }

            ImGui::SameLine();
            if (ImGui::SmallButton("Create Actor Folders##TextureInspectorCreateActorFolders")) {
                TextureInspectorCreateAllLooseAltFolders(gTextureInspectorActorScopeTextures);
            }

            ImGui::SameLine();
            if (ImGui::SmallButton("Reload Actor Textures##TextureInspectorReloadActorTextures")) {
                TextureInspectorReloadRuntimeTextures(gTextureInspectorActorScopeTextures);
            }

            if (ImGui::CollapsingHeader("Actor-scoped textures", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::Indent();
                for (size_t i = 0; i < gTextureInspectorActorScopeTextures.size(); i++) {
                    const std::string& path = gTextureInspectorActorScopeTextures[i];
                    ImGui::Text("%zu. %s", i + 1, path.c_str());
                    DrawTextureInspectorButtons(path.c_str(), "ActorScopeTexture" + std::to_string(i));
                    ImGui::Separator();
                }
                if (gTextureInspectorActorScopeTextures.empty()) {
                    ImGui::Text("No OTR texture references were found in this actor draw span.");
                }
                ImGui::Unindent();
            }

            if (ImGui::CollapsingHeader("Actor-scoped root display lists")) {
                ImGui::Indent();
                for (size_t i = 0; i < gTextureInspectorActorScopeDisplayLists.size(); i++) {
                    const std::string& path = gTextureInspectorActorScopeDisplayLists[i];
                    ImGui::Text("%zu. %s", i + 1, path.c_str());
                    ImGui::SameLine();
                    if (ImGui::SmallButton(("Copy DL##TextureInspectorActorScopeDL" + std::to_string(i)).c_str())) {
                        ImGui::SetClipboardText(path.c_str());
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton(("Select DL##TextureInspectorActorScopeSelectDL" +
                                            std::to_string(i)).c_str())) {
                        activeDisplayList = path;
                        gTextureInspectorLastStatus = "Selected actor-scoped display list: " + path;
                    }
                }
                if (gTextureInspectorActorScopeDisplayLists.empty()) {
                    ImGui::Text("No named OTR display-list references were emitted directly by this actor.");
                }
                ImGui::Unindent();
            }
        }
    }

    gTextureInspectorLiveActorCandidates = TextureInspectorFindScreenCenterActors();

    if (ImGui::CollapsingHeader("Live centre-ranked actor candidates")) {
        const size_t limit = std::min<size_t>(8, gTextureInspectorLiveActorCandidates.size());
        ImGui::Indent();

        for (size_t i = 0; i < limit; i++) {
            const auto& candidate = gTextureInspectorLiveActorCandidates[i];
            ImGui::Text("%zu. [%s] ID %d (0x%04X) | %s | tier %d | centre %.1f px | world %.1f",
                        i + 1, TextureInspectorActorTargetConfidence(candidate.centerDistancePx),
                        candidate.actorId, static_cast<unsigned int>(candidate.actorId & 0xFFFF),
                        TextureInspectorActorCategoryName(candidate.category),
                        TextureInspectorActorTargetTier(candidate.category),
                        candidate.centerDistancePx, candidate.worldDistance);
            ImGui::Text("   screen (%d, %d), params 0x%04X, room %d, address %p",
                        candidate.screenX, candidate.screenY,
                        static_cast<unsigned int>(candidate.params & 0xFFFF), candidate.room,
                        reinterpret_cast<void*>(candidate.actorAddress));
        }

        if (limit == 0) {
            ImGui::Text("No drawn on-screen actor candidates.");
        }

        ImGui::Unindent();
    }

    ImGui::Separator();
}

static void DrawTextureInspectorRankedCandidates() {
    if (gTextureInspectorRankedCandidates.empty()) {
        return;
    }

    if (!ImGui::CollapsingHeader("Probable Target Resources", ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }

    std::vector<std::string> likelyPaths = TextureInspectorGetLikelyCandidatePaths();

    ImGui::Text(
        "Ranked from differential-only textures. HIGH/MEDIUM candidates: %zu of %zu.",
        likelyPaths.size(), gTextureInspectorRankedCandidates.size());

    if (ImGui::SmallButton("Copy Likely Resources##TextureInspectorCopyLikelyResources")) {
        std::string joined = TextureInspectorJoinPaths(likelyPaths, false);
        ImGui::SetClipboardText(joined.c_str());
        gTextureInspectorLastStatus =
            "Copied " + std::to_string(likelyPaths.size()) + " ranked likely resource path(s).";
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Copy Likely Alt Paths##TextureInspectorCopyLikelyAltPaths")) {
        std::string joined = TextureInspectorJoinPaths(likelyPaths, true);
        ImGui::SetClipboardText(joined.c_str());
        gTextureInspectorLastStatus =
            "Copied " + std::to_string(likelyPaths.size()) + " ranked likely alt path(s).";
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Create Likely Folders##TextureInspectorCreateLikelyFolders")) {
        TextureInspectorCreateAllLooseAltFolders(likelyPaths);
    }

    ImGui::Separator();
    ImGui::Indent();

    const size_t candidateLimit = std::min<size_t>(12, gTextureInspectorRankedCandidates.size());

    for (size_t i = 0; i < candidateLimit; i++) {
        const auto& candidate = gTextureInspectorRankedCandidates[i];
        const std::string reasons = TextureInspectorJoinReasons(candidate.reasons);

        ImGui::Text("%zu. [%s %d] %s", i + 1, candidate.confidence.c_str(),
                    candidate.score, candidate.path.c_str());
        ImGui::TextWrapped("Why: %s", reasons.c_str());

        DrawTextureInspectorButtons(
            candidate.path.c_str(), "RankedCandidate" + std::to_string(i));

        ImGui::Separator();
    }

    ImGui::Unindent();
}

static void DrawTextureInspectorRuntimeProbe() {
    ImGui::Separator();

    ImGui::Text("Runtime Texture Probe");

    ImGui::SameLine();

    if (ImGui::SmallButton("Capture Snapshot##TextureInspectorCaptureRuntimeSnapshot")) {
        TextureInspectorCaptureRuntimeSnapshot();
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Capture Burst##TextureInspectorCaptureBurst")) {
        TextureInspectorStartBurstCapture(TextureInspectorBurstCapturePurpose::FrozenSnapshot);
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Capture Baseline Burst##TextureInspectorCaptureBaselineBurst")) {
        TextureInspectorStartBurstCapture(TextureInspectorBurstCapturePurpose::Baseline);
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Capture Target Diff##TextureInspectorCaptureTargetDiff")) {
        TextureInspectorStartBurstCapture(TextureInspectorBurstCapturePurpose::DifferentialTarget);
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Use Live##TextureInspectorUseLiveRuntimeSnapshot")) {
        gTextureInspectorUseFrozenRuntimeSnapshot = false;
        gTextureInspectorUseDifferentialSnapshot = false;
        gTextureInspectorLastStatus = "Using live runtime probe.";
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Use Frozen##TextureInspectorUseFrozenRuntimeSnapshot")) {
        if (!gTextureInspectorFrozenRuntimeTextures.empty() || !gTextureInspectorFrozenRuntimeDisplayLists.empty()) {
            gTextureInspectorUseFrozenRuntimeSnapshot = true;
            gTextureInspectorUseDifferentialSnapshot = false;
            gTextureInspectorLastStatus = "Using frozen runtime snapshot.";
        } else {
            gTextureInspectorLastStatus = "No frozen runtime snapshot available.";
        }
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Use Differential##TextureInspectorUseDifferentialSnapshot")) {
        if (!gTextureInspectorDifferentialTextures.empty() ||
            !gTextureInspectorDifferentialDisplayLists.empty()) {
            gTextureInspectorUseFrozenRuntimeSnapshot = false;
            gTextureInspectorUseDifferentialSnapshot = true;
            gTextureInspectorLastStatus = "Using differential target result.";
        } else {
            gTextureInspectorLastStatus = "No differential result available.";
        }
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Clear Differential##TextureInspectorClearDifferential")) {
        TextureInspectorClearDifferentialCapture();
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Clear Frozen##TextureInspectorClearFrozenRuntimeSnapshot")) {
        TextureInspectorClearFrozenRuntimeSnapshot();
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Clear Runtime Probe##TextureInspectorRuntimeClear")) {
        TextureInspectorRuntimeClear();
        gTextureInspectorLastStatus = "Cleared live runtime probe.";
    }

    ImGui::SetNextItemWidth(180.0f);
    if (ImGui::SliderInt("Burst capture frames##TextureInspectorBurstFrames",
                         &gTextureInspectorBurstCaptureFrameCount, 1, 30)) {
        if (gTextureInspectorBurstCaptureFrameCount < 1) {
            gTextureInspectorBurstCaptureFrameCount = 1;
        }
    }

    const char* textureInspectorModeLabel = gTextureInspectorUseDifferentialSnapshot
                                                ? "Differential target"
                                                : (gTextureInspectorUseFrozenRuntimeSnapshot ? "Frozen snapshot"
                                                                                             : "Live runtime");
    ImGui::Text("Mode: %s", textureInspectorModeLabel);
    ImGui::Text("Differential baseline: %zu texture(s), %zu display list(s)",
                gTextureInspectorBaselineTextures.size(),
                gTextureInspectorBaselineDisplayLists.size());
    ImGui::Text("Differential result: %zu texture(s), %zu display list(s)",
                gTextureInspectorDifferentialTextures.size(),
                gTextureInspectorDifferentialDisplayLists.size());

    DrawTextureInspectorActorTargetPanel();

    if (gTextureInspectorUseDifferentialSnapshot) {
        DrawTextureInspectorRankedCandidates();
    }

    if (gTextureInspectorBurstCaptureActive) {
        ImGui::Text("Burst capture: ACTIVE - %d frame(s) remaining",
                    gTextureInspectorBurstCaptureFramesRemaining);
    } else {
        ImGui::Text("Burst capture: idle");
    }

    ImGui::Text("Hotkeys: Ctrl+F8 = capture baseline burst; F8 = capture target and show baseline difference");

    int textureCount = TextureInspectorRuntimeGetTextureCount();

    std::vector<std::string> liveRuntimeSnapshot = TextureInspectorGetRuntimeTextureSnapshot();
    std::vector<std::string> liveRuntimeDisplayLists = TextureInspectorGetRuntimeDisplayListSnapshot();

    const std::vector<std::string>& runtimeSnapshot =
        gTextureInspectorUseDifferentialSnapshot
            ? gTextureInspectorDifferentialTextures
            : (gTextureInspectorUseFrozenRuntimeSnapshot ? gTextureInspectorFrozenRuntimeTextures
                                                         : liveRuntimeSnapshot);

    const std::vector<std::string>& runtimeDisplayLists =
        gTextureInspectorUseDifferentialSnapshot
            ? gTextureInspectorDifferentialDisplayLists
            : (gTextureInspectorUseFrozenRuntimeSnapshot ? gTextureInspectorFrozenRuntimeDisplayLists
                                                         : liveRuntimeDisplayLists);

    if (ImGui::SmallButton("Copy Runtime Resources##TextureInspectorCopyRuntimeResources")) {
        std::string allResourcePaths = TextureInspectorJoinPaths(runtimeSnapshot, false);
        ImGui::SetClipboardText(allResourcePaths.c_str());
        gTextureInspectorLastStatus = "Copied " + std::to_string(runtimeSnapshot.size()) + " runtime resource path(s).";
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Copy Runtime Alt Paths##TextureInspectorCopyRuntimeAltPaths")) {
        std::string allAltPaths = TextureInspectorJoinPaths(runtimeSnapshot, true);
        ImGui::SetClipboardText(allAltPaths.c_str());
        gTextureInspectorLastStatus = "Copied " + std::to_string(runtimeSnapshot.size()) + " runtime alt path(s).";
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Create Runtime Folders##TextureInspectorCreateRuntimeFolders")) {
        TextureInspectorCreateAllLooseAltFolders(runtimeSnapshot);
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Reload Runtime Textures##TextureInspectorReloadRuntimeTextures")) {
        TextureInspectorReloadRuntimeTextures(runtimeSnapshot);
    }

    ImGui::SameLine();

    if (ImGui::SmallButton("Open Dev Alt Root##TextureInspectorRuntimeOpenDevAltRoot")) {
        TextureInspectorOpenFolder(TextureInspectorGetDevAltRoot());
    }

    if (!gTextureInspectorLastStatus.empty()) {
        ImGui::Text("Status: %s", gTextureInspectorLastStatus.c_str());
    }

    ImGui::Text("Recently rendered textures: %d live / %zu active snapshot", textureCount, runtimeSnapshot.size());

    ImGui::Indent();

    int textureLimit = runtimeSnapshot.size() < 24 ? static_cast<int>(runtimeSnapshot.size()) : 24;

    for (int i = 0; i < textureLimit; i++) {
        const char* texturePath = runtimeSnapshot[i].c_str();

        if (texturePath == nullptr || texturePath[0] == '\0') {
            continue;
        }

        ImGui::Text("%d. %s", i + 1, texturePath);

        DrawTextureInspectorButtons(texturePath, "RuntimeTexture" + std::to_string(i));

        ImGui::Separator();
    }

    ImGui::Unindent();

    if (ImGui::CollapsingHeader("Recently rendered display lists")) {
        ImGui::Indent();

        int displayListLimit = runtimeDisplayLists.size() < 24 ? static_cast<int>(runtimeDisplayLists.size()) : 24;

        for (int i = 0; i < displayListLimit; i++) {
            const char* displayListPath = runtimeDisplayLists[i].c_str();

            if (displayListPath == nullptr || displayListPath[0] == '\0') {
                continue;
            }

            ImGui::Text("%d. %s", i + 1, displayListPath);

            ImGui::SameLine();

            if (ImGui::SmallButton(("Copy DL##TextureInspectorRuntimeDL" + std::to_string(i)).c_str())) {
                ImGui::SetClipboardText(displayListPath);
                gTextureInspectorLastStatus = std::string("Copied display list: ") + displayListPath;
            }

            ImGui::SameLine();

            if (ImGui::SmallButton(("Select DL##TextureInspectorRuntimeSelectDL" + std::to_string(i)).c_str())) {
                activeDisplayList = displayListPath;
                gTextureInspectorLastStatus = std::string("Selected runtime display list: ") + displayListPath;
            }
        }

        ImGui::Unindent();
    }

    ImGui::Separator();
}

void DLViewerWindow::DrawElement() {
    ImGui::BeginDisabled(CVarGetInteger(CVAR_SETTING("DisableChanges"), 0));
    ImGui::Text("Texture Inspector MVP: code edit confirmed");
    ImGui::Separator();
	DrawTextureInspectorRuntimeProbe();
    // Debounce the search field as listing otr files is expensive
    UIWidgets::PushStyleInput(THEME_COLOR);
    ImGui::PushFont(OTRGlobals::Instance->fontMonoLarger);

    if (ImGui::InputText("Search Display Lists", searchString, ARRAY_COUNT(searchString))) {
        doSearch = true;
        searchDebounceFrames = 30;
    }
    UIWidgets::PopStyleInput();

    if (doSearch) {
        if (searchDebounceFrames == 0) {
            doSearch = false;
            PerformDisplayListSearch();
        }

        searchDebounceFrames--;
    }

    UIWidgets::PushStyleCombobox(THEME_COLOR);
    if (ImGui::BeginCombo("Active Display List", activeDisplayList.c_str())) {
        for (size_t i = 0; i < displayListSearchResults.size(); i++) {
            if (ImGui::Selectable(displayListSearchResults[i].c_str())) {
                activeDisplayList = displayListSearchResults[i];
                break;
            }
        }
        ImGui::EndCombo();
    }
    UIWidgets::PopStyleCombobox();

    if (activeDisplayList == "") {
        ImGui::PopFont();
        ImGui::EndDisabled();
        return;
    }

    try {
        auto res = std::static_pointer_cast<Fast::DisplayList>(
            Ship::Context::GetRawInstance()->GetResourceManager()->LoadResource(activeDisplayList));

        if (res->GetInitData()->Type != static_cast<uint32_t>(Fast::ResourceType::DisplayList)) {
            ImGui::Text("Resource type is not a Display List. Please choose another.");
            ImGui::PopFont();
            ImGui::EndDisabled();
            return;
        }

        ImGui::Text("Total Instruction Size: %lu", res->Instructions.size());
        std::vector<std::string> textureInspectorFoundTextures;
        std::set<std::string> textureInspectorSeenTextures;
        std::set<std::string> textureInspectorVisitedDisplayLists;

        TextureInspectorCollectTexturesFromDisplayList(activeDisplayList, textureInspectorFoundTextures,
                                                       textureInspectorSeenTextures,
                                                       textureInspectorVisitedDisplayLists);

        ImGui::Separator();

        if (textureInspectorFoundTextures.empty()) {
            ImGui::Text("Texture Inspector: no OTR texture refs found in this display list.");
        } else {
            ImGui::Text("Texture Inspector: %zu texture(s) found across %zu display list(s).",
                        textureInspectorFoundTextures.size(), textureInspectorVisitedDisplayLists.size());
            if (ImGui::SmallButton("Copy All Resources##TextureInspectorCopyAllResources")) {
                std::string allResourcePaths = TextureInspectorJoinPaths(textureInspectorFoundTextures, false);
                ImGui::SetClipboardText(allResourcePaths.c_str());
                gTextureInspectorLastStatus = "Copied all resource paths.";
            }

            ImGui::SameLine();

            if (ImGui::SmallButton("Copy All Alt Paths##TextureInspectorCopyAllAltPaths")) {
                std::string allAltPaths = TextureInspectorJoinPaths(textureInspectorFoundTextures, true);
                ImGui::SetClipboardText(allAltPaths.c_str());
                gTextureInspectorLastStatus = "Copied all alt paths.";
            }

            ImGui::SameLine();

            if (ImGui::SmallButton("Create All Folders##TextureInspectorCreateAllFolders")) {
                TextureInspectorCreateAllLooseAltFolders(textureInspectorFoundTextures);
            }

            ImGui::SameLine();

            if (ImGui::SmallButton("Open Dev Alt Root##TextureInspectorOpenDevAltRoot")) {
                TextureInspectorOpenFolder(TextureInspectorGetDevAltRoot());
            }
            ImGui::Indent();

            for (size_t textureIndex = 0; textureIndex < textureInspectorFoundTextures.size(); textureIndex++) {
                const std::string& texturePath = textureInspectorFoundTextures[textureIndex];

                ImGui::Text("%zu. %s", textureIndex + 1, texturePath.c_str());

                DrawTextureInspectorButtons(texturePath.c_str(), "Summary" + std::to_string(textureIndex));

                ImGui::Separator();
            }

            ImGui::Unindent();
        }

        ImGui::Separator();
        for (size_t i = 0; i < res->Instructions.size(); i++) {
            std::string id = "##CMD" + std::to_string(i);
            Gfx* gfx = (Gfx*)&res->Instructions[i];
            int cmd = static_cast<int>(gfx->words.w0 >> 24);
            if (cmdMap.find(cmd) == cmdMap.end())
                continue;

            std::string cmdLabel = cmdMap.at(cmd);

            ImGui::BeginGroup();
            ImGui::PushItemWidth(25.0f);
            ImGui::Text("%lu", i);
            ImGui::PopItemWidth();
            ImGui::SameLine();
            ImGui::PushItemWidth(175.0f);

            UIWidgets::PushStyleCombobox(THEME_COLOR);
            if (ImGui::BeginCombo(("CMD" + id).c_str(), cmdLabel.c_str())) {
                if (ImGui::Selectable("gsDPSetPrimColor") && cmd != G_SETPRIMCOLOR) {
                    *gfx = gsDPSetPrimColor(0, 0, 0, 0, 0, 255);
                }
                if (ImGui::Selectable("gsDPSetEnvColor")) {
                    *gfx = gsDPSetEnvColor(0, 0, 0, 255);
                }
                if (ImGui::Selectable("gsDPPipeSync")) {
                    *gfx = gsDPPipeSync();
                }
                if (ImGui::Selectable("gsSPGrayscale")) {
                    *gfx = gsSPGrayscale(true);
                }
                if (ImGui::Selectable("gsDPSetGrayscaleColor")) {
                    *gfx = gsDPSetGrayscaleColor(0, 0, 0, 255);
                }
                ImGui::EndCombo();
            }
            UIWidgets::PopStyleCombobox();

            ImGui::PopItemWidth();

            if (cmd == G_SETPRIMCOLOR || cmd == G_SETINTENSITY || cmd == G_SETENVCOLOR) {
                uint8_t r = _SHIFTR(gfx->words.w1, 24, 8);
                uint8_t g = _SHIFTR(gfx->words.w1, 16, 8);
                uint8_t b = _SHIFTR(gfx->words.w1, 8, 8);
                uint8_t a = _SHIFTR(gfx->words.w1, 0, 8);
                ImGui::PushItemWidth(30.0f);
                ImGui::SameLine();
                if (ImGui::InputScalar(("r" + id).c_str(), ImGuiDataType_U8, &r)) {
                    gfx->words.w1 = _SHIFTL(r, 24, 8) | _SHIFTL(g, 16, 8) | _SHIFTL(b, 8, 8) | _SHIFTL(a, 0, 8);
                }
                ImGui::SameLine();
                if (ImGui::InputScalar(("g" + id).c_str(), ImGuiDataType_U8, &g)) {
                    gfx->words.w1 = _SHIFTL(r, 24, 8) | _SHIFTL(g, 16, 8) | _SHIFTL(b, 8, 8) | _SHIFTL(a, 0, 8);
                }
                ImGui::SameLine();
                if (ImGui::InputScalar(("b" + id).c_str(), ImGuiDataType_U8, &b)) {
                    gfx->words.w1 = _SHIFTL(r, 24, 8) | _SHIFTL(g, 16, 8) | _SHIFTL(b, 8, 8) | _SHIFTL(a, 0, 8);
                }
                ImGui::SameLine();
                if (ImGui::InputScalar(("a" + id).c_str(), ImGuiDataType_U8, &a)) {
                    gfx->words.w1 = _SHIFTL(r, 24, 8) | _SHIFTL(g, 16, 8) | _SHIFTL(b, 8, 8) | _SHIFTL(a, 0, 8);
                }
                ImGui::PopItemWidth();
            }
            if (cmd == G_RDPPIPESYNC) {}
            if (cmd == G_SETGRAYSCALE) {
                bool* state = (bool*)&gfx->words.w1;
                ImGui::SameLine();
                UIWidgets::PushStyleCheckbox(THEME_COLOR);
                if (ImGui::Checkbox(("state" + id).c_str(), state)) {
                    //
                }
                UIWidgets::PopStyleCheckbox();
            }
            if (cmd == G_SETTILE) {
                ImGui::SameLine();
                ImGui::Text("FMT: %u", _SHIFTR(gfx->words.w0, 21, 3));
                ImGui::SameLine();
                ImGui::Text("SIZ: %u", _SHIFTR(gfx->words.w0, 19, 2));
                ImGui::SameLine();
                ImGui::Text("LINE: %u", _SHIFTR(gfx->words.w0, 9, 9));
                ImGui::SameLine();
                ImGui::Text("TMEM: %u", _SHIFTR(gfx->words.w0, 0, 9));
                ImGui::SameLine();
                ImGui::Text("TILE: %u", _SHIFTR(gfx->words.w1, 24, 3));
                ImGui::SameLine();
                ImGui::Text("PAL: %u", _SHIFTR(gfx->words.w1, 20, 4));
                ImGui::SameLine();
                ImGui::Text("CMT: %u", _SHIFTR(gfx->words.w1, 18, 2));
                ImGui::SameLine();
                ImGui::Text("MASKT: %u", _SHIFTR(gfx->words.w1, 14, 4));
                ImGui::SameLine();
                ImGui::Text("SHIFT: %u", _SHIFTR(gfx->words.w1, 10, 4));
                ImGui::SameLine();
                ImGui::Text("CMS: %u", _SHIFTR(gfx->words.w1, 8, 2));
                ImGui::SameLine();
                ImGui::Text("MASKS: %u", _SHIFTR(gfx->words.w1, 4, 4));
                ImGui::SameLine();
                ImGui::Text("SHIFTS: %u", _SHIFTR(gfx->words.w1, 0, 4));
            }
            if (cmd == G_SETTIMG) {
                ImGui::SameLine();
                ImGui::Text("FMT: %u", _SHIFTR(gfx->words.w0, 21, 3));
                ImGui::SameLine();
                ImGui::Text("SIZ: %u", _SHIFTR(gfx->words.w0, 19, 2));
                ImGui::SameLine();
                ImGui::Text("WIDTH: %u", _SHIFTR(gfx->words.w0, 0, 10));
                ImGui::SameLine();
            }
            if (cmd == G_SETTIMG_OTR_HASH) {
                gfx++;
                uint64_t hash = ((uint64_t)gfx->words.w0 << 32) + (uint64_t)gfx->words.w1;
                const char* fileName = ResourceGetNameByCrc(hash);
                gfx--;
                ImGui::SameLine();
                ImGui::Text("FMT: %u", _SHIFTR(gfx->words.w0, 21, 3));
                ImGui::SameLine();
                ImGui::Text("SIZ: %u", _SHIFTR(gfx->words.w0, 19, 2));
                ImGui::SameLine();
                ImGui::Text("WIDTH: %u", _SHIFTR(gfx->words.w0, 0, 10));
                ImGui::SameLine();
                ImGui::Text("Texture Name: %s", fileName != nullptr ? fileName : "<unknown>");

                DrawTextureInspectorButtons(fileName, id);
            }
            if (cmd == G_SETTIMG_OTR_FILEPATH) {
                char* fileName = (char*)gfx->words.w1;
                gfx++;
                ImGui::SameLine();
                ImGui::Text("FMT: %u", _SHIFTR(gfx->words.w0, 21, 3));
                ImGui::SameLine();
                ImGui::Text("SIZ: %u", _SHIFTR(gfx->words.w0, 19, 2));
                ImGui::SameLine();
                ImGui::Text("WIDTH: %u", _SHIFTR(gfx->words.w0, 0, 10));
                ImGui::SameLine();
                ImGui::Text("Texture Name: %s", fileName != nullptr ? fileName : "<unknown>");

                DrawTextureInspectorButtons(fileName, id);
            }
            if (cmd == G_VTX) {
                ImGui::SameLine();
                ImGui::Text("Num VTX: %u", _SHIFTR(gfx->words.w0, 12, 8));
                ImGui::SameLine();
                ImGui::Text("Offset: %u", _SHIFTR(gfx->words.w0, 1, 7) - _SHIFTR(gfx->words.w0, 12, 8));
            }
            if (cmd == G_VTX_OTR_HASH) {
                gfx++;
                uint64_t hash = ((uint64_t)gfx->words.w0 << 32) + (uint64_t)gfx->words.w1;
                const char* fileName = ResourceGetNameByCrc(hash);

                gfx--;
                ImGui::SameLine();
                ImGui::Text("Num VTX: %u", _SHIFTR(gfx->words.w0, 12, 8));
                ImGui::SameLine();
                ImGui::Text("Offset: %u", _SHIFTR(gfx->words.w0, 1, 7) - _SHIFTR(gfx->words.w0, 12, 8));

                ImGui::SameLine();
                ImGui::Text("Vertex Name: %s", fileName);
            }
            if (cmd == G_VTX_OTR_FILEPATH) {
                char* fileName = (char*)gfx->words.w1;

                gfx++;
                ImGui::SameLine();
                ImGui::Text("Num VTX: %u", _SHIFTR(gfx->words.w0, 12, 8));
                ImGui::SameLine();
                ImGui::Text("Offset: %u", _SHIFTR(gfx->words.w0, 1, 7) - _SHIFTR(gfx->words.w0, 12, 8));

                ImGui::SameLine();
                ImGui::Text("Vertex Name: %s", fileName);
            }
            if (cmd == G_DL) {}
            if (cmd == G_DL_OTR_HASH) {
                gfx++;
                uint64_t hash = ((uint64_t)gfx->words.w0 << 32) + (uint64_t)gfx->words.w1;
                const char* fileName = ResourceGetNameByCrc(hash);
                ImGui::SameLine();
                ImGui::Text("DL Name: %s", fileName);
            }
            if (cmd == G_DL_OTR_FILEPATH) {
                char* fileName = (char*)gfx->words.w1;
                ImGui::SameLine();
                ImGui::Text("DL Name: %s", fileName);
            }

            // Skip second half of instructions that are over 128-bit wide
            if (cmd == G_SETTIMG_OTR_HASH || cmd == G_DL_OTR_HASH || cmd == G_VTX_OTR_HASH || cmd == G_BRANCH_Z_OTR ||
                cmd == G_MARKER || cmd == G_MTX_OTR) {
                i++;
                ImGui::Text("%lu - Reserved - Second half of %s", i, cmdLabel.c_str());
            }
            ImGui::EndGroup();
        }
    } catch ([[maybe_unused]] const std::exception& e) { ImGui::Text("Error displaying DL instructions."); }

    ImGui::PopFont();
    ImGui::EndDisabled();
}

void DLViewerWindow::InitElement() {
    PerformDisplayListSearch();
}
