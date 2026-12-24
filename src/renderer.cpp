#include "renderer.h"
#include "collision.h"
#include "history.h"
#include "audio.h"
#include "landing.h"
#include "gestureInput.h"
#include "lensForward.h"
#include "dynamics.h"
#include "physicsObject.h"
#include "units.h"
#include "cloudObject.h"

#include <cstring>
#include <optional>
#include <ctime>
#include <cctype>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <thread>
#include <chrono>
#include <map>

#include <stb_image.h>
#include "json.hpp"

#include "imgui.h"
#include "imgui_internal.h"
#include <unordered_set>
#include <unordered_map>
#include "uiScale.h"
#include "uiRows.h"
#include "kindPalette.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

double gFrameGpuMs = 0.0, gFrameCpuMs = 0.0, gFrameBusyMs = 0.0;
unsigned gFrameGpuSerial = 0;
extern float gSoftScale;
extern int   gSoftTurns;
extern long  gSoftTurnFrame;
bool ClearColorInParts(int which, int w, int h);

// The frame a viewport click last chose something: the Scene list scrolls to
// the chosen row on that frame and the next.
static int gSceneScrollFrame = -10;
static bool gSceneRowGray = false;   // the Scene list is showing a search cursor, not the selection: light gray
static bool SceneScrollWanted() { return ImGui::GetFrameCount() - gSceneScrollFrame <= 1; }

// File-level pointer so the C-style GLFW scroll callback can reach the Renderer.
static Renderer* g_scrollReceiver = nullptr;

static void scrollCallback(GLFWwindow* /*window*/, double /*xoffset*/, double yoffset) {
  // Let ImGui handle scroll first if it wants it
  ImGuiIO& io = ImGui::GetIO();
  if (g_scrollReceiver) ++g_scrollReceiver->scrollEvents;
  if (io.WantCaptureMouse) return;

  if (g_scrollReceiver) {
    // Accumulate; UpdateInputs eases it in (smooth, with momentum) and decides
    // FOV-narrow vs forward-dolly. +yoffset = scroll up = zoom in.
    g_scrollReceiver->zoomScrollAccum += yoffset;
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// InitWindow
// ─────────────────────────────────────────────────────────────────────────────
bool Renderer::InitWindow(
  const char* wName, int wheight, int wwidth)
{
  if (!glfwInit()) return false;

  glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
  glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
  glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
  glfwWindowHint(GLFW_DEPTH_BITS, 24);
  // WIN_FIXED=1 (harness): a window that cannot be resized, which a tiling
  // compositor leaves at the size asked for (WIN_W / WIN_H) instead of
  // fitting it into half the screen beside the terminal that started it.
  if (std::getenv("WIN_FIXED")) glfwWindowHint(GLFW_RESIZABLE, GLFW_FALSE);

  // WIN_FULL=1 (harness): the whole screen, as the compositor's own
  // fullscreen key gives it.
  GLFWmonitor* fullOn = std::getenv("WIN_FULL") ? glfwGetPrimaryMonitor() : nullptr;
  if (fullOn) if (const GLFWvidmode* vm = glfwGetVideoMode(fullOn)) { wheight = vm->width; wwidth = vm->height; }
  window = glfwCreateWindow(wheight, wwidth, wName, fullOn, nullptr);
  if (!window) { glfwTerminate(); return false; }

  glfwMakeContextCurrent(window);
  glfwSwapInterval(1);
  gladLoadGL(glfwGetProcAddress);

  // Register scroll callback for FOV zoom
  g_scrollReceiver = this;
  glfwSetScrollCallback(window, scrollCallback);
  gesture::Init(window);

  int fbw, fbh;
  glfwGetFramebufferSize(window, &fbw, &fbh);
  glViewport(0, 0, fbw, fbh);
  // ── Depth is REVERSED-Z in a 32-bit FLOAT buffer ──
  // A 24-bit fixed buffer with the classic z = 1 - n/d mapping resolves
  // d^2/(n*2^24). With the near plane following the NEAREST surface, a planet
  // being looked at from further away lands in ONE depth bucket: its far side
  // z-fights through its near side, and a ring depth-tested against it leaks
  // through the body in triangle-shaped patches. No near-plane rule fixes that
  // (n = d/10 still gives one bucket at 10 AU), so the MAPPING changed: depth
  // is n/d, near -> 1, far -> 0, in a float buffer, which holds ~1e-7 RELATIVE
  // precision at any distance, independent of the near plane.
  // Everything that touches the convention must agree: the two projection
  // builders (RenderedObject::perspective, ProceduralGenWindow::buildProj),
  // the depth funcs (GREATER/GEQUAL, never LESS/LEQUAL), clear depth 0, and
  // GL_DEPTH_COMPONENT32F on every depth attachment. The ray tracers are
  // compute shaders reading only uProj[0][0]/[1][1], so they are unaffected.
  glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
  glClearDepth(0.0);
  glDepthFunc(GL_GREATER);
  glEnable(GL_DEPTH_TEST);

  // ── ImGui setup ──
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  // Keyboard nav is intentionally OFF: arrow keys drive the camera, and
  // enabling it made them double as UI focus navigation (stepping the object
  // selection). Text input still works via WantTextInput.
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;

  // Monospace font: bundled DejaVu Sans Mono, ImGui default as fallback
  uiMonoFont = io.Fonts->AddFontFromFileTTF("assets/fonts/DejaVuSansMono.ttf", 14.0f);
  if (!uiMonoFont) uiMonoFont = io.Fonts->AddFontDefault();
  // Inter: the modern themes and all of exploration.
  uiSansFont  = io.Fonts->AddFontFromFileTTF("assets/fonts/Inter-Regular.ttf", 14.0f);
  exploreFont = uiSansFont;

  // Theme from settings.json
  LoadAppSettings();
  ApplyTheme(appTheme);

  ImGui_ImplGlfw_InitForOpenGL(window, true);
  ImGui_ImplOpenGL3_Init("#version 460");

  // ── Compute shader raytracer + blit setup ──
  InitComputeShader();

  initialised = true;
  return true;
}

float Em(float px) { return px * ImGui::GetFontSize() / 14.0f; }

// What is round a tab's name in the floating panels, which makes the strip of
// tabs its height; 0 = ImGui's own tabs (the terminal themes, the harness).
static ImVec2 gTabPad(0.0f, 0.0f);
static float  gTabPadFit = 14.0f;                            // as wide as the fullest panel has room for
bool TabBegin(const char* name, bool* open, int flags) {
  const bool tall = gTabPad.y > 0.0f;
  if (tall) ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, gTabPad);      // the title's height is worked out in Begin
  const bool shown = ImGui::Begin(name, open, flags);
  if (tall) ImGui::PopStyleVar();
  return shown;
}
// A row of the little menu beside a body: as wide as the menu. tick: -1 = none,
// else its box, at the right end.
static bool MenuRow(const char* label, float w, int tick = -1) {
  ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Em(11.0f), Em(7.0f)));
  const bool hit = ImGui::Button(label, ImVec2(w, 0.0f));
  ImGui::PopStyleVar(2);
  if (tick >= 0) {
    const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
    const float b = std::floor(Em(16.0f)), in = std::floor((r1.y - r0.y - b) * 0.5f);
    const ImVec2 a(std::floor(r1.x - in - b), std::floor(r0.y + in));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float round = std::min(ImGui::GetStyle().FrameRounding, Em(4.0f));
    dl->AddRectFilled(a, ImVec2(a.x + b, a.y + b), ImGui::GetColorU32(ImGuiCol_Text, 0.10f), round);
    if (tick) ImGui::RenderCheckMark(dl, ImVec2(a.x + Em(3.0f), a.y + Em(3.0f)), ImGui::GetColorU32(ImGuiCol_CheckMark), b - Em(6.0f));
  }
  return hit;
}
static float MenuW(const char* name, float before = 0.0f) {
  return std::ceil(std::clamp(before + ImGui::CalcTextSize(name).x + Em(6.0f), Em(160.0f), Em(280.0f)));
}
static void MenuTitle(const char* name) {
  ImGui::Dummy(ImVec2(0.0f, 0.0f)); ImGui::SameLine(0.0f, Em(3.0f));
  ImGui::TextUnformatted(name);
}
static float TabStripH() { return gTabPad.y > 0.0f ? ImGui::GetFontSize() + gTabPad.y * 2.0f : ImGui::GetFrameHeight(); }

// ─────────────────────────────────────────────────────────────────────────────
// App settings (settings.json) + themes
// ─────────────────────────────────────────────────────────────────────────────
namespace {
// Every window that is a tab of one of the editor's floating panels, and the
// panel it starts in (Renderer::PanelId).
struct PanelTab { const char* name; int home; };
const PanelTab kTabs[] = {
  { "Scene", Renderer::kPanScene },     { "Cinematic View", Renderer::kPanCinematic },
  { "Inspector", Renderer::kPanRight }, { "Rendering", Renderer::kPanRight },     { "Camera", Renderer::kPanRight }, { "History", Renderer::kPanRight },
  { "Timeline", Renderer::kPanBottom }, { "Text Editor", Renderer::kPanBottom },  { "CLI", Renderer::kPanBottom },
};
constexpr int kTabCount = (int)(sizeof(kTabs) / sizeof(kTabs[0]));
const char* TabNamed(const std::string& name) {
  for (const PanelTab& t : kTabs) if (name == t.name) return t.name;
  return nullptr;
}
}

void Renderer::LoadAppSettings() {
  std::ifstream f("settings.json");
  if (!f.is_open()) return;
  try {
    nlohmann::json root;
    f >> root;
    std::string theme = root.value("theme", std::string{"Mercury smooth (Gray)"});
    audio::SetVolume(root.value("musicVolume", audio::Volume()));
    std::strncpy(appTheme, theme.c_str(), sizeof(appTheme) - 1);
    appTheme[sizeof(appTheme) - 1] = '\0';
    vimMode = root.value("vimMode", false);
    exploreResolutionH = std::max(0, root.value("exploreResolution", 720));
    for (int t = 0; t < kTabCount; ++t) tabPanel[t] = kTabs[t].home;
    if (root.contains("layout") && root["layout"].is_object()) {
      const nlohmann::json& lay = root["layout"];
      for (int t = 0; t < kTabCount; ++t)
        if (const int i = lay.at("tabs").value(kTabs[t].name, kTabs[t].home); i >= kPanScene && i < kPanMax && i != kPanViewport) tabPanel[t] = i;
      for (const nlohmann::json& j : lay.at("panels")) {
        const int i = j.value("id", -1);
        if (i < 0 || i >= kPanMax) continue;
        FloatPanel& f = floatPanels[i];
        f.cx = j.contains("x"); if (f.cx) { f.u[0] = j["x"].at(0).get<float>(); f.u[1] = j["x"].at(1).get<float>(); }
        f.cy = j.contains("y"); if (f.cy) { f.u[2] = j["y"].at(0).get<float>(); f.u[3] = j["y"].at(1).get<float>(); }
        if (f.cy && i == kPanScene && lay.value("v", 1) < 2) f.u[3] = std::min(f.u[3], f.u[2] + 0.41f);      // sized before the list opened and shut
        f.tab = TabNamed(j.value("open", std::string{}));
        if (j.contains("tag")) {
          f.min = true; f.fold = 1.0f;
          f.tagRight = j["tag"].at(0).get<int>() != 0; f.tagBottom = j["tag"].at(1).get<int>() != 0;
          f.tagX = j["tag"].at(2).get<float>();        f.tagY = j["tag"].at(3).get<float>();
        }
      }
    }
    recentOpened.clear();
    if (root.contains("recent") && root["recent"].is_object())
      for (auto it = root["recent"].begin(); it != root["recent"].end(); ++it)
        if (it.value().is_number()) recentOpened[it.key()] = it.value().get<long long>();
  } catch (...) {
    std::cerr << "[Settings] Failed to parse settings.json\n";
  }
}

void Renderer::SaveAppSettings() {
  nlohmann::json root;
  root["theme"]   = std::string(appTheme);
  root["vimMode"] = vimMode;
  root["musicVolume"] = audio::Volume();
  root["exploreResolution"] = exploreResolutionH;
  {
    nlohmann::json tabs = nlohmann::json::object(), list = nlohmann::json::array();
    for (int t = 0; t < kTabCount; ++t) tabs[kTabs[t].name] = tabPanel[t];
    for (int i = 0; i < kPanMax; ++i) {
      const FloatPanel& f = floatPanels[i];
      if (!f.cx && !f.cy && !f.min && !f.tab) continue;
      nlohmann::json j = { {"id", i} };
      if (f.cx)  j["x"] = { f.u[0], f.u[1] };
      if (f.cy)  j["y"] = { f.u[2], f.u[3] };
      if (f.tab) j["open"] = f.tab;
      if (f.min) j["tag"] = { (int)f.tagRight, (int)f.tagBottom, f.tagX, f.tagY };
      list.push_back(j);
    }
    root["layout"] = { {"v", 2}, {"tabs", tabs}, {"panels", list} };
  }
  {
    nlohmann::json rec = nlohmann::json::object();
    for (const auto& kv : recentOpened) rec[kv.first] = kv.second;
    root["recent"] = rec;
  }
  std::ofstream f("settings.json");
  if (!f.is_open()) {
    std::cerr << "[Settings] Cannot write settings.json\n";
    return;
  }
  f << root.dump(2) << "\n";
  std::cout << "[Settings] Saved settings.json\n";
}

// Two families of theme:
//   Terminal (sharp edges, thin borders, dense padding, DejaVu Sans Mono)
//     "Space wander (ImGui)"  — dark navy + cyan (fallback for unknown names)
//     "Unix (Dark)"           — monochrome: black surfaces, white text & borders
//   Modern (rounded, airy, borderless fields, Inter)
//     "Mercury smooth (Gray)" — near-black neutrals, blue accent (the default)
//     "Luna (Light)"          — white panels on light gray, indigo accent
// Brighten semantic colours (orange Play, red Rec, green Viewport…) on light
// themes: dark-tuned buttons are barely visible on white, so scale the
// dominant channel up to 0.95 while keeping the hue. Identity on dark themes.
// On Mercury they are softened toward the surface instead, so a neon orange
// does not shout from a near-black panel.
ImVec4 Renderer::SemBtn(const ImVec4& c) const {
  if (themeModern && !themeLight) {
    const float k = 0.22f;
    return ImVec4(c.x + (0.12f - c.x) * k, c.y + (0.12f - c.y) * k, c.z + (0.13f - c.z) * k, c.w);
  }
  if (!themeLight) return c;
  float mx = std::max(c.x, std::max(c.y, c.z));
  if (mx <= 0.0f) return c;
  float k = 0.95f / mx;
  if (k <= 1.0f) return c;
  return ImVec4(std::min(c.x * k, 1.0f), std::min(c.y * k, 1.0f),
                std::min(c.z * k, 1.0f), c.w);
}

void Renderer::ApplyTheme(const char* name) {
  themeLight  = (std::strcmp(name, "Luna (Light)") == 0);
  themeModern = themeLight || (std::strcmp(name, "Mercury smooth (Gray)") == 0);
  gUiFlatSections = themeModern;
  ImGuiStyle& style = ImGui::GetStyle();
  style = ImGuiStyle();          // every theme starts from the same defaults
  ImGui::StyleColorsDark();

  // Shared geometry for ALL themes — only colours differ between them.
  // Sharp edges everywhere — no rounding
  style.WindowRounding    = 0.0f;
  style.ChildRounding     = 0.0f;
  style.FrameRounding     = 0.0f;
  style.GrabRounding      = 0.0f;
  style.PopupRounding     = 0.0f;
  style.ScrollbarRounding = 0.0f;
  style.TabRounding       = 0.0f;

  // Thin visible borders, comfortable padding (bigger buttons/fields)
  style.WindowBorderSize  = 1.0f;
  style.ChildBorderSize   = 1.0f;
  style.FrameBorderSize   = 1.0f;
  style.PopupBorderSize   = 1.0f;
  style.WindowPadding     = ImVec2(8.0f, 7.0f);
  style.FramePadding      = ImVec2(6.0f, 4.0f);
  style.ItemSpacing       = ImVec2(8.0f, 5.0f);
  style.ItemInnerSpacing  = ImVec2(4.0f, 4.0f);
  style.ScrollbarSize     = 10.0f;
  style.GrabMinSize       = 8.0f;

  // Docking-specific
  style.DockingSeparatorSize = 2.0f;

  // Colours: dark navy blue-blacks, muted cyan pane accents
  ImVec4* c = style.Colors;

  // Backgrounds — window darker, panels a step lighter blue-gray
  c[ImGuiCol_WindowBg]             = ImVec4(0.043f, 0.055f, 0.086f, 1.00f);
  c[ImGuiCol_ChildBg]              = ImVec4(0.055f, 0.075f, 0.115f, 1.00f);
  c[ImGuiCol_PopupBg]              = ImVec4(0.050f, 0.068f, 0.105f, 0.98f);

  // Borders — muted blue/cyan pane frames, clearly visible
  c[ImGuiCol_Border]               = ImVec4(0.19f, 0.28f, 0.38f, 1.00f);
  c[ImGuiCol_BorderShadow]         = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);

  // Frames (input fields, sliders) — dark command-line fields
  c[ImGuiCol_FrameBg]              = ImVec4(0.050f, 0.075f, 0.120f, 1.00f);
  c[ImGuiCol_FrameBgHovered]       = ImVec4(0.085f, 0.135f, 0.210f, 1.00f);
  c[ImGuiCol_FrameBgActive]        = ImVec4(0.070f, 0.200f, 0.320f, 1.00f);

  // Title bars — terminal pane title strips
  c[ImGuiCol_TitleBg]              = ImVec4(0.050f, 0.070f, 0.105f, 1.00f);
  c[ImGuiCol_TitleBgActive]        = ImVec4(0.085f, 0.165f, 0.265f, 1.00f);
  c[ImGuiCol_TitleBgCollapsed]     = ImVec4(0.040f, 0.055f, 0.085f, 0.85f);

  // Menu bar
  c[ImGuiCol_MenuBarBg]            = ImVec4(0.055f, 0.075f, 0.115f, 1.00f);

  // Scrollbar
  c[ImGuiCol_ScrollbarBg]          = ImVec4(0.043f, 0.055f, 0.086f, 1.00f);
  c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.170f, 0.250f, 0.350f, 1.00f);
  c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.230f, 0.350f, 0.490f, 1.00f);
  c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.250f, 0.550f, 0.800f, 1.00f);

  // Buttons — flat rectangular command labels
  c[ImGuiCol_Button]               = ImVec4(0.080f, 0.130f, 0.210f, 1.00f);
  c[ImGuiCol_ButtonHovered]        = ImVec4(0.120f, 0.240f, 0.390f, 1.00f);
  c[ImGuiCol_ButtonActive]         = ImVec4(0.100f, 0.330f, 0.530f, 1.00f);

  // Checkmark
  c[ImGuiCol_CheckMark]            = ImVec4(0.400f, 0.800f, 1.000f, 1.00f);

  // Sliders
  c[ImGuiCol_SliderGrab]           = ImVec4(0.250f, 0.580f, 0.840f, 1.00f);
  c[ImGuiCol_SliderGrabActive]     = ImVec4(0.400f, 0.800f, 1.000f, 1.00f);

  // Headers (selectable, tree nodes) — muted navy/cyan selected rows
  c[ImGuiCol_Header]               = ImVec4(0.100f, 0.220f, 0.340f, 1.00f);
  c[ImGuiCol_HeaderHovered]        = ImVec4(0.130f, 0.300f, 0.460f, 1.00f);
  c[ImGuiCol_HeaderActive]         = ImVec4(0.120f, 0.380f, 0.580f, 1.00f);

  // Separator — visible pane divider lines
  c[ImGuiCol_Separator]            = ImVec4(0.190f, 0.280f, 0.380f, 1.00f);
  c[ImGuiCol_SeparatorHovered]     = ImVec4(0.200f, 0.450f, 0.700f, 1.00f);
  c[ImGuiCol_SeparatorActive]      = ImVec4(0.300f, 0.650f, 0.950f, 1.00f);

  // Resize grip
  c[ImGuiCol_ResizeGrip]           = ImVec4(0.200f, 0.450f, 0.700f, 0.25f);
  c[ImGuiCol_ResizeGripHovered]    = ImVec4(0.200f, 0.450f, 0.700f, 0.65f);
  c[ImGuiCol_ResizeGripActive]     = ImVec4(0.300f, 0.650f, 0.950f, 0.90f);

  // Tabs — compact rectangular, active tab brighter with cyan overline
  c[ImGuiCol_Tab]                  = ImVec4(0.055f, 0.085f, 0.135f, 1.00f);
  c[ImGuiCol_TabHovered]           = ImVec4(0.120f, 0.260f, 0.420f, 1.00f);
  c[ImGuiCol_TabSelected]          = ImVec4(0.100f, 0.220f, 0.360f, 1.00f);
  c[ImGuiCol_TabSelectedOverline]  = ImVec4(0.400f, 0.800f, 1.000f, 1.00f);
  c[ImGuiCol_TabDimmed]            = ImVec4(0.048f, 0.065f, 0.100f, 1.00f);
  c[ImGuiCol_TabDimmedSelected]    = ImVec4(0.080f, 0.150f, 0.240f, 1.00f);

  // Docking
  c[ImGuiCol_DockingPreview]       = ImVec4(0.250f, 0.550f, 0.800f, 0.70f);
  c[ImGuiCol_DockingEmptyBg]       = ImVec4(0.035f, 0.045f, 0.070f, 1.00f);

  // Text — bright off-white with a cold blue tint
  c[ImGuiCol_Text]                 = ImVec4(0.900f, 0.930f, 0.960f, 1.00f);
  c[ImGuiCol_TextDisabled]         = ImVec4(0.470f, 0.550f, 0.650f, 1.00f);

  // Table
  c[ImGuiCol_TableHeaderBg]        = ImVec4(0.070f, 0.110f, 0.175f, 1.00f);
  c[ImGuiCol_TableBorderStrong]    = ImVec4(0.190f, 0.280f, 0.380f, 1.00f);
  c[ImGuiCol_TableBorderLight]     = ImVec4(0.120f, 0.175f, 0.250f, 1.00f);
  c[ImGuiCol_TableRowBg]           = ImVec4(0.000f, 0.000f, 0.000f, 0.00f);
  c[ImGuiCol_TableRowBgAlt]        = ImVec4(0.070f, 0.090f, 0.130f, 0.40f);

  // ── "Unix (Dark)" — overrides: everything black, text/borders white.
  // Inline semantic colours (orange Play, red Rec, green Viewport…) are pushed
  // per-widget and stay untouched.
  if (std::strcmp(name, "Unix (Dark)") == 0) {
    const ImVec4 black   = ImVec4(0.000f, 0.000f, 0.000f, 1.00f);
    const ImVec4 surface = ImVec4(0.030f, 0.030f, 0.030f, 1.00f);
    const ImVec4 hover   = ImVec4(0.150f, 0.150f, 0.150f, 1.00f);
    const ImVec4 active  = ImVec4(0.280f, 0.280f, 0.280f, 1.00f);
    const ImVec4 white   = ImVec4(0.930f, 0.930f, 0.930f, 1.00f);
    const ImVec4 gray    = ImVec4(0.550f, 0.550f, 0.550f, 1.00f);

    c[ImGuiCol_WindowBg]             = black;
    c[ImGuiCol_ChildBg]              = surface;
    c[ImGuiCol_PopupBg]              = ImVec4(0.02f, 0.02f, 0.02f, 0.98f);

    c[ImGuiCol_Border]               = white;
    c[ImGuiCol_BorderShadow]         = ImVec4(0, 0, 0, 0);

    c[ImGuiCol_FrameBg]              = black;
    c[ImGuiCol_FrameBgHovered]       = hover;
    c[ImGuiCol_FrameBgActive]        = active;

    c[ImGuiCol_TitleBg]              = black;
    c[ImGuiCol_TitleBgActive]        = hover;
    c[ImGuiCol_TitleBgCollapsed]     = ImVec4(0.00f, 0.00f, 0.00f, 0.85f);

    c[ImGuiCol_MenuBarBg]            = surface;

    c[ImGuiCol_ScrollbarBg]          = black;
    c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.35f, 0.35f, 0.35f, 1.00f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.55f, 0.55f, 0.55f, 1.00f);
    c[ImGuiCol_ScrollbarGrabActive]  = white;

    c[ImGuiCol_Button]               = black;
    c[ImGuiCol_ButtonHovered]        = hover;
    c[ImGuiCol_ButtonActive]         = active;

    c[ImGuiCol_CheckMark]            = white;
    c[ImGuiCol_SliderGrab]           = ImVec4(0.75f, 0.75f, 0.75f, 1.00f);
    c[ImGuiCol_SliderGrabActive]     = white;

    c[ImGuiCol_Header]               = hover;
    c[ImGuiCol_HeaderHovered]        = ImVec4(0.22f, 0.22f, 0.22f, 1.00f);
    c[ImGuiCol_HeaderActive]         = active;

    c[ImGuiCol_Separator]            = white;
    c[ImGuiCol_SeparatorHovered]     = white;
    c[ImGuiCol_SeparatorActive]      = white;

    c[ImGuiCol_ResizeGrip]           = ImVec4(0.93f, 0.93f, 0.93f, 0.25f);
    c[ImGuiCol_ResizeGripHovered]    = ImVec4(0.93f, 0.93f, 0.93f, 0.65f);
    c[ImGuiCol_ResizeGripActive]     = ImVec4(0.93f, 0.93f, 0.93f, 0.90f);

    c[ImGuiCol_Tab]                  = black;
    c[ImGuiCol_TabHovered]           = hover;
    c[ImGuiCol_TabSelected]          = active;
    c[ImGuiCol_TabSelectedOverline]  = white;
    c[ImGuiCol_TabDimmed]            = black;
    c[ImGuiCol_TabDimmedSelected]    = hover;

    c[ImGuiCol_DockingPreview]       = ImVec4(0.93f, 0.93f, 0.93f, 0.70f);
    c[ImGuiCol_DockingEmptyBg]       = black;

    c[ImGuiCol_Text]                 = white;
    c[ImGuiCol_TextDisabled]         = gray;

    c[ImGuiCol_TableHeaderBg]        = surface;
    c[ImGuiCol_TableBorderStrong]    = white;
    c[ImGuiCol_TableBorderLight]     = gray;
    c[ImGuiCol_TableRowBg]           = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt]        = ImVec4(0.10f, 0.10f, 0.10f, 0.40f);
  }

  // ── "Mercury smooth (Gray)" and "Luna (Light)" — the modern pair: neutral
  // surfaces in three close steps, borderless fields, one strong accent, soft
  // dividers. Mercury is near-black with a blue accent; Luna is white panels
  // on light gray chrome with an indigo accent.
  else if (themeModern) {
    struct Pal {
      ImVec4 chrome, window, child, popup, field, hover, active, border, divider;
      ImVec4 text, dim, accent, accentHi, overlay;   // overlay: neutral tint for hovers on rows/grips
    };
    const Pal p = themeLight
      ? Pal{ ImVec4(0.957f, 0.957f, 0.961f, 1.00f), ImVec4(1.000f, 1.000f, 1.000f, 1.00f),
             ImVec4(0.982f, 0.982f, 0.985f, 1.00f), ImVec4(1.000f, 1.000f, 1.000f, 0.99f),
             ImVec4(0.955f, 0.955f, 0.960f, 1.00f), ImVec4(0.925f, 0.925f, 0.933f, 1.00f),
             ImVec4(0.895f, 0.895f, 0.906f, 1.00f), ImVec4(0.894f, 0.894f, 0.906f, 1.00f),
             ImVec4(0.922f, 0.922f, 0.930f, 1.00f),
             ImVec4(0.094f, 0.094f, 0.106f, 1.00f), ImVec4(0.443f, 0.443f, 0.478f, 1.00f),
             ImVec4(0.310f, 0.275f, 0.898f, 1.00f), ImVec4(0.400f, 0.370f, 0.950f, 1.00f),
             ImVec4(0.000f, 0.000f, 0.000f, 1.00f) }
      : Pal{ ImVec4(0.035f, 0.035f, 0.040f, 1.00f), ImVec4(0.055f, 0.055f, 0.060f, 1.00f),
             ImVec4(0.078f, 0.078f, 0.086f, 1.00f), ImVec4(0.086f, 0.086f, 0.094f, 0.98f),
             ImVec4(0.110f, 0.110f, 0.122f, 1.00f), ImVec4(0.150f, 0.150f, 0.165f, 1.00f),
             ImVec4(0.180f, 0.180f, 0.200f, 1.00f), ImVec4(0.137f, 0.137f, 0.150f, 1.00f),
             ImVec4(0.120f, 0.120f, 0.132f, 1.00f),
             ImVec4(0.930f, 0.930f, 0.940f, 1.00f), ImVec4(0.540f, 0.540f, 0.580f, 1.00f),
             ImVec4(0.231f, 0.510f, 0.965f, 1.00f), ImVec4(0.360f, 0.600f, 1.000f, 1.00f),
             ImVec4(1.000f, 1.000f, 1.000f, 1.00f) };
    auto tint = [](ImVec4 v, float a) { return ImVec4(v.x, v.y, v.z, a); };

    c[ImGuiCol_WindowBg]             = p.window;
    c[ImGuiCol_ChildBg]              = p.child;
    c[ImGuiCol_PopupBg]              = p.popup;
    c[ImGuiCol_Border]               = themeLight ? p.border : ImVec4(0.190f, 0.190f, 0.205f, 1.00f);   // the edge of a panel over the scene
    c[ImGuiCol_BorderShadow]         = ImVec4(0, 0, 0, 0);

    c[ImGuiCol_FrameBg]              = p.field;
    c[ImGuiCol_FrameBgHovered]       = p.hover;
    c[ImGuiCol_FrameBgActive]        = p.active;

    c[ImGuiCol_TitleBg]              = p.chrome;
    c[ImGuiCol_TitleBgActive]        = p.chrome;
    c[ImGuiCol_TitleBgCollapsed]     = tint(p.window, 0.90f);
    c[ImGuiCol_MenuBarBg]            = p.window;

    c[ImGuiCol_ScrollbarBg]          = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab]        = tint(p.overlay, 0.12f);
    c[ImGuiCol_ScrollbarGrabHovered] = tint(p.overlay, 0.20f);
    c[ImGuiCol_ScrollbarGrabActive]  = tint(p.overlay, 0.28f);

    c[ImGuiCol_Button]               = p.field;
    c[ImGuiCol_ButtonHovered]        = p.hover;
    c[ImGuiCol_ButtonActive]         = p.active;

    c[ImGuiCol_CheckMark]            = p.accent;
    c[ImGuiCol_SliderGrab]           = p.accent;
    c[ImGuiCol_SliderGrabActive]     = p.accentHi;

    c[ImGuiCol_Header]               = tint(p.accent, themeLight ? 0.12f : 0.22f);
    c[ImGuiCol_HeaderHovered]        = tint(p.overlay, themeLight ? 0.05f : 0.06f);
    c[ImGuiCol_HeaderActive]         = tint(p.accent, themeLight ? 0.18f : 0.32f);

    c[ImGuiCol_Separator]            = p.divider;
    c[ImGuiCol_SeparatorHovered]     = tint(p.accent, 0.60f);
    c[ImGuiCol_SeparatorActive]      = p.accent;

    c[ImGuiCol_ResizeGrip]           = tint(p.overlay, 0.0f);
    c[ImGuiCol_ResizeGripHovered]    = tint(p.accent, 0.50f);
    c[ImGuiCol_ResizeGripActive]     = p.accent;

    c[ImGuiCol_InputTextCursor]      = p.text;
    // Tabs are pieces you can take hold of: each its own chip, the open one lit.
    c[ImGuiCol_Tab]                  = p.child;
    c[ImGuiCol_TabHovered]           = p.active;
    c[ImGuiCol_TabSelected]          = p.active;
    c[ImGuiCol_TabSelectedOverline]  = p.accent;
    c[ImGuiCol_TabDimmed]            = p.child;
    c[ImGuiCol_TabDimmedSelected]    = p.active;
    c[ImGuiCol_TabDimmedSelectedOverline] = ImVec4(0, 0, 0, 0);

    c[ImGuiCol_DockingPreview]       = tint(p.accent, 0.50f);
    c[ImGuiCol_DockingEmptyBg]       = p.chrome;

    c[ImGuiCol_Text]                 = p.text;
    c[ImGuiCol_TextDisabled]         = p.dim;
    c[ImGuiCol_TextSelectedBg]       = tint(p.accent, 0.30f);
    c[ImGuiCol_TextLink]             = p.accentHi;
    c[ImGuiCol_DragDropTarget]       = p.accent;
    c[ImGuiCol_NavCursor]            = p.accent;
    c[ImGuiCol_ModalWindowDimBg]     = ImVec4(0.0f, 0.0f, 0.0f, themeLight ? 0.25f : 0.55f);

    c[ImGuiCol_PlotLines]            = p.accent;
    c[ImGuiCol_PlotHistogram]        = p.accent;

    c[ImGuiCol_TableHeaderBg]        = p.child;
    c[ImGuiCol_TableBorderStrong]    = p.border;
    c[ImGuiCol_TableBorderLight]     = p.divider;
    c[ImGuiCol_TableRowBg]           = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt]        = tint(p.overlay, 0.025f);

    // Geometry: rounded, borderless fields, no tab overline. Spacing and
    // padding stay the SAME as the terminal pair, so every panel keeps its
    // footprint: the look changes, the layout does not.
    style.WindowRounding     = 14.0f;
    style.ChildRounding      = 8.0f;
    style.FrameRounding      = 6.0f;
    style.GrabRounding       = 6.0f;
    style.PopupRounding      = 10.0f;
    style.ScrollbarRounding  = 8.0f;
    style.TabRounding        = 6.0f;
    style.FrameBorderSize    = 0.0f;
    style.TabBarOverlineSize = 0.0f;
    style.WindowTitleAlign   = ImVec2(0.025f, 0.5f);   // clear of the round corner
    style.SeparatorTextBorderSize = 1.0f;
    style.DockingSeparatorSize    = 1.0f;
  }

  // Font follows the theme: Inter for the modern pair, the mono for the
  // terminal pair, both at 14 px (the size every hand-written width was tuned
  // at, see Em). Takes effect from the next frame.
  ImGuiIO& io = ImGui::GetIO();
  ImFont* font = themeModern ? uiSansFont : uiMonoFont;
  if (font) {
    io.FontDefault = font;
    const float size = 14.0f;
    style.FontSizeBase = size;
    style._NextFrameFontSizeBase = size;   // what ImGui's own style editor does
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// BeginFrame
// ─────────────────────────────────────────────────────────────────────────────
bool Renderer::BeginFrame() {
  frameStartTP = std::chrono::steady_clock::now();

  glfwPollEvents();
  int fbw = 0, fbh = 0;
  glfwGetFramebufferSize(window, &fbw, &fbh);
  if (fbw <= 0 || fbh <= 0) return false;

  glViewport(0, 0, fbw, fbh);
  glClearColor(0.05f, 0.05f, 0.05f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

  fbWidth = fbw; fbHeight = fbh;

  // For non-editor-viewport mode the scene renders to the full framebuffer.
  // BindViewportFBO overrides these when editor viewport is active.
  // NOTE: the UI overlay (mouse, gizmo, hover menu) lives in ImGui WINDOW
  // coordinates (points), not framebuffer PIXELS. Whenever the two differ
  // (display scaling, WM fullscreen quirks), mapping WorldToScreen through
  // pixel dimensions skews every overlay sideways — so use window coords here.
  int winW = 0, winH = 0;
  glfwGetWindowSize(window, &winW, &winH);
  sceneRenderW   = (winW > 0) ? winW : fbw;
  sceneRenderH   = (winH > 0) ? winH : fbh;
  sceneImageOffX = 0.0f;
  sceneImageOffY = 0.0f;

  // Start ImGui frame
  ImGui_ImplOpenGL3_NewFrame();
  ImGui_ImplGlfw_NewFrame();
  if (ExploreRecording() && !exploring()) StopExploreRecording();
  if (ExploreRecording() && xrecMode != 0) ImGui::GetIO().DeltaTime = 1.0f / (float)ExploreRecordFps();     // video time, not render time
  {
    gTabPad = themeModern && PanelsFloat() ? ImVec2(std::floor(gTabPadFit), 10.0f) : ImVec2(0.0f, 0.0f);
    ImGuiStyle& st = ImGui::GetStyle();
    const ImVec2 pad = st.FramePadding;
    if (gTabPad.y > 0.0f) st.FramePadding = gTabPad;         // the panels' tabs are laid out in NewFrame
    ImGui::NewFrame();
    st.FramePadding = pad;
  }

  return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// EndFrame
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::EndFrame() {
  // One auto-exposure step per frame (RunAeMeter). A recording that is not running
  // must start clean, so its first frame jumps to the right exposure, not fades.
  ++aeFrameCounter;
  {
    // Ease the star field's share of the body lift at the exposure's own
    // speed, in stops, so the two move together.
    const float want = std::log2(autoExposure ? std::max(aeBodyLift, 1.0f) : 1.0f);
    const float have = std::log2(std::max(aeBodyLiftShown, 1.0f));
    const float step = std::max(aeSpeedStops, 0.1f) * std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);
    aeBodyLiftShown  = std::pow(2.0f, have + std::clamp(want - have, -step, step));
  }
  aeBodyLift = 1.0f;                // rebuilt by the next frame's draws
  if (!recording) aeRecSmooth.valid = false;
  // Render ImGui on top
  PerfMark("input + rest");
  ImGui::Render();
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
  PerfMark("ui draw");
  PerfFrame();

  {
    // FRAME_TIME=1: what a whole frame costs, finished on the GPU, before the wait for the display
    static const bool timeIt = std::getenv("FRAME_TIME") != nullptr;
    if (timeIt) {
      glFinish();
      static int n = 0; static double sum = 0.0;
      sum += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameStartTP).count();
      if (++n == 8) { std::cerr << "[frame] " << sum / n << " ms\n"; n = 0; sum = 0.0; }
    }
  }
  {
    // LIVE_SHOT=<frame>[,<frame>...] LIVE_SHOT_OUT=<path prefix>: the window as shown, at those frames (PPM).
    static const char* shotEnv = std::getenv("LIVE_SHOT");
    if (shotEnv) {
      static long frameNo = 0; ++frameNo;
      for (const char* c = shotEnv; c && *c; ) {
        const long f = std::atol(c);
        if (f == frameNo) {
          int w = 0, h = 0; glfwGetFramebufferSize(window, &w, &h);
          std::vector<unsigned char> px((size_t)w * (size_t)h * 3), row((size_t)w * 3);
          glBindFramebuffer(GL_READ_FRAMEBUFFER, 0); glReadBuffer(GL_BACK);
          glPixelStorei(GL_PACK_ALIGNMENT, 1);
          glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, px.data());
          const char* out = std::getenv("LIVE_SHOT_OUT");
          const std::string path = std::string(out ? out : "/tmp/live_shot") + "_" + std::to_string(f) + ".ppm";
          if (FILE* fp = std::fopen(path.c_str(), "wb")) {
            std::fprintf(fp, "P6\n%d %d\n255\n", w, h);
            for (int y = h - 1; y >= 0; --y) std::fwrite(px.data() + (size_t)y * (size_t)w * 3, 1, (size_t)w * 3, fp);
            std::fclose(fp);
            std::fprintf(stderr, "[live shot] frame %ld -> %s (%dx%d)\n", f, path.c_str(), w, h);
          }
        }
        c = std::strchr(c, ','); if (c) ++c;
      }
    }
  }
  // What the frame cost: the GPU's own time for everything drawn (asked for
  // without waiting, so it is the frame of a few frames ago) and the time
  // this thread spent making it. Neither includes the wait for the display.
  {
    static GLuint q[4] = {0, 0, 0, 0};
    static int    head = 0, pending = 0;
    static bool   open = false;
    if (!q[0]) glGenQueries(4, q);
    if (open) { glEndQuery(GL_TIME_ELAPSED); open = false; ++pending; }
    gFrameCpuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameStartTP).count();
    {
      // the part of that this thread was really working (not held up by the driver)
      static double was = 0.0;
      timespec ts{}; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
      const double now = (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
      gFrameBusyMs = now - was; was = now;
    }
    while (pending > 0) {
      const GLuint old = q[(head - pending + 8) & 3];
      GLint ready = 0; glGetQueryObjectiv(old, GL_QUERY_RESULT_AVAILABLE, &ready);
      if (!ready) break;
      GLuint64 ns = 0; glGetQueryObjectui64v(old, GL_QUERY_RESULT, &ns);
      gFrameGpuMs = (double)ns * 1e-6; ++gFrameGpuSerial;
      --pending;
    }
    SoftTimeFrameEnd();
    glfwSwapBuffers(window);
    if (pending < 4) { glBeginQuery(GL_TIME_ELAPSED, q[head & 3]); head = (head + 1) & 3; open = true; }
  }
  PerfMark("(wait for display)");
  rimClouds.clear();
  farGalaxyRecs.clear(); farGalaxyVerts.clear(); farGalaxyRep = nullptr;
  rimOccluders.clear();
  rayTracedObjects.clear();
  rayTracedObjects.reserve(20);
  rtRings.clear();
  rtDopplerRings.clear();
  rtDopplerObjects.clear();
  rtTriangles.clear();
  rtNodes.clear();
  rtDopplerObjects.reserve(20);

  // ── Frame timing ──
  auto now = std::chrono::steady_clock::now();
  double ms = std::chrono::duration<double, std::milli>(now - frameStartTP).count();
  bench.frameMs = ms;

  // Rolling 60-frame fps average
  bench.frameTimes[bench.bufIdx] = ms;
  bench.bufIdx = (bench.bufIdx + 1) % 60;
  if (bench.bufCount < 60) bench.bufCount++;
  double sum = 0.0;
  for (int i = 0; i < bench.bufCount; i++) sum += bench.frameTimes[i];
  double avgMs = (bench.bufCount > 0) ? sum / bench.bufCount : ms;
  bench.fps = (avgMs > 0.0) ? 1000.0 / avgMs : 0.0;
}

// ─────────────────────────────────────────────────────────────────────────────
// Draw  (scene dispatch — threads framebuffer dims through all render calls)
// ─────────────────────────────────────────────────────────────────────────────
static void AppendRtRings(const RenderedObject& ro, const double camT[3],
                          std::vector<RtRing>& out, int owner);

// A solid body hides the dust behind it, so the tonemap cancels its rim/fringe
// term inside this body's screen disc. Free meshes are skipped: their bounding
// sphere is far larger than the visible hull, so the disc would blank a circle
// of legitimate rim light around a ship.
void Renderer::AddRimOccluder(const RenderedObject& ro, bool reflects, bool hole) {
  if (!realisticRasterView) return;              // rim light only exists in the raster path
  if (ro.isFreeMesh() || ro.isNebulaVolume || ro.sphereRadius() <= 0.0f) return;
  // The body's own place in its frame counts: without it a generated planet's
  // disc sat on its star, an orbit's width from the planet.
  rimOccluders.push_back(RimOccluder{ CameraRelative(ro.coordinates, ro.localOffset), ro.sphereRadius(), reflects,
                                      hole ? ro.sphereRadius() * std::max(ro.lensMeshScale, 1.0f) : 0.0f });
}

// The per-frame look settings a cloud draw reads off its RenderedObject.
float Renderer::ProjectLookValue(int key) const {
  switch (key) {
    case CloudLook::DustStrength:    return dustStrength;
    case CloudLook::DustCoverage:    return dustCoverage;
    case CloudLook::DustContrast:    return dustContrast;
    case CloudLook::DustClumpScale:  return dustClumpScale;
    case CloudLook::DustReddening:   return dustReddening;
    case CloudLook::DustWeave:       return dustWeave;
    case CloudLook::ArmLight:        return armLight;
    case CloudLook::LaneThin:        return laneThin;
    case CloudLook::LaneJoin:        return laneJoin;
    case CloudLook::GlowJoin:        return glowJoin;
    case CloudLook::DustFlat:        return dustFlat;
    case CloudLook::DustTear:        return dustTear;
    case CloudLook::PointSharp:      return pointSharp;
    case CloudLook::Grain:           return grain;
    case CloudLook::CoreGlow:        return coreGlow;
    case CloudLook::Knots:           return knots;
    case CloudLook::ArmBias:         return armBias;
    case CloudLook::StarsFront:      return starsFront;
    case CloudLook::DustDarkest:     return dustDarkest;
    case CloudLook::DustSettle:      return dustSettle;
    case CloudLook::StarLumSpread:   return starLumSpread;
    case CloudLook::StarSize:        return starSize;
    case CloudLook::ResolvedCut:     return resolvedCut;
    case CloudLook::PopColour:       return popColour;
    case CloudLook::HazeStrength:    return unresolvedStrength;
    case CloudLook::HazeSize:        return unresolvedSize;
    case CloudLook::GasStrength:     return gasStrength;
    case CloudLook::FarFalloff:      return farFalloff;
    case CloudLook::NearStarStops:   return nearStarStops;
    case CloudLook::Depth:           return starDepth;
    case CloudLook::StarFieldOffset: return 0.0f;                 // an offset on the project's stops
    case CloudLook::SpriteRefHeight: return spriteRefHeight;
    default: return 0.0f;
  }
}

// The distance star sizes are measured from (cloudVert, Depth), worked out by
// main for the nearest cloud: the spacing of its stars while the camera is
// among them, the typical distance to them once it is outside. One value for
// the whole scene, following the camera. Recomputed when the camera has moved.
float Renderer::DepthRef() {
  const double cx = gCamAnchor[0] - cameraTranslate[0], cy = gCamAnchor[1] - cameraTranslate[1],
               cz = gCamAnchor[2] - cameraTranslate[2];
  if (depthRefFrame != aeFrameCounter || cx != depthRefCam[0] || cy != depthRefCam[1] || cz != depthRefCam[2]) {
    depthRefCam[0] = cx; depthRefCam[1] = cy; depthRefCam[2] = cz;
    depthRefFrame = aeFrameCounter;
    depthRefValue = depthRefFn ? depthRefFn() : 0.0f;
  }
  return depthRefValue;
}

void Renderer::PrepCloudLook(RenderedObject& ro) {
  ro.realisticShading = realisticRasterView; ro.cinePixelScale = currentPixelScale;
  ro.cineHazeStrength = LookValue(ro, CloudLook::HazeStrength);
  ro.cineHazeSpread   = LookValue(ro, CloudLook::HazeSize);
  ro.cineResolvedCut  = LookValue(ro, CloudLook::ResolvedCut);
  ro.cineGasStrength  = LookValue(ro, CloudLook::GasStrength);
  ro.cineFarFalloff   = LookValue(ro, CloudLook::FarFalloff);
  ro.cineStarFieldGain = StarScaleGain() * std::pow(2.0f, LookValue(ro, CloudLook::StarFieldOffset)) * ro.cardLiveGain;
  ro.cineStarSize     = LookValue(ro, CloudLook::StarSize);
  ro.cineBlazeMax     = std::pow(2.0f, LookValue(ro, CloudLook::NearStarStops));
  ro.cineDepth        = LookValue(ro, CloudLook::Depth);
  // A zoomed view is a telescope: what it magnifies looks that much nearer, so
  // a far galaxy's star points come back as it is zoomed into, where they
  // would otherwise stay as fine as its true distance makes them at any zoom.
  // Nothing changes at or wider than the ordinary view.
  const float zoomNear = std::min(1.0f, std::tan(zoom * 3.14159265f / 360.0f) / 0.34922f);
  ro.cineDepthRef     = (ro.cineDepth > 0.0f) ? DepthRef() / std::max(zoomNear, 1e-6f) : 0.0f;
  if (!(ro.cineDepthRef > 0.0f)) ro.cineDepth = 0.0f;
  // How far outside this cloud the camera is, for the star points of a cloud
  // seen from outside (cloudVert): 0 inside its reach, 1 from two reaches out.
  ro.cineDepthOut = 0.0f;
  if (ro.cineDepth > 0.0f) {
    const double reach = (ro.isGalaxy && ro.galaxyDesc.radius > 0.0f) ? (double)ro.galaxyDesc.radius
                                                                     : 3.0 * (double)ro.rmsRadius();
    if (reach > 0.0) {
      const double rx = (ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0],
                   ry = (ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1],
                   rz = (ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2];
      const double dr0 = std::sqrt(rx*rx + ry*ry + rz*rz) / reach;
      const double dr  = (dr0 > 0.8) ? std::max(0.8, dr0 * (double)zoomNear) : dr0;   // outside it: as near as the zoom makes it look
      const double t  = std::clamp((dr - 0.8) / 1.2, 0.0, 1.0);
      // ...and from 1 to 2 as the camera backs away from two reaches to six:
      // the further off the galaxy is, the finer its points.
      static const bool farFine = []{ const char* e = std::getenv("FAR_FINE"); return !e || std::atoi(e) != 0; }();
      const double u  = farFine ? std::clamp((dr - 2.0) / 4.0, 0.0, 1.0) : 0.0;
      ro.cineDepthOut = (float)(t * t * (3.0 - 2.0 * t) + u * u * (3.0 - 2.0 * u));
    }
  }
  // Sprite density is read from this global at upload time (renderCloud).
  gSpriteRefHeight    = LookValue(ro, CloudLook::SpriteRefHeight);
}

void Renderer::UploadCloudLook(RenderedObject& ro) {
  const float spread = LookValue(ro, CloudLook::StarLumSpread);
  ro.cineDustWeave = LookValue(ro, CloudLook::DustWeave);
  ro.cineArmLight = LookValue(ro, CloudLook::ArmLight);
  ro.cineLaneThin = LookValue(ro, CloudLook::LaneThin);
  ro.cineLaneJoin = LookValue(ro, CloudLook::LaneJoin);
  ro.cineGlowJoin = LookValue(ro, CloudLook::GlowJoin);
  ro.cineDustFlat = LookValue(ro, CloudLook::DustFlat);
  ro.cineDustTear = LookValue(ro, CloudLook::DustTear);
  ro.cinePointSharp = LookValue(ro, CloudLook::PointSharp);
  ro.cineGrain = LookValue(ro, CloudLook::Grain);
  ro.cineCoreGlow = LookValue(ro, CloudLook::CoreGlow);
  ro.cineKnots = LookValue(ro, CloudLook::Knots);
  ro.cineArmBias = LookValue(ro, CloudLook::ArmBias);
  ro.cineStarsFront = LookValue(ro, CloudLook::StarsFront);
  ro.uploadDustParams(LookValue(ro, CloudLook::DustStrength) * ro.cardLiveGain, LookValue(ro, CloudLook::DustReddening),
                      LookValue(ro, CloudLook::DustDarkest),  LookValue(ro, CloudLook::DustSettle),
                      LookValue(ro, CloudLook::PopColour),    spread,
                      starLumPivot(true, spread), starLumPivot(false, spread),
                      LookValue(ro, CloudLook::DustCoverage), LookValue(ro, CloudLook::DustClumpScale),
                      ro.ownDustInfluence(dustInfluence),     LookValue(ro, CloudLook::DustContrast));
}

// Far galaxies never reach renderCloud: one that is off screen is skipped
// before any GL work, one that is a few pixels across joins the batch that
// FlushFarGalaxies draws in one call per pass. Returns true when the galaxy
// was dealt with here. See RenderedObject::probeFarGalaxy for the rules;
// anything near the camera always returns false and draws as it always did.
// FAR_SKIP=0 / FAR_BATCH=0 switch the two off for an A/B.
bool Renderer::TryFarGalaxy(RenderedObject& ro) {
  if (farRefFn && farRefFrame != aeFrameCounter) { farRefFrame = aeFrameCounter; farRefFn(); }
  gFarGalaxyStops = farGalaxyStops;
  gRealStarStops  = realStarStops;
  gNearGalaxyStops = nearGalaxyStops;
  { static const float e = []{ const char* v = std::getenv("LIGHT_HOLD"); return v ? (float)std::atof(v) : -1.0f; }(); gLightHold = (e >= 0.0f) ? e : lightHold; }
  gNearGalaxyViewH = (float)fbHeight;
  if (rayTracerView || ro.meshType != MeshType::cloud) return false;
  if (galaxyCardBaking) return false;
  // Still in the kept far field, but something about it changed and it came
  // down the ordinary path: the kept one draws for this frame, stale, and is
  // rebuilt for the next.
  if (FarKept(ro)) {
    FarCache& fc = farCache[farCacheSlot];
    fc.dirty = true;
    FarCacheNote(fc, ro, ro.farEntry[farCacheSlot]);
    if (ro.isStarfield && ro.isGalaxy && ro.starChunks.size() == 1) return true;
  }
  if (!ro.isStarfield || !ro.isGalaxy || ro.starChunks.size() != 1) return false;
  static const bool allowSkip  = []{ const char* e = std::getenv("FAR_SKIP");  return !e || std::atoi(e) != 0; }();
  static const bool allowBatch = []{ const char* e = std::getenv("FAR_BATCH"); return !e || std::atoi(e) != 0; }();
  // How far past the edge of the view a sprite can still reach in, as a share
  // of the half-height: the largest sprite any pass draws is 160 px at the
  // reference height (times the SSAA scale), or the lens's own cap when a
  // black hole is stretching them.
  const float ownRefH = LookValue(ro, CloudLook::SpriteRefHeight);
  const float refH  = (ownRefH > 0.0f) ? ownRefH : (float)std::max(fbHeight, 1);
  float       reach = 340.0f * std::max(currentPixelScale, 1.0f) / refH;
  if (gLfCount > 0) reach = std::max(reach, 2.2f * gLfMaxSprite);
  // The batch draws every far galaxy with ONE set of look uniforms, the
  // project's. A galaxy that has been given a look of its own therefore stays
  // out of it and draws alone, through the ordinary path with its own values
  // (one draw call, as every galaxy cost before batching). It may still be
  // skipped when off screen.
  ro.realisticShading = realisticRasterView;
  // Building a kept far field: every far galaxy that can be batched goes in,
  // in view or not.
  if (farCacheSlot >= 0 && farCache[farCacheSlot].baking && allowBatch && ro.farFreezable && !ro.look.any()) {
    FarCache& fc = farCache[farCacheSlot];
    RenderedObject::FarBake fb{};
    const int v0 = (int)fc.verts.size();
    const auto br = ro.probeFarGalaxy(camMatrix, zoom, fbWidth, fbHeight, cameraTranslate,
                                      LookValue(ro, CloudLook::FarFalloff), dustInfluence, reach, false, true,
                                      fc.recs, fc.verts, &fb);
    if (br == RenderedObject::FarGalaxyResult::Batched) {
      const double d = std::sqrt(fb.cx * fb.cx + fb.cy * fb.cy + fb.cz * fb.cz);
      if (fc.centres.empty() || d < fc.nearest) fc.nearest = d;
      fc.centres.push_back({fb.cx - cameraTranslate[0] + gCamAnchor[0],
                            fb.cy - cameraTranslate[1] + gCamAnchor[1],
                            fb.cz - cameraTranslate[2] + gCamAnchor[2]});
      fc.radii.push_back(fb.r);
      fc.first.push_back(v0);
      fc.count.push_back((int)fc.verts.size() - v0);
      ro.farEntry[farCacheSlot] = (int)fc.centres.size() - 1;
      ro.farGen[farCacheSlot] = fc.gen;
      ro.farBakedN = fb.n; ro.farBakedCap = fb.cap;
      ro.farBatched = true;
      ro.cloudFarHandled = true;
      FarCacheNote(fc, ro, (int)fc.centres.size() - 1);
      return true;
    }
  }
  const auto r = ro.probeFarGalaxy(camMatrix, zoom, fbWidth, fbHeight, cameraTranslate,
                                   LookValue(ro, CloudLook::FarFalloff),
                                   dustInfluence, reach, allowSkip,
                                   allowBatch && realisticRasterView && !ro.look.any(), farGalaxyRecs, farGalaxyVerts);
  // A galaxy's SEEDED look does not keep it out of the batch: a few pixels of
  // smudge cannot show its own dust, and thousands of single draws would undo
  // the batching. It takes its own look once it is big enough to draw alone.
  ro.farBatched = (r == RenderedObject::FarGalaxyResult::Batched);
  if (r == RenderedObject::FarGalaxyResult::Normal) return false;
  ro.cloudFarHandled = true;
  // Out of view and too large for the batch: its card is made ahead while
  // the camera is still (GalaxyCardState, "Out of view").
  if (r != RenderedObject::FarGalaxyResult::Batched && !camMoving && cardAhead && farCacheSlot == 0 && ro.cardOk) {
    cardAheadOnly = true;
    GalaxyCardState(ro);
    cardAheadOnly = false;
  }
  if (r == RenderedObject::FarGalaxyResult::Batched) {
    if (!farGalaxyRep) farGalaxyRep = &ro;
    if (std::find(rimClouds.begin(), rimClouds.end(), &ro) == rimClouds.end())
      rimClouds.push_back(&ro);
  }
  return true;
}

// A galaxy of the kept far field, met this frame: counted, and entered for the
// dust-density pass if it is in view (what being batched did for it before).
void Renderer::FarCacheNote(FarCache& fc, RenderedObject& ro, int idx) {
  ++fc.seen;
  if (!FarEntryInView(fc, idx)) return;
  if (!fc.rep) fc.rep = &ro;     // the first one in view, as the per-frame batch takes
  fc.drawFirst.push_back(fc.first[idx]);
  fc.drawCount.push_back(fc.count[idx]);
  if (realisticRasterView) rimClouds.push_back(&ro);
}

bool Renderer::FarEntryInView(const FarCache& fc, int idx) const {
  if (idx < 0 || idx >= (int)fc.centres.size()) return false;
  // In view? The test the chunk draw makes (chunkVisibility).
  const float px = (float)((fc.centres[idx].x - gCamAnchor[0]) + cameraTranslate[0]);
  const float py = (float)((fc.centres[idx].y - gCamAnchor[1]) + cameraTranslate[1]);
  const float pz = (float)((fc.centres[idx].z - gCamAnchor[2]) + cameraTranslate[2]);
  const float vx = camMatrix[0]*px + camMatrix[1]*py + camMatrix[2]*pz;
  const float vy = camMatrix[3]*px + camMatrix[4]*py + camMatrix[5]*pz;
  const float depth = -(camMatrix[6]*px + camMatrix[7]*py + camMatrix[8]*pz);
  const float r = fc.radii[idx];
  const float d = std::max(depth, 1e-6f);
  // The tangent is the same for every entry of a pass: asked for each of two
  // thousand galaxies, twice a frame, it was a fifth of this test's cost.
  static float tanZoom = -1.0f, tanKept = 0.0f;
  if (zoom != tanZoom) { tanZoom = zoom; tanKept = std::tan(zoom * 3.14159265358979f / 180.0f * 0.5f); }
  const float tanV = tanKept;
  const float tanH = tanV * ((fbHeight > 0) ? (float)fbWidth / (float)fbHeight : 1.7778f);
  return !(depth < -r || std::fabs(vx) > tanH * d + r || std::fabs(vy) > tanV * d + r);
}


// ── The sky picture (see Sky in renderer.h) ──────────────────────────────────
static void CardFaceRot(const double c[3], float rot[9], double right[3], double up[3], double dir[3]);

void Renderer::SkyDrop() {
  for (SkyTile& t : sky.tiles) { t.ok = false; if (t.cell == -2) t.cell = -1; }
  sky.nShow = 0;
  sky.bakeTile = -1;
}

void Renderer::SkyBeforeLight(RenderedObject& ro) {
  ro.skyShow = false;
  ro.skySeed = false;
  gSkyMode = 0;
  gSkySeed = false;
  gSoftTurnRest = false;
  static const bool on = []{ const char* e = std::getenv("SKY_PICTURE"); return !e || std::atoi(e) != 0; }();
  // With a black hole lens up a tile holds the bent picture, and that picture
  // is right only for the view it was drawn in: where a hole's light falls
  // goes by where the camera is, but a bent image is a sprite sized in pixels
  // and dropped whole once its middle leaves the frame, so the arcs round a
  // hole near the frame's edge are fewer and fainter than the same arcs seen
  // straight on. A tile looking another way came out 16% brighter there. So a
  // cloud a hole bends keeps the view's own tile only, shown while the camera
  // looks the way it was made. SKY_LENS=0 = no tiles with a lens, 2 = the
  // grid's tiles too.
  static const int lensEnv = []{ const char* e = std::getenv("SKY_LENS"); return e ? std::atoi(e) : 1; }();
  const bool lensOn = lensEnv != 0;
  const bool lensUp = gLfNearestAll > 0.0;
  if (!on || (softManual && softAlways) || farCacheSlot != 0 || galaxyCardBaking || skyBaking || rayTracerView || !realisticRasterView ||
      (lensUp && (!lensOn || !lensFrameFn)) || ro.isStarfield || ro.meshType != MeshType::cloud || ro.cachedRenderMode != 0 ||
      fbWidth <= 0 || fbHeight <= 0) return;
  if (!gSkyStore) {
    gSkyStore = [this](int layer, int w, int h) {
      if (!skyBakeTile || layer < 0 || layer > 2) return;
      skyBakeGot[layer] = true;
      if (gSkyPart + 1 < gSkyParts) return;          // more shares to come: it stays where it is being added up
      SkyTile& t = *skyBakeTile;
      if (!t.tex[layer]) glGenTextures(1, &t.tex[layer]);
      glActiveTexture(GL_TEXTURE11);
      glBindTexture(GL_TEXTURE_2D, t.tex[layer]);
      glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, 0, 0, w, h, 0);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glBindTexture(GL_TEXTURE_2D, 0);
      glActiveTexture(GL_TEXTURE0);
      skyBakeGot[layer] = true;
    };
    gSkyFill = [this](int layer, int, int) { SkyFillLayer(layer); };
  }
  const double reach = (ro.isGalaxy && ro.galaxyDesc.radius > 0.0f) ? (double)ro.galaxyDesc.radius
                                                                   : 3.0 * (double)ro.rmsRadius();
  if (!(reach > 0.0)) return;
  const double c[3] = {(ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0],
                       (ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1],
                       (ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2]};
  const double d = std::sqrt(c[0]*c[0] + c[1]*c[1] + c[2]*c[2]);
  if (d > 4.0 * reach) return;
  // One cloud has the sky: the one that asked first, unless a larger one asks.
  if (sky.owner != &ro) {
    if (sky.owner && sky.ownerSeen + 2 > aeFrameCounter && sky.reach >= reach) return;
    sky.owner = &ro; sky.reach = reach; sky.noTryUntil = 0; sky.still = 0;
    SkyDrop();
  }
  sky.ownerSeen = aeFrameCounter;
  if (ImGui::GetCurrentContext() && ImGui::IsAnyItemActive()) return;     // a setting is being dragged: live
  if (aeFrameCounter < sky.noTryUntil) return;

  // During the opening camera move the pictures are made for the view it ends on.
  const float zNow = launchAnim ? launchZoom : zoom;
  const size_t count = ro.particles().size();
  if (sky.zoom != zNow || sky.fbW != fbWidth || sky.fbH != fbHeight || sky.pixScale != currentPixelScale ||
      sky.epoch != galaxyCardEpoch || sky.temp != ro.cachedTemperature || sky.count != count ||
      sky.rot.x != ro.rotationDeg.x || sky.rot.y != ro.rotationDeg.y || sky.rot.z != ro.rotationDeg.z ||
      sky.pos.x != ro.coordinates.x || sky.pos.y != ro.coordinates.y || sky.pos.z != ro.coordinates.z ||
      ro.positionsDirty() || sky.grid.empty() || sky.lensKey != gLfAllKey) {
    SkyDrop();
    sky.still = 0;
    sky.lensKey = gLfAllKey;
    sky.zoom = zNow; sky.fbW = fbWidth; sky.fbH = fbHeight; sky.pixScale = currentPixelScale;
    sky.epoch = galaxyCardEpoch; sky.temp = ro.cachedTemperature; sky.count = count;
    sky.rot = ro.rotationDeg; sky.pos = ro.coordinates;
    // The directions tiles look in: rings of latitude, close enough that
    // every direction is well inside some tile's frame.
    sky.grid.clear();
    const double tV = std::tan((double)zNow * 3.14159265358979 / 360.0);
    const double tH = tV * (double)fbWidth / (double)fbHeight;
    const double aV = std::atan(0.62 * tV), aH = std::atan(0.62 * tH);
    const int rings = std::max(3, (int)std::ceil(3.14159265358979 / (2.0 * aV)) + 1);
    for (int i = 0; i < rings && sky.grid.size() < 6000; ++i) {
      const double lat = -1.5707963267949 + 3.14159265358979 * (double)i / (double)(rings - 1);
      const int n = (i == 0 || i == rings - 1) ? 1 : std::max(1, (int)std::ceil(6.28318530717959 * std::cos(lat) / (2.0 * aH)));
      for (int k = 0; k < n; ++k) {
        const double lon = 6.28318530717959 * ((double)k + 0.5 * (double)(i & 1)) / (double)n;
        sky.grid.push_back({(float)(std::cos(lat) * std::cos(lon)), (float)std::sin(lat), (float)(std::cos(lat) * std::sin(lon))});
      }
    }
    if (ro.positionsDirty()) return;
  }
  if (sky.grid.size() >= 6000) return;          // zoomed in too far for tiles to pay: live

  // Has the camera moved far enough for the cloud to shift against itself?
  const double p[3] = {gCamAnchor[0] - cameraTranslate[0], gCamAnchor[1] - cameraTranslate[1], gCamAnchor[2] - cameraTranslate[2]};
  // ...or, with a lens, for the hole to shift against what lies behind it:
  // a bent image moves several times as far as the hole does.
  double tol = 1.3e-3 * std::max(0.05 * reach, d - reach);
  if (lensUp) tol = std::min(tol, 1e-4 * gLfNearestAll);
  auto dist3 = [](const double a[3], const double b[3]) {
    return std::sqrt((a[0]-b[0])*(a[0]-b[0]) + (a[1]-b[1])*(a[1]-b[1]) + (a[2]-b[2])*(a[2]-b[2])); };
  if (dist3(p, sky.hold) > 0.25 * tol) { for (int i = 0; i < 3; ++i) sky.hold[i] = p[i]; sky.still = 0; }
  else if (sky.still < 100000) ++sky.still;
  { bool same = true;
    for (int i = 0; i < 9; ++i) { same = same && camMatrix[i] == sky.rotWas[i]; sky.rotWas[i] = camMatrix[i]; }
    sky.rotStill = same ? std::min(sky.rotStill + 1, 100000) : 0; }
  if (sky.still == 0) sky.turnDrawn = 0;
  if (sky.rotStill == 0) sky.turnDrawnRot = 0;
  bool any = false;
  for (const SkyTile& t : sky.tiles) any = any || t.ok;
  // The camera has moved off: the tiles are wrong from here. If the soft
  // layers are about to be drawn in turns, the tiles are shown this one frame
  // more, as the whole picture such a run starts from (gSkySeed): drawing
  // every sprite once to start it is the longest frame of a flight.
  bool seed = false;
  if (sky.dropNext) { SkyDrop(); any = false; sky.dropNext = false; }
  else if ((any || sky.bakeTile >= 0) && dist3(p, sky.cam) > tol) {
    static const bool seedOn = []{ const char* e = std::getenv("SKY_SEED"); return !e || std::atoi(e) != 0; }();
    if (seedOn && any && softTurnsNow > 1 && sky.shownAt + 1 >= aeFrameCounter && dist3(p, sky.cam) < 8.0 * tol) { seed = true; sky.bakeTile = -1; }
    else { SkyDrop(); any = false; }
  }

  // What the view needs, and what lies round it.
  const double tVs = std::tan((double)sky.zoom * 3.14159265358979 / 360.0);
  const double tHs = tVs * (double)fbWidth / (double)fbHeight;
  auto viewDir = [&](double x, double y, float o[3]) {       // a direction through the view, in the world
    const double v[3] = {x * tHs, y * tVs, -1.0};
    double w[3];
    for (int i = 0; i < 3; ++i) w[i] = (double)camMatrix[i] * v[0] + (double)camMatrix[3 + i] * v[1] + (double)camMatrix[6 + i] * v[2];
    const double l = std::sqrt(w[0]*w[0] + w[1]*w[1] + w[2]*w[2]);
    for (int i = 0; i < 3; ++i) o[i] = (float)(w[i] / l);
  };
  auto covers = [&](const SkyTile& t, const float q[3]) {
    const float fd = q[0]*t.f[0] + q[1]*t.f[1] + q[2]*t.f[2];
    // (the view's own tile, while the camera still looks the way it was made, is the view to its edge)
    bool own = t.cell == -2;
    for (int i = 0; i < 9 && own; ++i) own = t.face[i] == camMatrix[i];
    const float m = own ? 1.0005f : 0.97f;
    return fd > 0.0f && std::fabs(q[0]*t.r[0] + q[1]*t.r[1] + q[2]*t.r[2]) < m * (float)tHs * fd
                     && std::fabs(q[0]*t.u[0] + q[1]*t.u[1] + q[2]*t.u[2]) < m * (float)tVs * fd;
  };
  auto bestCell = [&](const float q[3]) {
    int b = 0; float bd = -2.0f;
    for (int i = 0; i < (int)sky.grid.size(); ++i) {
      const float dd = q[0]*sky.grid[i][0] + q[1]*sky.grid[i][1] + q[2]*sky.grid[i][2];
      if (dd > bd) { bd = dd; b = i; }
    }
    return b;
  };
  auto tileOf = [&](int cell) -> SkyTile* {
    for (SkyTile& t : sky.tiles) if (t.ok && t.cell == cell) return &t;
    return nullptr;
  };
  bool ready = any && zoom == sky.zoom;
  int  want = -1;
  bool mark[kSkyTiles] = {false};
  const bool viewOnly = lensUp && lensEnv != 2 && LensTouches(ro);
  auto isOwn = [&](const SkyTile& t) {
    bool own = t.cell == -2;
    for (int i = 0; i < 9 && own; ++i) own = t.face[i] == camMatrix[i];
    return own;
  };
  // The view itself, a 7 x 5 spread of directions from the middle outward...
  for (int pass = 0; pass < 2; ++pass) {
    const double span = (pass == 0) ? 1.0 : 1.6;         // ...then the same spread, wider, for what turning will show next
    for (int iy = 0; iy < 5; ++iy) for (int ix = 0; ix < 7; ++ix) {
      const int ox = (ix % 2 == 0) ? 3 + ix / 2 : 3 - (ix + 1) / 2;       // 3, 2, 4, 1, 5, 0, 6: nearest the middle first
      const int oy = (iy % 2 == 0) ? 2 + iy / 2 : 2 - (iy + 1) / 2;
      float q[3];
      viewDir(span * ((double)ox / 3.0 - 1.0), span * ((double)oy / 2.0 - 1.0), q);
      const int cell = bestCell(q);
      SkyTile* own = tileOf(cell);
      if (own) own->used = aeFrameCounter;
      else if (want < 0) want = cell;
      if (pass == 0) {
        bool cov = false;
        for (int i = 0; i < kSkyTiles; ++i)
          if (sky.tiles[i].ok && covers(sky.tiles[i], q)) { cov = cov || !viewOnly || isOwn(sky.tiles[i]); mark[i] = true; sky.tiles[i].used = aeFrameCounter; }
        ready = ready && cov;
      }
    }
    if (pass == 0 && !ready && want < 0) break;
  }
  if (viewOnly) want = -1;
  // One tile at a time, begun only while the camera holds still, and made
  // over several frames: each draws a share of the cloud's sprites onto the
  // tile (SKY_PARTS, default 8; 1 = whole in one frame, a long one).
  // A tile of the grid, made while tiles already show the view, takes more
  // frames where the cloud is costly: about 2.5 ms of a frame each.
  static const int partsEnv = []{ const char* e = std::getenv("SKY_PARTS"); return e ? std::clamp(std::atoi(e), 1, 64) : 0; }();
  // The first tile after a stop is the view itself, as the camera has it:
  // one tile then covers the whole view, where the tiles of the grid need two
  // to four to do it. The grid's follow, for turning. SKY_VIEW=0 = grid only.
  static const bool viewEnv = []{ const char* e = std::getenv("SKY_VIEW"); return !e || std::atoi(e) != 0; }();
  const bool viewTile = viewEnv && !ready && !seed && zoom == sky.zoom && !launchAnim && sky.still >= 3 && sky.rotStill >= 3;
  // While the soft layers are drawn in turns and the camera only turns, a
  // tile's share and a turn's share do not both fit a frame by a black hole:
  // they take frames about. The frame with the tile's share draws no new
  // turn (gSoftTurnRest): the camera has not moved, so the turns already
  // drawn are still the picture, and only the strip just turned into view
  // waits a frame longer. With the camera wholly still every frame is such a
  // frame. SOFT_REST=0 = both in every frame, as before.
  static const bool restEnv = []{ const char* e = std::getenv("SOFT_REST"); return !e || std::atoi(e) != 0; }();
  const bool turnsUp  = restEnv && softTurnsNow > 1 && !ready && !seed;
  const bool restOk   = turnsUp && sky.turnDrawn > softTurnsNow;                 // every turn has been drawn from here
  const bool restFull = restOk && sky.turnDrawnRot > softTurnsNow;               // ...and looking this way
  const bool skipBake = restOk && !restFull && sky.bakedLast;                    // the tile's share waits for the next frame
  bool bakedNow = false;
  if (seed) {
  } else if (skipBake) {
  } else if (sky.bakeTile >= 0) {
    bakedNow = true;
    SkyTile& t = sky.tiles[sky.bakeTile];
    if (t.cell >= 0 && sky.bakePart > 4) sky.bakeCost = std::max(sky.bakeCost, (float)std::max(gFrameGpuMs, gFrameCpuMs));
    const int part = sky.bakePart++;
    if (sky.bakePart >= sky.bakeParts) sky.bakeTile = -1;
    SkyBakeTile(ro, t, t.cell, part, sky.bakeParts);
  } else if (viewTile || (want >= 0 && sky.still >= 12)) {
    SkyTile* slot = nullptr;
    if (viewTile) for (SkyTile& t : sky.tiles) if (t.cell == -2) { slot = &t; break; }      // the last view's own tile is the one to go
    if (!slot) for (SkyTile& t : sky.tiles) if (!t.ok) { slot = &t; break; }
    if (!slot) {
      for (SkyTile& t : sky.tiles) if (t.used != aeFrameCounter && (!slot || t.used < slot->used)) slot = &t;
    }
    if (slot) {
      if (!any) for (int i = 0; i < 3; ++i) sky.cam[i] = p[i];
      if (!viewTile) {
        // the last tile's frames ran long: more, smaller shares; well inside the frame: fewer
        if (sky.bakeCost > softTargetMs)                                    sky.gridParts = std::min(32, sky.gridParts + (sky.gridParts + 2) / 3);
        else if (sky.bakeCost > 0.0f && sky.bakeCost < 0.8f * softTargetMs) sky.gridParts = std::max(8, sky.gridParts - sky.gridParts / 4);
        sky.bakeCost = 0.0f;
      }
      sky.bakeParts = partsEnv > 0 ? partsEnv : (viewTile ? 8 : sky.gridParts);
      sky.bakePart  = 1;
      sky.bakeTile  = (sky.bakeParts > 1) ? (int)(slot - sky.tiles) : -1;
      SkyBakeTile(ro, *slot, viewTile ? -2 : want, 0, sky.bakeParts);
      bakedNow = true;
    }
  }
  sky.bakedLast = bakedNow;
  if (turnsUp) {
    if (restFull || (restOk && bakedNow)) { gSoftTurnRest = true; sky.restAt = aeFrameCounter; }
    else { ++sky.turnDrawn; ++sky.turnDrawnRot; }
  }
  bool seedKeep = false;
  if (!ready) {
    if (aeFrameCounter >= sky.noTryUntil) sky.pendingAt = aeFrameCounter;
    // The camera has turned past what the tiles cover. They were the picture
    // a frame ago and still are for nearly all of the view: with the soft
    // layers about to go in turns, that is the whole picture the run starts
    // from, and the strip they do not reach fills in over its first frames.
    static const bool seedOn = []{ const char* e = std::getenv("SKY_SEED"); return !e || std::atoi(e) != 0; }();
    if (!(seedOn && !seed && any && softTurnsNow > 1 && zoom == sky.zoom && sky.shownAt + 1 >= aeFrameCounter)) return;
    seed = seedKeep = true;
  }
  sky.nShow = 0;
  for (int i = 0; i < kSkyTiles; ++i) if (mark[i] && sky.tiles[i].ok) sky.show[sky.nShow++] = i;
  if (sky.nShow == 0) return;
  // The view's own tile, while the camera looks the way it was made, is the
  // view pixel for pixel: it is shown alone, not through the grid's tiles,
  // which are turned against the view and so a little softer.
  for (int k = 0; k < sky.nShow; ++k) {
    const SkyTile& t = sky.tiles[sky.show[k]];
    bool own = t.cell == -2;
    for (int i = 0; i < 9 && own; ++i) own = t.face[i] == camMatrix[i];
    if (own) { sky.show[0] = sky.show[k]; sky.nShow = 1; break; }
  }
  ro.skyShow = true;
  gSkyMode = 2;
  if (seed) { ro.skySeed = true; gSkySeed = true; sky.dropNext = !seedKeep; for (int i = 0; i < 3; ++i) gSkySeedCam[i] = sky.cam[i]; }
  else sky.shownAt = aeFrameCounter;
}

void Renderer::SkyBakeTile(RenderedObject& ro, SkyTile& t, int cell, int part, int parts) {
  ++warmWork;
  t.ok = false; t.cell = cell;
  gSkyPart = part; gSkyParts = parts;
  float face[9];
  if (cell < 0) {                               // the view's own tile: the camera as it was when the tile was begun
    if (part == 0) for (int i = 0; i < 9; ++i) t.face[i] = camMatrix[i];
    for (int i = 0; i < 9; ++i) face[i] = t.face[i];
    for (int i = 0; i < 3; ++i) { t.r[i] = face[i]; t.u[i] = face[3 + i]; t.f[i] = -face[6 + i]; }
  } else {
    const double dirIn[3] = {(double)sky.grid[cell][0], (double)sky.grid[cell][1], (double)sky.grid[cell][2]};
    double r[3], u[3], f[3];
    CardFaceRot(dirIn, face, r, u, f);
    for (int i = 0; i < 3; ++i) { t.f[i] = (float)f[i]; t.r[i] = (float)r[i]; t.u[i] = (float)u[i]; }
    for (int i = 0; i < 9; ++i) t.face[i] = face[i];
  }
  float savedCam[9]; double savedRot[9];
  const float savedZoom = zoom;
  for (int i = 0; i < 9; ++i) { savedCam[i] = camMatrix[i]; savedRot[i] = gViewRotD[i]; camMatrix[i] = face[i]; gViewRotD[i] = (double)face[i]; }
  zoom = sky.zoom;
  const bool lensUp = gLfNearestAll > 0.0 && lensFrameFn;
  const int  lfWas  = gLfCount;
  if (lensUp) { lensFrameFn(fbHeight, true); if (!LensTouches(ro)) gLfCount = 0; }   // the lens as this tile's view has it
  skyBaking = true;
  skyBakeTile = &t;
  skyBakeGot[0] = skyBakeGot[1] = skyBakeGot[2] = false;
  gSkyMode = 1;
  PrepCloudLook(ro); UploadCloudLook(ro);
  ro.cloudDrawPhase = RenderedObject::CloudDrawPhase::Light;
  ro.renderCloud(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight);
  PrepCloudLook(ro); UploadCloudLook(ro);
  ro.cloudDrawPhase = RenderedObject::CloudDrawPhase::Dust;
  ro.renderCloud(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight);
  ro.cloudDrawPhase = RenderedObject::CloudDrawPhase::All;
  gSkyMode = 0;
  skyBaking = false;
  skyBakeTile = nullptr;
  zoom = savedZoom;
  for (int i = 0; i < 9; ++i) { camMatrix[i] = savedCam[i]; gViewRotD[i] = savedRot[i]; }
  if (lensUp) { lensFrameFn(fbHeight, false); gLfCount = lfWas; }   // and back to the view's own
  PrepCloudLook(ro); UploadCloudLook(ro);
  gSkyPart = 0; gSkyParts = 1;
  t.gain = StarScaleGain();
  t.used = aeFrameCounter;
  bool got = skyBakeGot[0] && skyBakeGot[1];
  if (gSkyBakeBroken) { gSkyBakeBroken = false; got = false; }
  if (!skyBakeGot[2] && t.tex[2] && part + 1 >= parts) { glDeleteTextures(1, &t.tex[2]); t.tex[2] = 0; }
  // The cloud was not drawing its soft layers small (too little of the view,
  // or no depth to copy): there is nothing to keep. Ask again in a while.
  if (!got) { sky.noTryUntil = aeFrameCounter + (part == 0 ? 240 : 2); sky.bakeTile = -1; }
  t.ok = got && part + 1 >= parts;         // shown once every share is on it
  if (gPerf && (!got || t.ok)) std::fprintf(stderr, "[sky] tile for cell %d: %s\n", cell, t.ok ? "made" : "NOT made");
}

void Renderer::SkyFillLayer(int layer) {
  static GLuint prog = 0, vao = 0, vbo = 0;
  if (!prog) {
    const char* vs = "#version 430 core\nlayout(location=0) in vec4 aClip; layout(location=1) in vec2 aUv; out vec2 uv;\n"
                     "void main(){ uv = aUv; gl_Position = aClip; }\n";
    const char* fs = "#version 430 core\nuniform sampler2D uTex; uniform float uGain; uniform vec2 uTan; uniform int uSelf; uniform int uN;\n"
                     "uniform vec3 uF[16]; uniform vec3 uR[16]; uniform vec3 uU[16]; uniform vec4 uHoleC; in vec2 uv; out vec4 o;\n"
                     "void main(){ vec3 d = normalize(uF[uSelf] + (2.0*uv.x - 1.0) * uTan.x * uR[uSelf] + (2.0*uv.y - 1.0) * uTan.y * uU[uSelf]);\n"
                     "  if (uHoleC.w < 1.5 && dot(d, uHoleC.xyz) < uHoleC.w) discard;\n"
                     "  float own = dot(d, uF[uSelf]);\n"
                     "  for (int i = 0; i < uN; ++i) { if (i == uSelf) continue; float fd = dot(d, uF[i]);\n"
                     "    if (fd > own + 1e-6 && abs(dot(d, uR[i])) < 0.97 * uTan.x * fd && abs(dot(d, uU[i])) < 0.97 * uTan.y * fd) discard; }\n"
                     "  o = vec4(texture(uTex, uv).rgb * uGain, 1.0); }\n";
    const GLuint v = glCreateShader(GL_VERTEX_SHADER);   glShaderSource(v, 1, &vs, nullptr); glCompileShader(v);
    const GLuint f = glCreateShader(GL_FRAGMENT_SHADER); glShaderSource(f, 1, &fs, nullptr); glCompileShader(f);
    prog = glCreateProgram(); glAttachShader(prog, v); glAttachShader(prog, f); glLinkProgram(prog);
    glDeleteShader(v); glDeleteShader(f);
    glGenVertexArrays(1, &vao); glGenBuffers(1, &vbo);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, 24 * sizeof(float), nullptr, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(4 * sizeof(float)));
    glBindVertexArray(0);
  }
  if (sky.nShow <= 0) return;
  const double tVs = std::tan((double)sky.zoom * 3.14159265358979 / 360.0);
  const double tHs = tVs * (double)sky.fbW / (double)std::max(sky.fbH, 1);
  const double tVn = std::tan((double)zoom * 3.14159265358979 / 360.0);
  const double tHn = tVn * (double)fbWidth / (double)std::max(fbHeight, 1);
  float F[48], R[48], U[48];
  for (int k = 0; k < sky.nShow; ++k) {
    const SkyTile& t = sky.tiles[sky.show[k]];
    for (int i = 0; i < 3; ++i) { F[k*3+i] = t.f[i]; R[k*3+i] = t.r[i]; U[k*3+i] = t.u[i]; }
  }
  glUseProgram(prog);
  glUniform3fv(glGetUniformLocation(prog, "uF"), sky.nShow, F);
  glUniform3fv(glGetUniformLocation(prog, "uR"), sky.nShow, R);
  glUniform3fv(glGetUniformLocation(prog, "uU"), sky.nShow, U);
  glUniform1i(glGetUniformLocation(prog, "uN"), sky.nShow);
  glUniform2f(glGetUniformLocation(prog, "uTan"), (float)tHs, (float)tVs);
  glUniform1i(glGetUniformLocation(prog, "uTex"), 11);
  glBindVertexArray(vao);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  // Each pixel is written by one tile: no blending. Tested against what is
  // in front, at the far plane, as the sprites it stands for were.
  glDisable(GL_BLEND);
  glEnable(GL_DEPTH_TEST);
  glEnable(GL_DEPTH_CLAMP);
  glDepthFunc(GL_GEQUAL);
  glDepthMask(GL_FALSE);
  glActiveTexture(GL_TEXTURE11);
  // With a black hole lens the tile was made with the hole's own shadow
  // standing in it (renderedObject.cpp, the bake's depth): what it holds
  // inside the shadow's outline is what lies in FRONT of the hole. So after
  // the far-plane pass, the outline of each hole is filled from the tile at
  // the depth of the hole's near side: its black sphere no longer hides it,
  // anything nearer than the hole still does. (hole < 0: the far-plane pass.)
  const double zn = (double)RenderedObject::sZNear, zf = (double)RenderedObject::sZFar;
  for (int hole = -1; hole < std::min(gLfCount, 4); ++hole) {
    float zAt = 0.0f;
    if (hole < 0) glUniform4f(glGetUniformLocation(prog, "uHoleC"), 0.0f, 0.0f, 0.0f, 2.0f);
    else {
      const double D = (double)gLfHoleDist[hole], Rm = 2.598 * (double)gLfHoleRs[hole];
      if (!(D > Rm * 1.0001) || !(zf > zn)) continue;
      // Depth is measured along the view's axis, not along the line to the
      // hole: off to one side the sphere's near side is at D cos(angle) - Rm.
      const double cz = -(double)gLfHoleDirV[hole*3+2];
      if (!(cz > 0.0)) continue;
      const double dn = std::max(D * cz - 1.25 * Rm, zn);     // (a quarter of its radius nearer: the drawn sphere is not exactly this one)
      zAt = (float)std::clamp(zn * (zf - dn) / ((zf - zn) * dn), 0.0, 1.0);
      glUniform4f(glGetUniformLocation(prog, "uHoleC"), gLfHoleDirW[hole*3], gLfHoleDirW[hole*3+1], gLfHoleDirW[hole*3+2],
                  (float)std::sqrt(1.0 - (Rm / D) * (Rm / D)));
    }
  for (int k = 0; k < sky.nShow; ++k) {
    const SkyTile& t = sky.tiles[sky.show[k]];
    if (!t.tex[layer]) continue;
    float v[24];
    for (int c = 0; c < 4; ++c) {
      const double sx = (c & 1) ? 1.0 : -1.0, sy = (c & 2) ? 1.0 : -1.0;
      double p[3];
      for (int i = 0; i < 3; ++i) p[i] = (double)t.f[i] + sx * tHs * (double)t.r[i] + sy * tVs * (double)t.u[i];
      const double vx = (double)camMatrix[0]*p[0] + (double)camMatrix[1]*p[1] + (double)camMatrix[2]*p[2];
      const double vy = (double)camMatrix[3]*p[0] + (double)camMatrix[4]*p[1] + (double)camMatrix[5]*p[2];
      const double w  = -((double)camMatrix[6]*p[0] + (double)camMatrix[7]*p[1] + (double)camMatrix[8]*p[2]);
      v[c*6+0] = (float)(vx / tHn); v[c*6+1] = (float)(vy / tVn); v[c*6+2] = zAt * (float)w; v[c*6+3] = (float)w;
      v[c*6+4] = (c & 1) ? 1.0f : 0.0f; v[c*6+5] = (c & 2) ? 1.0f : 0.0f;
    }
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(v), v);
    glUniform1i(glGetUniformLocation(prog, "uSelf"), k);
    // Light is shown at today's star-field gain; dust is a share let through.
    glUniform1f(glGetUniformLocation(prog, "uGain"), (layer == 1 || !(t.gain > 0.0f)) ? 1.0f : StarScaleGain() / t.gain);
    glBindTexture(GL_TEXTURE_2D, t.tex[layer]);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  glBindVertexArray(0);
}

// ── Galaxy cards (see GalaxyCard in renderer.h) ───────────────────────────────
static void CardFaceRot(const double c[3], float rot[9], double right[3], double up[3], double dir[3]) {
  const double l = std::sqrt(c[0]*c[0] + c[1]*c[1] + c[2]*c[2]);
  dir[0] = c[0] / l; dir[1] = c[1] / l; dir[2] = c[2] / l;
  double ax = 0.0, ay = 1.0, az = 0.0;
  if (std::fabs(dir[1]) > 0.9) { ax = 1.0; ay = 0.0; }
  double sx = ay*dir[2] - az*dir[1], sy = az*dir[0] - ax*dir[2], sz = ax*dir[1] - ay*dir[0];
  const double sl = std::sqrt(sx*sx + sy*sy + sz*sz);
  right[0] = sx / sl; right[1] = sy / sl; right[2] = sz / sl;
  up[0] = dir[1]*right[2] - dir[2]*right[1];
  up[1] = dir[2]*right[0] - dir[0]*right[2];
  up[2] = dir[0]*right[1] - dir[1]*right[0];
  for (int i = 0; i < 3; ++i) { rot[i] = (float)right[i]; rot[3 + i] = (float)up[i]; rot[6 + i] = (float)-dir[i]; }
}

// A hole bends what lies near it on the sky and behind it. A cloud wholly in
// front of every hole in view, or far enough to one side that its nearest
// part moves under a third of a pixel, has the same picture with the lens as
// without, so it keeps what the lens switches off for a cloud it does bend:
// its card, its culling when out of view, its sprites' own culling. In a
// universe with oversized central holes one of them is in view more often
// than not, a hundred million light years off, and it used to cost every
// cloud on screen these. LENS_SKIP=0 = a lens in view counts for every cloud.
bool Renderer::LensTouches(const RenderedObject& ro) const {
  if (gLfCount <= 0) return false;
  static const bool on = []{ const char* e = std::getenv("LENS_SKIP"); return !e || std::atoi(e) != 0; }();
  if (!on || ro.meshType != MeshType::cloud || fbHeight <= 0) return true;
  const dvec3  rel = CameraRelative(ro.coordinates, ro.localOffset);
  const double d   = std::sqrt(rel.x*rel.x + rel.y*rel.y + rel.z*rel.z);
  double Rc = std::max((double)ro.cloudBound(), 3.0 * (double)ro.rmsRadius());
  if (ro.isGalaxy) Rc = std::max(Rc, (double)ro.galaxyDesc.radius);
  Rc = std::max(Rc, 1.8 * (double)ro.galaxyChunkExtent);
  Rc *= 1.3;
  if (!(Rc > 0.0)) return true;
  const double pxPerRad = (double)fbHeight / (2.0 * std::tan((double)zoom * 3.14159265358979 / 360.0));
  for (int k = 0; k < gLfCount && k < 4; ++k) {
    const double Dl = (double)gLfHoleDist[k], rs = (double)gLfHoleRs[k];
    if (!(Dl > 0.0) || !(rs > 0.0)) continue;
    if (d + Rc < 0.9 * Dl) continue;                   // all of it in front of the hole: its light never passes it
    if (d <= Rc) return true;                          // the camera is inside it
    const double cs  = (rel.x * (double)gLfHoleDirW[k*3] + rel.y * (double)gLfHoleDirW[k*3+1] + rel.z * (double)gLfHoleDirW[k*3+2]) / d;
    const double sep = std::acos(std::clamp(cs, -1.0, 1.0)) - std::asin(std::min(Rc / d, 1.0));
    if (sep <= 0.0) return true;
    if (2.0 * rs / Dl / sep * pxPerRad > 0.3) return true;
  }
  return false;
}
namespace { struct LensHold { int was; bool on; explicit LensHold(bool skip) : was(gLfCount), on(skip) { if (on) gLfCount = 0; } ~LensHold() { if (on) gLfCount = was; } }; }

// Where the lenses in view put a point (camera-relative, world axes): the C++
// side of lfPlace (lens_forward.glsl), the direct image, each hole in turn.
// False when some hole gives it no image.
static bool LensPlacePoint(const double p[3], double out[3]) {
  const double d = std::sqrt(p[0]*p[0] + p[1]*p[1] + p[2]*p[2]);
  out[0] = p[0]; out[1] = p[1]; out[2] = p[2];
  if (!(d > 0.0)) return false;
  const double dir[3] = {p[0] / d, p[1] / d, p[2] / d};
  double o[3] = {dir[0], dir[1], dir[2]};
  for (int h = 0; h < gLfCount && h < 4; ++h) {
    const double rs = (double)gLfHoleRs[h], Dl = (double)gLfHoleDist[h];
    if (!(rs > 0.0) || !(Dl > 0.0)) continue;
    const double n[3] = {(double)gLfHoleDirW[h*3], (double)gLfHoleDirW[h*3+1], (double)gLfHoleDirW[h*3+2]};
    const double c  = dir[0]*n[0] + dir[1]*n[1] + dir[2]*n[2];
    const double t[3] = {dir[0] - n[0]*c, dir[1] - n[1]*c, dir[2] - n[2]*c};
    const double beta  = std::atan2(std::sqrt(t[0]*t[0] + t[1]*t[1] + t[2]*t[2]), c);
    const double delta = (p[0] - gLfHoleRelD[h][0]) * n[0] + (p[1] - gLfHoleRelD[h][1]) * n[1] + (p[2] - gLfHoleRelD[h][2]) * n[2];
    double theta = beta;
    if (!lensfwd::SolveTheta(beta, delta, Dl, rs, theta)) return false;
    const double co = o[0]*n[0] + o[1]*n[1] + o[2]*n[2];
    const double to[3] = {o[0] - n[0]*co, o[1] - n[1]*co, o[2] - n[2]*co};
    const double st = std::sqrt(to[0]*to[0] + to[1]*to[1] + to[2]*to[2]);
    if (st < 1e-20) continue;
    const double th = std::atan2(st, co) + (theta - beta);
    for (int i = 0; i < 3; ++i) o[i] = n[i] * std::cos(th) + (to[i] / st) * std::sin(th);
  }
  for (int i = 0; i < 3; ++i) out[i] = o[i] * d;
  return true;
}

// A cloud well off to one side of a hole is moved by its lens and not
// reshaped: every part of it goes the same few pixels the same way. Such a
// cloud can still be shown as a card, drawn without the lens and laid where
// the lens puts its middle. True when the parts of the cloud (its middle and
// six points on its rim) are moved alike to within WEAK_LENS pixels
// (default 2; 0 = a cloud a lens moves at all gets no card, as before).
// shown = where its middle lands.
bool Renderer::LensWeak(const RenderedObject& ro, const double c[3], double shown[3]) const {
  static const double tol = []{ const char* e = std::getenv("WEAK_LENS"); return e ? std::atof(e) : 2.0; }();
  shown[0] = c[0]; shown[1] = c[1]; shown[2] = c[2];
  if (!(tol > 0.0) || fbHeight <= 0) return false;
  const double d  = std::sqrt(c[0]*c[0] + c[1]*c[1] + c[2]*c[2]);
  const double Rc = std::max((double)ro.cloudBound(), std::max(3.0 * (double)ro.rmsRadius(), ro.isGalaxy ? (double)ro.galaxyDesc.radius : 0.0));
  if (!(Rc > 0.0) || !(d > 2.0 * Rc)) return false;
  const double pxPerRad = (double)fbHeight / (2.0 * std::tan((double)zoom * 3.14159265358979 / 360.0));
  double mid[3];
  if (!LensPlacePoint(c, mid)) return false;
  const double m[3] = {(mid[0] - c[0]) / d, (mid[1] - c[1]) / d, (mid[2] - c[2]) / d};      // the move, as an angle
  for (int k = 0; k < 6; ++k) {
    double p[3] = {c[0], c[1], c[2]}, q[3];
    p[k >> 1] += (k & 1) ? Rc : -Rc;
    if (!LensPlacePoint(p, q)) return false;
    const double dp = std::sqrt(p[0]*p[0] + p[1]*p[1] + p[2]*p[2]);
    double e2 = 0.0;
    for (int i = 0; i < 3; ++i) { const double e = (q[i] - p[i]) / dp - m[i]; e2 += e * e; }
    if (std::sqrt(e2) * pxPerRad > tol) return false;
  }
  for (int i = 0; i < 3; ++i) shown[i] = mid[i];
  return true;
}

// Pixels of glow, in millions, a redraw may add to a frame with the camera
// still (CARD_STILL=<M>, 0 = the whole card at once, as it used to be).
static float CardStillM() {
  static const float m = []{ const char* e = std::getenv("CARD_STILL"); return e ? (float)std::atof(e) : 6.0f; }();
  return m;
}

// A galaxy whose card would lie wholly outside the screen (it is still inside
// the wider cone cards are kept for).
static bool CardOffScreen(const float* cam, const double c[3], double tanV, int w, int h, double rpx) {
  const double depth = -((double)cam[6]*c[0] + (double)cam[7]*c[1] + (double)cam[8]*c[2]);
  if (!(depth > 0.0)) return true;
  const double k  = (double)h / (2.0 * tanV * depth);
  const double px = ((double)cam[0]*c[0] + (double)cam[1]*c[1] + (double)cam[2]*c[2]) * k;
  const double py = ((double)cam[3]*c[0] + (double)cam[4]*c[1] + (double)cam[5]*c[2]) * k;
  const double m  = 1.2 * rpx + 40.0;
  return std::fabs(px) > 0.5 * (double)w + m || std::fabs(py) > 0.5 * (double)h + m;
}

// How far out a card's cloud reaches: a galaxy's own radius, a cluster's
// furthest particle.
static double CardReach(const RenderedObject& ro) {
  return ro.cardSplit ? (double)ro.cloudBound() : (double)ro.galaxyDesc.radius;
}

int Renderer::GalaxyCardState(RenderedObject& ro) {
  static const bool on = []{ const char* e = std::getenv("GALAXY_CARDS"); return !e || std::atoi(e) != 0; }();
  if (!on || galaxyCardBaking || farCacheSlot < 0 || rayTracerView || !realisticRasterView) return 0;
  ro.cardRealShown = false;
  ro.cardDustDue = false;
  ro.cardLiveGain = 1.0f;
  if (ro.meshType != MeshType::cloud || !ro.cardOk) return 0;
  if (!ro.cardSplit && (!ro.isGalaxy || ro.look.any())) return 0;
  const double reach = CardReach(ro);
  if (!(reach > 0.0) || fbHeight <= 0) return 0;
  const double c[3] = {(ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0],
                       (ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1],
                       (ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2]};
  // A flat picture cannot be bent. One a lens only moves is laid where the
  // lens puts it (cs).
  double cs[3] = {c[0], c[1], c[2]};
  if (gLfCount > 0 && LensTouches(ro) && !LensWeak(ro, c, cs)) return 0;
  const double d = std::sqrt(c[0]*c[0] + c[1]*c[1] + c[2]*c[2]);
  const double tanV = std::tan((double)zoom * 3.14159265358979 / 360.0);
  const double rpx  = reach / d * (double)fbHeight / (2.0 * tanV);
  // The switch between the card and the live galaxy is a crossfade, not a
  // cut: how much of what shows is the card (cardMix) is eased toward 1 or 0
  // over kCardMixSec, the card laid at that share and the live galaxy drawn
  // with the rest of its light and dust. Only for a REAL galaxy (the promotion
  // keeps one that large real); a galaxy not seen for a few frames jumps.
  const int mixSlot = farCacheSlot;
  auto stepMix = [&](float target) { return StepCardMix(ro, target); };
  auto shownMix = [](float m) { return m * m * (3.0f - 2.0f * m); };
  // Near or large enough to be drawn live: an old card fades out over it.
  if (!(d > 4.0 * reach) || 2.4 * rpx + 34.0 > (double)fbHeight) {
    const float m = stepMix(0.0f);
    if (m > 0.0f) {
      auto& cs0 = galaxyCards[mixSlot];
      auto ci = cs0.find(&ro);
      if (ci != cs0.end() && ci->second.valid && !ci->second.split && ci->second.seed == ro.galaxyDesc.seed &&
          ci->second.pos.x == ro.coordinates.x && ci->second.pos.y == ro.coordinates.y && ci->second.pos.z == ro.coordinates.z) {
        cardWeightMul = shownMix(m);
        if (DrawGalaxyCard(ci->second, cs)) { ci->second.used = aeFrameCounter; ro.cardLiveGain = 1.0f - shownMix(m); }
        cardWeightMul = 1.0f;
      } else ro.cardMix[mixSlot] = 0.0f;
    }
    return 0;
  }
  if (rpx < 2.5) return 0;
  if (ro.cardSplit && rpx > 160.0) return 0;            // a cluster's card is three pictures with a wide rim: a near one is drawn live
  // Behind the camera or well off to one side: the ordinary path's own
  // culling deals with it.
  const double depth = -((double)camMatrix[6]*c[0] + (double)camMatrix[7]*c[1] + (double)camMatrix[8]*c[2]);
  const bool uiHeld = ImGui::GetCurrentContext() && (ImGui::IsAnyItemActive() || GizmoSizing());
  const int  cardBakesAFrame = !camMoving ? 2 : (OneOffTurn(1) ? 1 : 0);
  if (depth < 0.5 * d || cardAheadOnly) {
    // Out of view. A card is drawn facing its galaxy, so it is the same card
    // whichever way the camera looks: while the camera is still, the ones
    // the view does not show are made too, one a frame, and turning then
    // finds them ready. Made as each came into view, every one was a long
    // frame in the middle of the turn. CARD_AHEAD=0 = only what is in view.
    if (!cardAhead || camMoving || uiHeld || farCacheSlot != 0) return 0;
    auto& cs = galaxyCards[farCacheSlot];
    auto ci = cs.find(&ro);
    if (ci != cs.end() && ci->second.valid) {
      GalaxyCard& g = ci->second;
      const GalaxyCard::Face& f = g.face[g.cur];
      const double sizeK = (double)fbHeight / (2.0 * tanV * d);
      if (g.seed == ro.galaxyDesc.seed && g.pos.x == ro.coordinates.x && g.pos.y == ro.coordinates.y && g.pos.z == ro.coordinates.z &&
          std::fabs(sizeK / g.sizeK - 1.0) < 0.10 && g.pixScale == currentPixelScale && g.temp == ro.cachedTemperature &&
          g.rot.x == ro.rotationDeg.x && g.rot.y == ro.rotationDeg.y && g.rot.z == ro.rotationDeg.z &&
          g.farStops == farGalaxyStops && g.nearStops == nearGalaxyStops && g.epoch == galaxyCardEpoch &&
          (c[0]*f.dir[0] + c[1]*f.dir[1] + c[2]*f.dir[2]) / d > 0.99863) {
        g.used = aeFrameCounter;                        // kept while it is good
        return 0;
      }
    }
    if (CardStillM() > 0.0f && ((cardStaging && cardStaging != &ro) || cardStageFrame == aeFrameCounter)) return 0;   // one redraw in hand at a time
    if (!ro.isStarfield) return galaxyCardBakes < 1 ? 2 : 0;
    ro.cardWantsReal = true;
    if (cardStaging == &ro) { ro.cardHold = true; cardStagingSeen = aeFrameCounter; }
    return 0;
  }
  // Cards are only ever drawn FROM the real galaxy. One that is a stand-in
  // asks to be made real for a frame (cardWantsReal, read by main's promotion
  // pass), its card is drawn, and it goes back to being a stand-in with the
  // card over it. Until then the stand-in draws; once a card exists it stays
  // up, even out of date, until its replacement is drawn, so a galaxy never
  // turns into its stand-in and back.
  const bool isReal = !ro.isStarfield;
  auto& cards = galaxyCards[farCacheSlot];
  auto it = cards.find(&ro);
  if (it != cards.end() && it->second.valid) {
    GalaxyCard& g = it->second;
    if (g.seed == ro.galaxyDesc.seed &&
        g.pos.x == ro.coordinates.x && g.pos.y == ro.coordinates.y && g.pos.z == ro.coordinates.z) {
      const GalaxyCard::Face& f = g.face[g.cur];
      const double cosA  = (c[0]*f.dir[0] + c[1]*f.dir[1] + c[2]*f.dir[2]) / d;
      const double sizeK = (double)fbHeight / (2.0 * tanV * d);
      const bool fresh = std::fabs(sizeK / g.sizeK - 1.0) < 0.10 && g.pixScale == currentPixelScale &&
                         g.temp == ro.cachedTemperature &&
                         g.rot.x == ro.rotationDeg.x && g.rot.y == ro.rotationDeg.y && g.rot.z == ro.rotationDeg.z &&
                         g.farStops == farGalaxyStops && g.nearStops == nearGalaxyStops && g.epoch == galaxyCardEpoch &&
                         cosA > 0.99863;
      if (uiHeld && isReal) { g.parts = 0; return 0; }   // a setting is being dragged: the real one shows it live
      if (g.parts > 0 && !uiHeld) {                      // its redraw is part way through (GalaxyCardBake): the next step, one a frame
        if (isReal && cardStageFrame != aeFrameCounter) return 2;
        cardStagingSeen = aeFrameCounter;
        ro.cardWantsReal = true;
        ro.cardHold = true;
      } else if (!fresh && !uiHeld) {
        // A redraw waits for the last one's fade to end (its older face is
        // the one drawn into) and for another card's redraw in hand: one at
        // a time.
        static const bool stepsStill = std::getenv("CARD_STEPS_STILL") != nullptr;
        const bool inSteps = camMoving || stepsStill || CardStillM() > 0.0f;
        const bool wait = inSteps && ((g.fadeFrom > 0 && aeFrameCounter < g.fadeFrom + (unsigned long long)kCardFadeFrames) ||
                                      (cardStaging && cardStaging != &ro) || (!camMoving && cardStageFrame == aeFrameCounter));
        if (!wait) {
          if (isReal && galaxyCardBakes < cardBakesAFrame) return 2;
          ro.cardWantsReal = true;
        }
      }
      // Coming from the live galaxy: the card fades in over it, which is
      // drawn meanwhile with what is left of its light (the caller draws it).
      if (ro.cardMix[mixSlot] < 0.0f) ro.cardMix[mixSlot] = 1.0f;   // first seen as a card: no fade
      const float m = stepMix(1.0f);
      if (m < 1.0f && isReal && !g.split) {
        cardWeightMul = shownMix(m);
        const bool drew = DrawGalaxyCard(g, cs);
        cardWeightMul = 1.0f;
        if (drew) { g.used = aeFrameCounter; ro.cardLiveGain = 1.0f - shownMix(m); }
        return 0;
      }
      if (DrawGalaxyCard(g, cs)) {
        g.used = aeFrameCounter;
        ro.farBatched = false;
        ro.cardRealShown = true;
        if (g.split) { ro.cardDustDue = true; return 3; }     // its star points are still drawn, by the caller
        ro.cloudFarHandled = true;
        if (std::find(rimClouds.begin(), rimClouds.end(), &ro) == rimClouds.end()) rimClouds.push_back(&ro);
        return 1;
      }
      return 0;
    }
  }
  if (uiHeld) return 0;
  // A first card for a galaxy not on screen yet is made in steps
  // (GalaxyCardBake): the next step of one in hand, and none begun while
  // another card's redraw is.
  if (it != cards.end() && it->second.parts > 0 && it->second.first && cardStaging == &ro) {
    if (isReal && cardStageFrame != aeFrameCounter) return 2;
    cardStagingSeen = aeFrameCounter;
    ro.cardWantsReal = true;
    ro.cardHold = true;
    return 0;
  }
  if (cardStaging && cardStaging != &ro && CardOffScreen(camMatrix, c, tanV, fbWidth, fbHeight, rpx)) return 0;
  if (isReal && galaxyCardBakes < cardBakesAFrame) return 2;
  ro.cardWantsReal = true;
  return 0;
}

void Renderer::GalaxyCardBake(RenderedObject& ro) {
  PerfScope perfScope("card bake");
  ++warmWork;
  const double c[3] = {(ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0],
                       (ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1],
                       (ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2]};
  const double d    = std::sqrt(c[0]*c[0] + c[1]*c[1] + c[2]*c[2]);
  const double tanV = std::tan((double)zoom * 3.14159265358979 / 360.0);
  const double rpx  = CardReach(ro) / d * (double)fbHeight / (2.0 * tanV);
  // (A cluster's glow lobes are wide against the cluster itself and reach
  // well past its furthest star: its picture has a wider rim.)
  int half = (int)std::ceil(ro.cardSplit ? 1.6 * rpx + 40.0 : 1.2 * rpx + 16.0);
  int bw = 2 * half, bh = 2 * half;
  if ((fbWidth  - bw) & 1) ++bw;         // the crop stays on whole pixels
  if ((fbHeight - bh) & 1) ++bh;
  if (farCacheSlot < 0 || ro.isStarfield || bw > fbWidth || bh > fbHeight) { Draw(ro); return; }

  GalaxyCard& g = galaxyCards[farCacheSlot][&ro];
  const bool sameObj = g.seed == ro.galaxyDesc.seed &&
                       g.pos.x == ro.coordinates.x && g.pos.y == ro.coordinates.y && g.pos.z == ro.coordinates.z;
  const bool same = g.valid && sameObj;
  // ── In steps ────────────────────────────────────────────────────────────
  // A card is 6 to 40 ms to draw, nearly all of it the glow: tens of
  // thousands of lobes, each some twenty pixels wide, piled into a picture a
  // hundred pixels across. While the camera moves that is a frame or two
  // lost for every card redrawn. So a REDRAW made on the move is spread over
  // frames: the glow a stretch of its sprites at a time, then the rest of
  // the light, then the dust, then the second picture, with the card as it
  // was left up until the new one is whole. It is drawn from where the
  // camera was when it began, and the stretches are the same additions in
  // the same order, so it is the picture one frame would have made. A first
  // card has nothing to leave up and is still made in one go, unless its
  // galaxy is not on screen yet (cards are kept for a cone wider than the
  // view, so one turning into view is met well before it shows): then
  // nothing is owed to the screen and it is made in steps too. With the camera
  // still a redraw is in steps too, as many a frame as CardStillM allows:
  // made whole, the twenty cards a flight leaves out of date were half a
  // second of 20 to 45 ms frames just as the camera stopped, which is when it
  // is most likely to be moved again. CARD_PART=<M> = pixels of glow a step,
  // in millions (0 = never in steps).
  static const float partEnv = []{ const char* e = std::getenv("CARD_PART"); return e ? (float)std::atof(e) : 5.0f; }();
  static const bool stepsStill = std::getenv("CARD_STEPS_STILL") != nullptr;   // harness: in steps with the camera still too, to compare the two ways
  const bool moving = camMoving || stepsStill;
  const float gainNow = StarScaleGain();
  if (g.parts > 0 && !((same || (g.first && sameObj)) && cardStaging == &ro && g.bakeZoom == zoom && g.bakeFbW == fbWidth && g.bakeFbH == fbHeight &&
                       g.bakeGain == gainNow && g.bakePix == currentPixelScale && g.bakeEpoch == galaxyCardEpoch)) {
    g.parts = 0;                               // not the same redraw any more: begun again
    g.first = false;
    if (cardStaging == &ro) cardStaging = nullptr;
  }
  const bool firstOff = !same && !g.valid && CardOffScreen(camMatrix, c, tanV, fbWidth, fbHeight, rpx);
  const bool staged = g.parts > 0 ||
                      ((same || firstOff) && (moving || CardStillM() > 0.0f) && partEnv > 0.0f && farCacheSlot == 0 && (!cardStaging || cardStaging == &ro));
  if (g.parts == 0) {
    if (std::getenv("CARD_DBG")) std::fprintf(stderr, "[card] frame %llu rpx %.1f size %dx%d stars %d %s\n", (unsigned long long)aeFrameCounter, rpx, bw, bh, ro.galaxyFullStars, staged ? "in steps" : "at once");
    if (staged) {
      g.bakeTo = g.cur ^ 1;                    // the face in use stays up meanwhile
      g.parts  = std::clamp((int)std::ceil(std::min(0.085 * rpx * rpx, 38.0) / (double)partEnv), 1, 8);
      g.first  = !same;
      if (g.first) { g.face[g.cur].ok = false; g.pos = ro.coordinates; g.seed = ro.galaxyDesc.seed; }
      cardStaging = &ro;
    } else {
      g.first = false;
      if (same) { g.cur ^= 1; g.fadeFrom = aeFrameCounter; }      // the old face stays, to fade out under the new one
      else      { g.face[g.cur ^ 1].ok = false; g.fadeFrom = 0; }
      g.bakeTo = g.cur;
      g.parts  = 1;
      g.valid  = false;
    }
    g.step = 0; g.lit = false;
    g.split = ro.cardSplit;
    GalaxyCard::Face& F = g.face[g.bakeTo];
    if (!F.light) { glGenTextures(1, &F.light); glGenTextures(1, &F.white); }
    const bool newOver = g.split && !F.over;
    if (newOver) glGenTextures(1, &F.over);
    if (F.w != bw || F.h != bh || newOver) {
      for (GLuint t : {F.light, F.white, F.over}) {
        if (!t) continue;
        glBindTexture(GL_TEXTURE_2D, t);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, bw, bh, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      }
      glBindTexture(GL_TEXTURE_2D, 0);
      F.w = bw; F.h = bh;
    }
    F.ok = false;
    CardFaceRot(c, g.bakeFace, F.right, F.up, F.dir);
    for (int i = 0; i < 3; ++i) { g.bakeT[i] = cameraTranslate[i]; g.bakeAnchor[i] = gCamAnchor[i]; }
    g.bakeD = d; g.bakeTanV = tanV; g.bakeW = bw; g.bakeH = bh; g.bakeFbW = fbWidth; g.bakeFbH = fbHeight;
    g.bakeZoom = zoom; g.bakeGain = gainNow; g.bakePix = currentPixelScale; g.bakeEpoch = galaxyCardEpoch;
  }
  GalaxyCard::Face& F = g.face[g.bakeTo];
  const int steps = g.parts + 2;               // the glow's parts (the last with the rest of the light), the dust, the second picture
  int runTo = steps;
  if (staged && moving) runTo = std::min(g.step + 1, steps);
  else if (staged) {                           // still: a frame's worth of glow; the dust and the second picture are small and go with the last of it
    const double per = std::min(0.085 * rpx * rpx, 38.0) / (double)g.parts;
    double left = (double)CardStillM();
    int k = g.step;
    while (k < g.parts && (k == g.step || left >= per)) { left -= per; ++k; }
    runTo = k >= g.parts ? steps : k;
  }

  static GLuint fbo = 0;
  if (!fbo) glGenFramebuffers(1, &fbo);
  GLint prevFbo = 0, prevVp[4] = {0, 0, 0, 0};
  GLfloat prevClear[4] = {0, 0, 0, 0};
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
  glGetIntegerv(GL_VIEWPORT, prevVp);
  glGetFloatv(GL_COLOR_CLEAR_VALUE, prevClear);
  float savedCam[9]; double savedRot[9], savedT[3];
  for (int i = 0; i < 9; ++i) { savedCam[i] = camMatrix[i]; savedRot[i] = gViewRotD[i]; camMatrix[i] = g.bakeFace[i]; gViewRotD[i] = (double)g.bakeFace[i]; }
  for (int i = 0; i < 3; ++i) {
    savedT[i] = cameraTranslate[i];
    cameraTranslate[i] = (gCamAnchor[i] == g.bakeAnchor[i]) ? g.bakeT[i] : g.bakeT[i] + (gCamAnchor[i] - g.bakeAnchor[i]);
  }

  // The whole view is drawn as if the camera faced the galaxy, and only its
  // middle lands in the picture: every size in the shaders is what it is in
  // the real frame.
  galaxyCardBaking = true;
  bool ok = true;
  const int lensWas = gLfCount;                // drawn without the lens: a card is only for a cloud no lens reshapes
  gLfCount = 0;
  gCloudSoftOnly = g.split;                    // a cluster's star points stay live, over its card
  for (; g.step < runTo && ok; ++g.step) {
    const int  s     = g.step;
    const bool white = s == g.parts + 1;
    // A cluster's card (split) keeps what is drawn after the dust apart: its
    // light under the dust goes down in the light phase, its dust and the
    // light over it in the dust loop, as the cluster itself is drawn.
    const bool over  = g.split && s == g.parts;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, white ? F.white : over ? F.over : F.light, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { ok = false; break; }
    glViewport(-(fbWidth - g.bakeW) / 2, -(fbHeight - g.bakeH) / 2, fbWidth, fbHeight);
    if (s == 0 || white || over) {
      const float bg = white ? 1.0f : 0.0f;
      glClearColor(bg, bg, bg, 0.0f);
      glClear(GL_COLOR_BUFFER_BIT);
    }
    if (s < g.parts) {
      gCardGlowPart = s; gCardGlowParts = g.parts; gCardGlowOnly = s < g.parts - 1;
      Draw(ro);
      gCardGlowPart = 0; gCardGlowParts = 1; gCardGlowOnly = false;
      g.lit = ro.cloudLightDrawn;
      ro.cloudLightDrawn = false;
    } else if (g.lit && ro.realisticShading) {
      // The second picture is what the galaxy's dust lets through, and only
      // its dust is drawn for it. (It used to be the whole galaxy again on
      // white, with the first picture taken off when shown: twice the glow,
      // which is most of what a card costs to make.)
      gCloudDustOnly = white;
      PrepCloudLook(ro);
      UploadCloudLook(ro);
      ro.cloudDrawPhase = RenderedObject::CloudDrawPhase::Dust;
      ro.renderCloud(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight);
      ro.cloudDrawPhase = RenderedObject::CloudDrawPhase::All;
      gCloudDustOnly = false;
    }
  }
  galaxyCardBaking = false;
  gCloudSoftOnly = false;
  gLfCount = lensWas;
  double cs[3] = {c[0], c[1], c[2]};
  for (int i = 0; i < 9; ++i) { camMatrix[i] = savedCam[i]; gViewRotD[i] = savedRot[i]; }
  for (int i = 0; i < 3; ++i) cameraTranslate[i] = savedT[i];
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
  glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
  glClearColor(prevClear[0], prevClear[1], prevClear[2], prevClear[3]);
  if (gLfCount > 0 && LensTouches(ro)) LensWeak(ro, c, cs);
  if (!staged) ++galaxyCardBakes;
  else { cardStageFrame = aeFrameCounter; cardStagingSeen = aeFrameCounter; }
  auto showOld = [&]() {                       // the card as it was, while its redraw is in hand
    if (ShowCardMixed(ro, g, cs)) return;
    g.used = aeFrameCounter;
    if (!DrawGalaxyCard(g, cs)) { Draw(ro); return; }
    ro.farBatched = false;
    ro.cardRealShown = true;
    if (g.split) { ro.cardDustDue = true; gCloudPointsOnly = true; Draw(ro); gCloudPointsOnly = false; return; }
    ro.cloudFarHandled = true;
    if (std::find(rimClouds.begin(), rimClouds.end(), &ro) == rimClouds.end()) rimClouds.push_back(&ro);
  };
  if (!ok) {
    g.parts = 0; g.first = false;
    if (staged) { if (cardStaging == &ro) cardStaging = nullptr; showOld(); }
    else Draw(ro);
    return;
  }
  if (g.step < steps) {                        // more to come: it stays real for it
    ro.cardWantsReal = true;
    ro.cardHold = true;
    showOld();
    return;
  }
  if (staged) {
    g.cur = g.bakeTo;
    g.fadeFrom = g.first ? 0 : aeFrameCounter; // the old face fades out under the new one
    if (cardStaging == &ro) cardStaging = nullptr;
  }
  g.parts = 0; g.first = false;

  g.pos = ro.coordinates; g.seed = ro.galaxyDesc.seed; F.dist = g.bakeD;
  F.hx = g.bakeD * g.bakeTanV * (double)g.bakeW / (double)fbHeight;
  F.hy = g.bakeD * g.bakeTanV * (double)g.bakeH / (double)fbHeight;
  F.ok = true;
  g.sizeK = (double)fbHeight / (2.0 * g.bakeTanV * g.bakeD); g.pixScale = currentPixelScale;
  g.temp = ro.cachedTemperature; g.rot = ro.rotationDeg;
  F.gain = g.bakeGain; g.farStops = farGalaxyStops; g.nearStops = nearGalaxyStops; g.epoch = galaxyCardEpoch;
  g.used = aeFrameCounter;
  g.valid = true;
  if (-((double)camMatrix[6]*c[0] + (double)camMatrix[7]*c[1] + (double)camMatrix[8]*c[2]) < 0.5 * d) return;   // made ahead, out of view: nothing to lay down yet
  if (ShowCardMixed(ro, g, cs)) return;
  if (!DrawGalaxyCard(g, cs)) { g.valid = false; Draw(ro); return; }
  ro.farBatched = false;
  ro.cardRealShown = true;
  if (g.split) { ro.cardDustDue = true; gCloudPointsOnly = true; Draw(ro); gCloudPointsOnly = false; return; }
  ro.cloudFarHandled = true;
}

// what: 0 = the light phase (a galaxy's whole card; of a split card its light
// under the dust only), 1 = a split card's dust and the light over it.
// How much of a galaxy's picture is its card, eased toward the target over
// kCardMixSec (see GalaxyCardState). Unset, or unseen for two seconds, it is
// the target at once; a stand-in or a cluster never fades.
float Renderer::StepCardMix(RenderedObject& ro, float target) {
  constexpr float kCardMixSec = 0.6f;
  const int slot = std::clamp(farCacheSlot, 0, 1);
  float& m = ro.cardMix[slot];
  unsigned long long& at = ro.cardMixAt[slot];
  if (m < 0.0f || at + 120 < aeFrameCounter || ro.isStarfield || ro.cardSplit) m = target;
  else if (at != aeFrameCounter) {
    const float step = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f) / kCardMixSec;
    m = target > m ? std::min(target, m + step) : std::max(target, m - step);
  }
  at = aeFrameCounter;
  return m;
}

// A card still fading in over its live galaxy, as GalaxyCardBake shows it:
// the card at its share, the galaxy drawn with the rest. False = not fading.
bool Renderer::ShowCardMixed(RenderedObject& ro, GalaxyCard& g, const double c[3]) {
  if (ro.isStarfield || g.split || !g.valid || ro.cardMix[std::clamp(farCacheSlot, 0, 1)] < 0.0f) return false;
  const float m = StepCardMix(ro, 1.0f);
  if (!(m < 1.0f)) return false;
  const float k = m * m * (3.0f - 2.0f * m);
  cardWeightMul = k;
  const bool drew = DrawGalaxyCard(g, c);
  cardWeightMul = 1.0f;
  if (drew) g.used = aeFrameCounter;
  ro.cardLiveGain = drew ? 1.0f - k : 1.0f;
  Draw(ro);                                     // the gain stays for its dust phase; GalaxyCardState puts it back next frame
  return true;
}

bool Renderer::DrawGalaxyCard(const GalaxyCard& g, const double c[3], int what) {
  PerfScope perfScope("card draw");
  const GalaxyCard::Face& now = g.face[g.cur];
  const GalaxyCard::Face& old = g.face[g.cur ^ 1];
  if (!now.ok) return false;
  const int w = what == 1 ? 2 : g.split ? 1 : 0;
  if (old.ok && g.fadeFrom > 0 && aeFrameCounter < g.fadeFrom + (unsigned long long)kCardFadeFrames) {
    float t = (float)(aeFrameCounter - g.fadeFrom) / (float)kCardFadeFrames;
    t = t * t * (3.0f - 2.0f * t);
    if (t < 1.0f && !DrawCardFace(old, c, 1.0f - t, w)) return DrawCardFace(now, c, 1.0f, w);
    return DrawCardFace(now, c, std::max(t, 0.02f), w);
  }
  return DrawCardFace(now, c, 1.0f, w);
}

// what: 0 = multiply by the dust, add the light; 1 = add the light only;
// 2 = multiply by the dust, add the light kept apart for over it.
bool Renderer::DrawCardFace(const GalaxyCard::Face& g, const double c[3], float weight, int what) {
  static GLuint prog = 0, vao = 0, vbo = 0;
  if (!prog) {
    const char* vs = "#version 430 core\nlayout(location=0) in vec4 aClip; layout(location=1) in vec2 aUv; out vec2 uv;\n"
                     "void main(){ uv = aUv; gl_Position = aClip; }\n";
    const char* fs = "#version 430 core\nuniform sampler2D uLight; uniform sampler2D uWhite; uniform int uMode; uniform float uW; uniform float uGain; in vec2 uv; out vec4 o;\n"
                     "void main(){ vec2 e = min(uv, 1.0 - uv); float fade = smoothstep(0.0, 0.06, min(e.x, e.y)) * uW;\n"
                     "  vec3 L = texture(uLight, uv).rgb; vec3 T = clamp(texture(uWhite, uv).rgb, 0.0, 1.0);\n"
                     "  o = (uMode == 0) ? vec4(mix(vec3(1.0), T, fade), 1.0) : vec4(L * fade * uGain, 0.0); }\n";
    const GLuint v = glCreateShader(GL_VERTEX_SHADER);   glShaderSource(v, 1, &vs, nullptr); glCompileShader(v);
    const GLuint f = glCreateShader(GL_FRAGMENT_SHADER); glShaderSource(f, 1, &fs, nullptr); glCompileShader(f);
    prog = glCreateProgram(); glAttachShader(prog, v); glAttachShader(prog, f); glLinkProgram(prog);
    glDeleteShader(v); glDeleteShader(f);
    glGenVertexArrays(1, &vao); glGenBuffers(1, &vbo);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, 24 * sizeof(float), nullptr, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(4 * sizeof(float)));
    glBindVertexArray(0);
  }
  const double tanV = std::tan((double)zoom * 3.14159265358979 / 360.0);
  const double tanH = tanV * (double)fbWidth / (double)std::max(fbHeight, 1);
  const double dNow = std::sqrt(c[0]*c[0] + c[1]*c[1] + c[2]*c[2]);
  float v[24];
  double minX = 1e30, maxX = -1e30, minY = 1e30, maxY = -1e30;
  for (int k = 0; k < 4; ++k) {
    const double sx = (k & 1) ? 1.0 : -1.0, sy = (k & 2) ? 1.0 : -1.0;
    double p[3];
    for (int i = 0; i < 3; ++i) p[i] = c[i] + sx * g.hx * g.right[i] + sy * g.hy * g.up[i];
    const double vx = (double)camMatrix[0]*p[0] + (double)camMatrix[1]*p[1] + (double)camMatrix[2]*p[2];
    const double vy = (double)camMatrix[3]*p[0] + (double)camMatrix[4]*p[1] + (double)camMatrix[5]*p[2];
    const double w  = -((double)camMatrix[6]*p[0] + (double)camMatrix[7]*p[1] + (double)camMatrix[8]*p[2]);
    if (!(w > 1e-3 * dNow)) return false;
    // Positions go down as a share of the distance so they fit a float.
    const double x = vx / tanH / dNow, y = vy / tanV / dNow, ww = w / dNow;
    v[k*6+0] = (float)x; v[k*6+1] = (float)y; v[k*6+2] = 0.0f; v[k*6+3] = (float)ww;
    v[k*6+4] = (k & 1) ? 1.0f : 0.0f; v[k*6+5] = (k & 2) ? 1.0f : 0.0f;
    minX = std::min(minX, x / ww); maxX = std::max(maxX, x / ww);
    minY = std::min(minY, y / ww); maxY = std::max(maxY, y / ww);
  }
  if (maxX < -1.0 || minX > 1.0 || maxY < -1.0 || minY > 1.0) return true;    // out of view: nothing to lay down
  glUseProgram(prog);
  glBindVertexArray(vao);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(v), v);
  glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, g.white);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, (what == 2 && g.over) ? g.over : g.light);
  glUniform1i(glGetUniformLocation(prog, "uLight"), 0);
  glUniform1i(glGetUniformLocation(prog, "uWhite"), 1);
  const GLint modeLoc = glGetUniformLocation(prog, "uMode");
  glUniform1f(glGetUniformLocation(prog, "uW"), weight * cardWeightMul);
  // Its light at today's star-field gain. The gain is a plain multiply on
  // everything a cloud emits and touches none of its dust, so a change of it
  // (a dim planet coming into view) needs no redraw.
  glUniform1f(glGetUniformLocation(prog, "uGain"), (g.gain > 0.0f) ? StarScaleGain() / g.gain : 1.0f);
  // The cloud passes' own state: tested against what is in front, never
  // written, and at the far plane, which is the cleared depth.
  glEnable(GL_DEPTH_TEST);
  glEnable(GL_DEPTH_CLAMP);
  glDepthFunc(GL_GEQUAL);
  glDepthMask(GL_FALSE);
  glEnable(GL_BLEND);
  if (what != 1) {
    glBlendFunc(GL_ZERO, GL_SRC_COLOR);
    glUniform1i(modeLoc, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }
  glBlendFunc(GL_ONE, GL_ONE);
  glUniform1i(modeLoc, 1);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  glDisable(GL_BLEND);
  glDepthMask(GL_TRUE);
  glDisable(GL_DEPTH_CLAMP);
  glDepthFunc(GL_GREATER);
  glBindTexture(GL_TEXTURE_2D, 0);
  glBindVertexArray(0);
  return true;
}

void Renderer::FarCacheBeginPass(int slot) {
  static const bool on = []{ const char* e = std::getenv("FAR_CACHE"); return !e || std::atoi(e) != 0; }();
  farCacheSlot = -1;
  if (!on || slot < 0 || slot > 1 || rayTracerView) return;
  farCacheSlot = slot;
  galaxyCardBakes = 0;
  { static const int epochAt = []{ const char* e = std::getenv("CARD_EPOCH_AT"); return e ? std::atoi(e) : 0; }();   // harness: every card redrawn from that frame
    if (slot == 0 && epochAt > 0 && aeFrameCounter == (unsigned long long)epochAt) ++galaxyCardEpoch; }
  if (slot == 0 && cardStaging && cardStagingSeen + 3 < aeFrameCounter) {     // a redraw in steps whose galaxy went out of view: let go
    auto it = galaxyCards[0].find(cardStaging);
    if (it != galaxyCards[0].end()) it->second.parts = 0;
    cardStaging = nullptr;
  }
  if (slot == 0 && ImGui::GetCurrentContext() && (ImGui::IsAnyItemActive() || GizmoSizing())) ++galaxyCardEpoch;   // every card is redrawn once the control is let go
  if ((aeFrameCounter & 255) == 0) {
    // Drop the pictures of galaxies long out of use: the ones unused longest,
    // while together they hold more than CARD_MEM megabytes (64). They used
    // to go after 600 frames whatever they held, so a slow look round found
    // every galaxy behind the camera without its card and drew each again as
    // it came into view, a long frame apiece.
    static const double memMax = []{ const char* e = std::getenv("CARD_MEM"); return (e ? std::atof(e) : 64.0) * 1048576.0; }();
    auto& cards = galaxyCards[slot];
    double mem = 0.0;
    std::vector<std::pair<unsigned long long, const RenderedObject*>> idle;
    for (auto& kv : cards) {
      for (auto& f : kv.second.face) if (f.light) mem += (f.over ? 24.0 : 16.0) * (double)f.w * (double)f.h;      // two RGBA16F pictures a face, three of a cluster's
      if (kv.second.used + 600 < aeFrameCounter && kv.first != cardStaging) idle.push_back({kv.second.used, kv.first});
    }
    std::sort(idle.begin(), idle.end());
    for (const auto& id : idle) {
      auto it = cards.find(id.second);
      if (it == cards.end()) continue;
      if (mem <= memMax && it->second.used + 36000 >= aeFrameCounter) break;
      for (auto& f : it->second.face) if (f.light) { mem -= (f.over ? 24.0 : 16.0) * (double)f.w * (double)f.h; glDeleteTextures(1, &f.light); glDeleteTextures(1, &f.white); if (f.over) glDeleteTextures(1, &f.over); }
      cards.erase(it);
    }
  }
  FarCache& fc = farCache[slot];
  const double cam[3] = {gCamAnchor[0] - cameraTranslate[0], gCamAnchor[1] - cameraTranslate[1],
                         gCamAnchor[2] - cameraTranslate[2]};
  const bool ok = FarCacheHolds(slot);
  fc.seen = 0;
  fc.rep  = nullptr;
  fc.drawn = false;
  fc.drawFirst.clear(); fc.drawCount.clear();
  if (ok) return;
  ++fc.gen;
  if (fc.gen == 0) fc.gen = 1;
  fc.valid = false; fc.baking = true; fc.dirty = false; fc.vertsFresh = true;
  fc.zoom = zoom; fc.w = fbWidth; fc.h = fbHeight; fc.realistic = realisticRasterView; fc.lensCount = gLfCount; fc.farStops = farGalaxyStops;
  fc.camPos[0] = cam[0]; fc.camPos[1] = cam[1]; fc.camPos[2] = cam[2];
  fc.nearest = 0.0;
  fc.recs.clear(); fc.verts.clear(); fc.centres.clear(); fc.radii.clear(); fc.first.clear(); fc.count.clear();
}

bool Renderer::UiPoked() {
  static bool was = false;
  static int  frame = -1;
  static bool poke = false;
  if (!ImGui::GetCurrentContext()) return false;
  if (frame == ImGui::GetFrameCount()) return poke;   // one answer a frame, whoever asks
  frame = ImGui::GetFrameCount();
  poke = was;
  was = ImGui::IsAnyItemActive() || gizmoDragging;
  poke = poke || was;
  for (int b = 0; b < 3 && !poke; ++b) poke = ImGui::IsMouseClicked(b) || ImGui::IsMouseReleased(b);
  for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END && !poke; ++k)
    poke = ImGui::IsKeyPressed((ImGuiKey)k, false) || ImGui::IsKeyReleased((ImGuiKey)k);
  return poke;
}

bool Renderer::FarCacheHolds(int slot) const {
  static const bool on = []{ const char* e = std::getenv("FAR_CACHE"); return !e || std::atoi(e) != 0; }();
  if (!on || slot < 0 || slot > 1 || rayTracerView) return false;
  const FarCache& fc = farCache[slot];
  const double cam[3] = {gCamAnchor[0] - cameraTranslate[0], gCamAnchor[1] - cameraTranslate[1],
                         gCamAnchor[2] - cameraTranslate[2]};
  bool ok = fc.valid && !fc.dirty && fc.zoom == zoom && fc.w == fbWidth && fc.h == fbHeight &&
            fc.realistic == realisticRasterView && fc.lensCount == gLfCount &&
            fc.farStops == farGalaxyStops;
  if (ok) {
    const double dx = cam[0] - fc.camPos[0], dy = cam[1] - fc.camPos[1], dz = cam[2] - fc.camPos[2];
    if (std::sqrt(dx*dx + dy*dy + dz*dz) > kFarCacheMove * fc.nearest) ok = false;
  }
  // Something in the UI is held: a setting may be changing under the batch.
  if (ok && ImGui::GetCurrentContext() && ImGui::IsAnyItemActive()) ok = false;
  return ok;
}

void Renderer::FarCacheMeetAsleep(const std::vector<int>& entries, std::vector<int>& inView) {
  inView.clear();
  if (farCacheSlot < 0) return;
  FarCache& fc = farCache[farCacheSlot];
  fc.seen += (int)entries.size();
  for (int k = 0; k < (int)entries.size(); ++k)
    if (FarEntryInView(fc, entries[(size_t)k])) inView.push_back(k);
}

void Renderer::FarCacheNoteInView(RenderedObject& ro, int entry) {
  if (farCacheSlot < 0) return;
  FarCache& fc = farCache[farCacheSlot];
  if (entry < 0 || entry >= (int)fc.centres.size()) return;
  if (!fc.rep) fc.rep = &ro;
  fc.drawFirst.push_back(fc.first[entry]);
  fc.drawCount.push_back(fc.count[entry]);
  if (realisticRasterView) rimClouds.push_back(&ro);
}

void Renderer::FarCacheEndPass() {
  FlushFarGalaxies();        // a view whose every cloud is in the kept batch has no dust call to do it
  if (farCacheSlot >= 0) {
    FarCache& fc = farCache[farCacheSlot];
    if (fc.baking) { fc.baking = false; fc.valid = true; }
    // A galaxy of it that was not met this frame has gone: rebuild next frame.
    else if (fc.valid && fc.seen != (int)fc.centres.size()) fc.dirty = true;
  }
  farCacheSlot = -1;
}

bool Renderer::FarKept(const RenderedObject& ro) const {
  if (farCacheSlot < 0) return false;
  const FarCache& fc = farCache[farCacheSlot];
  return fc.valid && ro.farGen[farCacheSlot] == fc.gen;
}

bool Renderer::FarFrozen(RenderedObject& ro) {
  if (!FarKept(ro)) return false;
  FarCacheNote(farCache[farCacheSlot], ro, ro.farEntry[farCacheSlot]);
  return true;
}

// The dust loop ends on this galaxy, and the dust-density pass reads the dust
// scale the loop's last cloud left on the shared program (see DrawCloudDust).
void Renderer::FarFrozenDustTail(RenderedObject& ro) {
  if (!realisticRasterView || rayTracerView) return;
  dustLoopInfluence = ro.ownDustInfluence(dustInfluence);
  ro.uploadDustInfluenceOnly(dustLoopInfluence);
}

bool Renderer::SpaceHiddenNow() const {
  return gLandFast.hidden && farCacheSlot == 0 && realisticRasterView && !rayTracerView && !galaxyCardBaking && !skyBaking
      && aeFrameCounter == landHideStamp + 1;
}

void Renderer::FlushFarGalaxies() {
  PerfScope perfScope("far field flush");
  if (farCacheSlot >= 0) {
    FarCache& fc = farCache[farCacheSlot];
    if (!fc.drawn && fc.rep && !fc.recs.empty() && SpaceHiddenNow()) { fc.drawn = true; fc.rep = nullptr; }
    if (!fc.drawn && fc.rep && !fc.recs.empty()) {
      fc.drawn = true;
      { PerfScope ps("far field: records"); RenderedObject::updateFarCacheRecords(fc.recs, fc.centres, cameraTranslate); }
      RenderedObject& rep = *fc.rep;
      lookProjectOnly = true;
      PrepCloudLook(rep);
      UploadCloudLook(rep);
      lookProjectOnly = false;
      rep.renderFarGalaxyBatch(fc.recs, fc.verts, cameraTranslate, camMatrix, zoom, fbWidth, fbHeight,
                               !realisticRasterView, farCacheSlot, fc.vertsFresh, &fc.drawFirst, &fc.drawCount);
      fc.vertsFresh = false;
      fc.rep = nullptr;
    }
  }
  farGalaxyRecs.clear();
  farGalaxyVerts.clear();
  farGalaxyRep = nullptr;
}

void Renderer::Draw(RenderedObject& ro) {
  if (TryFarGalaxy(ro)) return;
  const LensHold lensHold(!rayTracerView && ro.meshType == MeshType::cloud && gLfCount > 0 && !LensTouches(ro));
  if (!rayTracerView) {
    if (ro.meshType == MeshType::sphere)  { ro.realisticShading = realisticRasterView; ro.renderMesh(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight);
                                            AddRimOccluder(ro); }
    if (ro.meshType == MeshType::line)    ro.renderLine(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight);
    gSpriteRefHeight = spriteRefHeight;
    // A cloud with no part in the view is not drawn. All of its particles
    // went through every pass to be clipped: a galaxy behind the camera cost
    // as much vertex work as the one in front. Its largest sprite is a
    // quarter of the view's height wide, so the view is taken a third wider
    // than it is. Not with a lens (it moves images), and not before the
    // cloud's first draw, which is where its one-off setup is done.
    // CLOUD_CULL=0 = draw them all.
    // Under a full daylight sky nothing of a cloud can be seen (SpaceHiddenNow).
    if (ro.meshType == MeshType::cloud && ro.drawnOnce() && SpaceHiddenNow()) { ro.cloudFarHandled = true; return; }
    if (ro.meshType == MeshType::cloud && realisticRasterView && !ro.isStarfield && ro.drawnOnce() &&
        gLfCount == 0 && ro.cloudBound() > 0.0f && !galaxyCardBaking && !skyBaking) {
      static const bool cullOn = []{ const char* e = std::getenv("CLOUD_CULL"); return !e || std::atoi(e) != 0; }();
      const dvec3  rel = CameraRelative(ro.coordinates, ro.localOffset);
      const double d   = std::sqrt(rel.x*rel.x + rel.y*rel.y + rel.z*rel.z);
      const double R   = (double)ro.cloudBound() * 1.25;
      if (cullOn && d > R && fbHeight > 0) {
        const double tanV  = std::tan((double)zoom * 3.14159265358979 / 360.0);
        const double tanH  = tanV * (double)fbWidth / (double)fbHeight;
        const double depth = -((double)camMatrix[6]*rel.x + (double)camMatrix[7]*rel.y + (double)camMatrix[8]*rel.z);
        const double ang   = std::acos(std::clamp(depth / d, -1.0, 1.0));
        if (ang > std::atan(1.35 * std::sqrt(tanV*tanV + tanH*tanH)) + std::asin(std::min(R / d, 1.0))) {
          ro.cloudFarHandled = true;      // no light, no dust; the dust loop still leaves its dust scale (DrawCloudDust)
          return;
        }
      }
    }
    if (ro.meshType == MeshType::cloud)   { PrepCloudLook(ro); UploadCloudLook(ro); ro.starBudget = (ro.starBudgetOverride > 0) ? ro.starBudgetOverride : starBudget; if (realisticRasterView && edgeLightStrength > 0.0f) ro.updateCloudRimFactors();
                                            // Volumetric dust: (re)splat the volume now — keyed on
                                            // cloudGpuDirty, so it must run before renderCloud clears
                                            // it. The extinction march itself runs in DrawCloudDust,
                                            // in the sprite dust's exact slot (after every cloud's
                                            // light), so the two-phase algebra is unchanged.
                                            // Light phase only; DrawCloudDust draws the dust after EVERY
                                            // cloud's light (see CloudDrawPhase in renderedObject.h).
                                            ro.cloudDrawPhase = RenderedObject::CloudDrawPhase::Light;
                                            BuildHostedStars(ro);
                                            if (realisticRasterView) { PerfScope ps("sky: decide + bake"); SkyBeforeLight(ro); }
                                            ro.cloudDrawPhase = RenderedObject::CloudDrawPhase::Light;
                                            gSoftScale = (farCacheSlot == 0 && !galaxyCardBaking && !skyBaking) ? softScaleNow : 1.0f; gSoftScaleL = (farCacheSlot == 0 && !galaxyCardBaking && !skyBaking) ? softScaleLNow : 1.0f; if (gSoftScale < softPassScale) softPassScale = gSoftScale; gSoftTurns = (farCacheSlot == 0 && !galaxyCardBaking && !skyBaking) ? softTurnsNow : 1; gSoftTimeOn = farCacheSlot == 0 && !galaxyCardBaking && !skyBaking;
                                            { PerfScope ps(ro.isStarfield ? "stand-in light" : ro.skyShow ? "real cloud light (sky shown)" : "real cloud light");
                                            ro.renderCloud(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight); }
                                            gSoftScale = 1.0f; gSoftScaleL = 1.0f; gSoftTurns = 1; gSoftTimeOn = false;
                                            gSkyMode = 0; gSkySeed = false; gSoftTurnRest = false;
                                            ro.cloudDrawPhase = RenderedObject::CloudDrawPhase::All;
                                            ro.cloudLightDrawn = true;
                                            if (realisticRasterView && std::find(rimClouds.begin(), rimClouds.end(), &ro) == rimClouds.end())
                                              rimClouds.push_back(&ro);   // deduped: the lens's extra passes draw the same cloud again, and a double
                                                                          // registration ran the dust-density pass twice (doubled density, darker skin)
                                          }
    if (ro.meshType == MeshType::grid)    ro.renderGrid(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight);
  }
  if (rayTracerView) {
    if      (ro.meshType == MeshType::plane)  { /* no-op: DispatchRaytracer called from main */ }
    else if (ro.meshType == MeshType::sphere) {
      ro.renderMeshRaytraced(cameraTranslate, rayTracedObjects, 1.0f, 0.0f, 0.0f,
                             {0.55f,0.25f,0.15f}, &rtTriangles, &rtNodes);
      if (dopplerMode) ro.renderMeshRaytracedDoppler(cameraTranslate, rtDopplerObjects, {0,0,0},
                             1.0f, 0.0f, 0.0f, {0.55f,0.25f,0.15f}, &rtTriangles, &rtNodes);
    }
    else if (ro.meshType == MeshType::cloud) {
      // RT cost scales with clouds × sample points, and a universe holds
      // THOUSANDS of chunked galaxies. Once galaxies gained a CPU sample they
      // all started feeding the RT accumulator + dust-light bake every frame:
      // 3555 galaxies x 2000 points = 7.1M points, 5 GB, ~10 s/frame — while
      // 3554 of them projected to under 0.03 PIXELS. Skip anything whose disc
      // is smaller than half a pixel at 1080p (a fixed reference, so a low RT
      // live resolution cannot cull things the final render would show).
      // The light on a stand-in's dust is worked out only where it could be
      // seen: it keeps 1.8 MB a cloud, and two thousand real galaxies (most
      // of them a pixel or more across, unlike the generated ones) came to 3.5 GB.
      bool dustLit = true;
      if (ro.isStarfield && !ro.starChunks.empty()) {
        double dx = (ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0];
        double dy = (ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1];
        double dz = (ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2];
        double d  = std::sqrt(dx*dx + dy*dy + dz*dz);
        double tanV = std::tan((double)zoom * M_PI / 180.0 * 0.5);
        double radiusPx = (d > 1.0 && tanV > 1e-6)
                        ? (double)ro.starChunks[0].extent / (d * tanV) * 0.5 * 1080.0
                        : 1e9;
        if (radiusPx < 0.5) return;
        dustLit = radiusPx >= 6.0;
      }
      // Per-cloud dust scale, matching the raster path (see ownDustInfluence).
      const float dInf = ro.ownDustInfluence(dustInfluence);
      if (dustLit)
        ro.updateCloudDustLight(dInf, dustClumpScale, dustCoverage, dustContrast, dustReddening,
                                dustSkinDepth, dustSkinContrast);
      else ro.dropDustLight();
      ro.renderCloudRaytraced(cameraTranslate, rayTracedObjects,
                              dInf, dustClumpScale, dustCoverage, dustContrast);
      if (dopplerMode) ro.renderCloudRaytracedDoppler(cameraTranslate, rtDopplerObjects,
                              dInf, dustClumpScale, dustCoverage, dustContrast);
    }
  }
}

void Renderer::DrawSkybox(RenderedObject& ro) {
  // Deep Sky: faint stars and an uneven glow, added to the sky that was just
  // cleared, so everything else is drawn over it. Cinematic raster only.
  if (!rayTracerView && realisticRasterView && ppDeepSky > 0.0f && deepSkyProgram && blitVAO) {
    const GLboolean hadDepth = glIsEnabled(GL_DEPTH_TEST), hadBlend = glIsEnabled(GL_BLEND);
    glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE);
    glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE);
    // Its noise, once: a cube map of the three values the shader would work
    // out for every pixel of every frame (see deepSkyFrag). DEEP_SKY_BAKE=0
    // works them out per pixel as before.
    static GLuint noiseCube = 0;
    static const bool bakeOn = []{ const char* e = std::getenv("DEEP_SKY_BAKE"); return !e || std::atoi(e) != 0; }();
    if (bakeOn && !noiseCube) {
      const char* vs = "#version 430 core\nout vec2 uv;\nvoid main(){ vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); uv = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
      const char* fs =
        "#version 430 core\nin vec2 uv; out vec4 o; uniform int uFace;\n"
        "float h31(vec3 p){ p = fract(p * 0.1031); p += dot(p, p.zyx + 31.32); return fract((p.x + p.y) * p.z); }\n"
        "float vnoise(vec3 p){ vec3 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);\n"
        "  return mix(mix(mix(h31(i), h31(i + vec3(1,0,0)), f.x), mix(h31(i + vec3(0,1,0)), h31(i + vec3(1,1,0)), f.x), f.y),\n"
        "             mix(mix(h31(i + vec3(0,0,1)), h31(i + vec3(1,0,1)), f.x), mix(h31(i + vec3(0,1,1)), h31(i + vec3(1,1,1)), f.x), f.y), f.z); }\n"
        "float fbm(vec3 p){ float a = 0.5, s = 0.0; for (int i = 0; i < 5; i++) { s += a * vnoise(p); p = p * 2.03 + 17.1; a *= 0.5; } return s; }\n"
        "void main(){ float s = uv.x * 2.0 - 1.0, t = uv.y * 2.0 - 1.0; vec3 d;\n"
        "  if (uFace == 0) d = vec3(1.0, -t, -s); else if (uFace == 1) d = vec3(-1.0, -t, s);\n"
        "  else if (uFace == 2) d = vec3(s, 1.0, t); else if (uFace == 3) d = vec3(s, -1.0, -t);\n"
        "  else if (uFace == 4) d = vec3(s, -t, 1.0); else d = vec3(-s, -t, -1.0);\n"
        "  d = normalize(d); o = vec4(fbm(d * 1.7 + 4.0), fbm(d * 6.5 + 9.0), fbm(d * 3.1 + 1.0), 1.0); }\n";
      const GLuint v = glCreateShader(GL_VERTEX_SHADER);   glShaderSource(v, 1, &vs, nullptr); glCompileShader(v);
      const GLuint f = glCreateShader(GL_FRAGMENT_SHADER); glShaderSource(f, 1, &fs, nullptr); glCompileShader(f);
      const GLuint bp = glCreateProgram(); glAttachShader(bp, v); glAttachShader(bp, f); glLinkProgram(bp);
      glDeleteShader(v); glDeleteShader(f);
      GLint linked = 0; glGetProgramiv(bp, GL_LINK_STATUS, &linked);
      const int N = 1024;
      glGenTextures(1, &noiseCube);
      glBindTexture(GL_TEXTURE_CUBE_MAP, noiseCube);
      for (int face = 0; face < 6; ++face)
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA16F, N, N, 0, GL_RGBA, GL_FLOAT, nullptr);
      glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
      glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
      GLint pf = 0, pv[4] = {0, 0, 0, 0};
      glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &pf);
      glGetIntegerv(GL_VIEWPORT, pv);
      GLuint fbo = 0; glGenFramebuffers(1, &fbo);
      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
      glViewport(0, 0, N, N);
      glDisable(GL_BLEND);
      glUseProgram(bp);
      glBindVertexArray(blitVAO);
      bool ok = linked != 0;
      for (int face = 0; face < 6 && ok; ++face) {
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, noiseCube, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { ok = false; break; }
        glUniform1i(glGetUniformLocation(bp, "uFace"), face);
        glDrawArrays(GL_TRIANGLES, 0, 3);
      }
      glBindVertexArray(0);
      glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)pf);
      glViewport(pv[0], pv[1], pv[2], pv[3]);
      glDeleteFramebuffers(1, &fbo);
      glDeleteProgram(bp);
      glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
      glEnable(GL_BLEND);
      if (!ok) { glDeleteTextures(1, &noiseCube); noiseCube = 0; }
    }
    const float tanV = std::tan(zoom * 3.14159265358979f / 180.0f * 0.5f);
    const float asp  = (fbHeight > 0) ? (float)fbWidth / (float)fbHeight : 1.7778f;
    const float starShare = 1.0f - 0.6f * (float)std::clamp(gGalaxyVoid, 0.0, 1.0);
    // The picture depends on which way the camera faces and on nothing about
    // where it is. While the facing, the zoom and the size hold from one
    // frame to the next (flying straight, or still), it is drawn once into a
    // texture of its own and laid on from there: one lookup a pixel in place
    // of two layers of hashed stars. The main live view only; a turn of the
    // camera draws it directly again, as before. SKY_KEEP=0 = always direct.
    static const bool keepOn = []{ const char* e = std::getenv("SKY_KEEP"); return !e || std::atoi(e) != 0; }();
    struct Kept { GLuint fbo = 0, tex = 0, prog = 0; int w = 0, h = 0; bool valid = false; float key[16] = {0}; int stable = 0; };
    static Kept kept;
    GLint skyVp[4] = {0, 0, 0, 0}; glGetIntegerv(GL_VIEWPORT, skyVp);
    float key[16];
    for (int i = 0; i < 9; ++i) key[i] = camMatrix[i];
    key[9] = tanV; key[10] = asp; key[11] = starShare;
    key[12] = (float)skyVp[2]; key[13] = (float)skyVp[3]; key[14] = (float)fbWidth; key[15] = (float)fbHeight;
    const bool keepable = keepOn && skyKeepPass && !galaxyCardBaking && !skyBaking && fbWidth > 0 && fbHeight > 0;
    bool fromKept = false;
    if (keepable) {
      const bool same = std::memcmp(key, kept.key, sizeof key) == 0;
      if (!same) { kept.valid = false; kept.stable = 0; std::memcpy(kept.key, key, sizeof key); }
      else if (kept.stable < 1000) ++kept.stable;
      fromKept = same && kept.stable >= 1;
    }
    auto drawDirect = [&](float amount, float gain) {
      glUseProgram(deepSkyProgram);
      glActiveTexture(GL_TEXTURE12);
      glBindTexture(GL_TEXTURE_CUBE_MAP, noiseCube);
      glActiveTexture(GL_TEXTURE0);
      glUniform1i(glGetUniformLocation(deepSkyProgram, "uNoise"), 12);
      glUniform1i(glGetUniformLocation(deepSkyProgram, "uBaked"), (bakeOn && noiseCube) ? 1 : 0);
      glUniformMatrix3fv(glGetUniformLocation(deepSkyProgram, "uViewToWorld"), 1, GL_FALSE, camMatrix);
      glUniform2f(glGetUniformLocation(deepSkyProgram, "uTan"), tanV * asp, tanV);
      glUniform1f(glGetUniformLocation(deepSkyProgram, "uPixAngle"), 2.0f * tanV / (float)std::max(fbHeight, 1));
      glUniform1f(glGetUniformLocation(deepSkyProgram, "uAmount"), amount);
      glUniform1f(glGetUniformLocation(deepSkyProgram, "uGain"), gain);
      glUniform1f(glGetUniformLocation(deepSkyProgram, "uStars"), starShare);
      glBindVertexArray(blitVAO); glDrawArrays(GL_TRIANGLES, 0, 6); glBindVertexArray(0);
    };
    if (fromKept && !kept.prog) {
      const char* vs = "#version 430 core\nout vec2 uv;\nvoid main(){ vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); uv = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
      const char* fs = "#version 430 core\nin vec2 uv; out vec4 o; uniform sampler2D uSky; uniform float uK;\nvoid main(){ o = vec4(texelFetch(uSky, ivec2(gl_FragCoord.xy), 0).rgb * uK, 1.0); }\n";
      const GLuint v = glCreateShader(GL_VERTEX_SHADER);   glShaderSource(v, 1, &vs, nullptr); glCompileShader(v);
      const GLuint f = glCreateShader(GL_FRAGMENT_SHADER); glShaderSource(f, 1, &fs, nullptr); glCompileShader(f);
      kept.prog = glCreateProgram(); glAttachShader(kept.prog, v); glAttachShader(kept.prog, f); glLinkProgram(kept.prog);
      glDeleteShader(v); glDeleteShader(f);
      GLint ok = 0; glGetProgramiv(kept.prog, GL_LINK_STATUS, &ok);
      if (!ok) { glDeleteProgram(kept.prog); kept.prog = 0; }
    }
    if (fromKept && !kept.prog) fromKept = false;
    if (fromKept && (skyVp[0] != 0 || skyVp[1] != 0 || skyVp[2] <= 0 || skyVp[3] <= 0)) fromKept = false;      // only a view that starts at its target's corner
    if (fromKept) {
      if (!kept.valid) {
        GLint pf = 0; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &pf);
        if (!kept.fbo) { glGenFramebuffers(1, &kept.fbo); glGenTextures(1, &kept.tex); }
        glBindTexture(GL_TEXTURE_2D, kept.tex);
        if (kept.w != skyVp[2] || kept.h != skyVp[3]) {
          glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, skyVp[2], skyVp[3], 0, GL_RGBA, GL_FLOAT, nullptr);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
          kept.w = skyVp[2]; kept.h = skyVp[3];
        }
        glBindFramebuffer(GL_FRAMEBUFFER, kept.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, kept.tex, 0);
        glDisable(GL_BLEND);
        drawDirect(1.0f, 1.0f);
        glEnable(GL_BLEND);
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)pf);
        kept.valid = true;
      }
      glUseProgram(kept.prog);
      glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, kept.tex);
      glUniform1i(glGetUniformLocation(kept.prog, "uSky"), 0);
      glUniform1f(glGetUniformLocation(kept.prog, "uK"), ppDeepSky * StarScaleGain());
      glBindVertexArray(blitVAO); glDrawArrays(GL_TRIANGLES, 0, 3); glBindVertexArray(0);
    } else {
      drawDirect(ppDeepSky, StarScaleGain());
    }
    glDepthMask(GL_TRUE);
    if (hadDepth) glEnable(GL_DEPTH_TEST);
    if (!hadBlend) glDisable(GL_BLEND);
  }
  if (rayTracerView || !spheremapEnabled) return;
  ro.renderSkybox(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight, spheremapExposure);
}

bool Renderer::BodyOutOfView(const RenderedObject& ro, double radius, float minPx) const {
  const dvec3 rel = CameraRelative(ro.coordinates, ro.localOffset);
  const double d = std::sqrt(rel.x*rel.x + rel.y*rel.y + rel.z*rel.z);
  if (!(d > radius) || fbHeight <= 0) return false;           // the camera is inside it
  const double tanV = std::tan((double)zoom * 3.14159265358979 / 360.0);
  const double tanH = tanV * (double)fbWidth / (double)fbHeight;
  const double depth = -((double)camMatrix[6]*rel.x + (double)camMatrix[7]*rel.y + (double)camMatrix[8]*rel.z);
  const double ang  = std::acos(std::clamp(depth / d, -1.0, 1.0));
  if (ang > std::atan(std::sqrt(tanV*tanV + tanH*tanH)) + std::asin(std::min(radius / d, 1.0))) return true;
  return radius / d * (double)fbHeight / (2.0 * tanV) < (double)minPx;
}

void Renderer::DrawAtmosphere(PhysicsObject& obj) {
  if (obj.inertSlot()) return;
  if (rayTracerView) return;
  if (!obj.atmosphereEnabled || obj.shaderType != ObjectType::Planet) return;
  collision::Air air;
  const bool torn = InPieces(obj.renderedObject);
  if (torn && !collision::AirOf(obj, exploreLockObj, air)) return;
  // Coming apart, the air goes as the planet loses its shape: the haze round
  // the matter is what is left of it.
  float keep = 1.0f;
  if (torn) {
    // As the planet loses its shape, and once the blast in it has run round
    // and cooled: a sphere of air over matter that is no longer a sphere only
    // dims the fire behind it. The haze round the matter is what is left of it.
    // The blast only takes the whole shell when it was strong enough to sweep
    // the whole planet (to the far side, a straight distance of 2); a smaller
    // one clears the air near where it struck and leaves the rest (atmosphereFrag).
    const float s2 = collision::ShockStrength(air.blow, 2.0f), all = std::clamp((s2 - 0.12f) / 0.18f, 0.0f, 1.0f);
    const float u = std::clamp((air.torn - 0.30f) / 0.40f, 0.0f, 1.0f), w = std::clamp((air.since - 1.5f) / 2.5f, 0.0f, 1.0f) * all * all * (3.0f - 2.0f * all);
    keep = (1.0f - u * u * (3.0f - 2.0f * u)) * (1.0f - w * w * (3.0f - 2.0f * w));
  }
  if (keep <= 0.0f) return;
  if (obj.renderedObject.landedHide || LandHides(obj.renderedObject)) return;     // from the ground the air is drawn with the site
  float r = obj.renderRadius() * activeSizeExag();
  // Off screen, or a shell under half a pixel: every generated planet with
  // air was drawing its shell every frame, wherever it was.
  if (!torn && BodyOutOfView(obj.renderedObject, (double)r * (1.0 + (double)obj.atmosphereHeight), 0.5f)) return;
  obj.atmosphereGrow = torn ? 2.0f : 1.0f;              // room for the air of a drawn-out planet (uShape)
  obj.EnsureAtmosphere(activeSizeExag());
  obj.atmosphereObject.coordinates = obj.data.position;
  obj.atmosphereObject.localOffset = obj.localOffset + (torn ? air.centre : dvec3{});
  // High over a world its air is drawn with the ground view's own sky: the shell goes out as that comes in.
  const float shell = 1.0f - LandSkyShare(obj.renderedObject);
  if (shell <= 0.0f) return;
  // The shock in the air (atmosphereFrag): where the other planet is, from
  // this one's middle, in the same camera-relative world units.
  RenderedObject::AirShock sh;
  if (torn) {
    sh.on = 1.0f;
    sh.other = vec3(air.other - air.centre);
    sh.otherR = air.otherR * activeSizeExag();
    sh.hit = air.hit; sh.since = air.since; sh.rate = air.rate; sh.hard = air.hard; sh.blow = air.blow;
    for (int i = 0; i < 6; ++i) sh.shape[i] = air.shape[i];
    sh.hotGain = std::exp2(hotMatterStops); sh.hotSqueeze = 1.0f - hotMatterRange;
  } else if (obj.impactAir.on) {
    // A small body striking it (impact.cpp): the same shock, kept near the crater.
    const auto& a = obj.impactAir;
    const float ex = activeSizeExag();
    sh.on = 1.0f; sh.other = a.other * ex; sh.otherR = a.otherR * ex; sh.hit = a.hit;
    sh.since = a.since; sh.rate = a.rate; sh.hard = a.hard;
    sh.band = a.band * ex; sh.plasma = a.plasma; sh.scale = a.scale; sh.front = a.front;
    for (int k = 0; k < 4; ++k) { sh.impG[k] = a.impG[k]; sh.impH[k] = a.impH[k]; sh.impK[k] = a.impK[k]; sh.impS[k] = a.impS[k]; }
    sh.hotGain = std::exp2(hotMatterStops); sh.hotSqueeze = 1.0f - hotMatterRange;
  }
  obj.atmosphereObject.renderAtmosphere(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight,
                                        r, r * (1.0f + obj.atmosphereHeight),
                                        obj.atmosphereFalloff, obj.atmosphereIntensity,
                                        obj.atmosphereScatter, shell * keep, &sh);
}

// Convert this object's already-resolved rings into the raytracer's ring
// records. The rotation stored on the object is world->local; the RT struct
// wants the same rows, plus the ring centre folded into ONE world position:
// local = R^T(P - C) - offset  ==  local = R^T(P - (C + R*offset)).
static void AppendRtRings(const RenderedObject& ro, const double camT[3],
                          std::vector<RtRing>& out, int owner)
{
  if (ro.resolvedRings.empty() || owner < 0) return;
  const double cx = ro.coordinates.x, cy = ro.coordinates.y, cz = ro.coordinates.z;
  for (const auto& rs : ro.resolvedRings) {
    // R (local->world) is the transpose of the stored world->local rows.
    const float* M = rs.rot;
    const float ox = M[0]*rs.center.x + M[3]*rs.center.y + M[6]*rs.center.z;
    const float oy = M[1]*rs.center.x + M[4]*rs.center.y + M[7]*rs.center.z;
    const float oz = M[2]*rs.center.x + M[5]*rs.center.y + M[8]*rs.center.z;

    RtRing r{};
    r.r0 = vec4{M[0], M[1], M[2], rs.prof1.w};                 // w = planet radius
    r.r1 = vec4{M[3], M[4], M[5], rs.shape.w};                 // w = warp
    r.r2 = vec4{M[6], M[7], M[8], (float)owner};
    r.center = vec4{
      (float)((cx - gCamAnchor[0]) + camT[0]) + ox,
      (float)((cy - gCamAnchor[1]) + camT[1]) + oy,
      (float)((cz - gCamAnchor[2]) + camT[2]) + oz, 0.0f};
    r.geom  = rs.geom;
    r.shape = vec4{rs.shape.x, rs.shape.y, rs.shape.z, rs.center.w};  // w = vertical falloff
    r.prof0 = rs.prof0;
    r.prof1 = vec4{rs.prof1.x, rs.prof1.y, rs.prof1.z, 0.0f};
    r.colorInner = vec4{rs.colorInner.x, rs.colorInner.y, rs.colorInner.z, 0.0f};
    r.colorOuter = vec4{rs.colorOuter.x, rs.colorOuter.y, rs.colorOuter.z, 0.0f};
    out.push_back(r);
  }
}

// Rings, drawn after the planet so the depth buffer already holds it and the
// far half of each ring is hidden correctly. Rasterizer only for now; the ring
// math lives in rings_common.glsl so the RT path can be added without a second
// definition of the look.
GLuint compileShaderFromFile(const std::string& path, GLenum type);   // defined with the RT setup below

// ─────────────────────────────────────────────────────────────────────────────
// Nebulae — baked volume + reduced-resolution march (see nebulaBake.glsl,
// nebulaFrag.glsl). Cost is steps x covered pixels / quality^2, one texture
// fetch per step; the field itself is evaluated once per voxel at bake time.
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::EnsureNebulaTarget(int w, int h) {
  w = std::max(1, w); h = std::max(1, h);
  // The depth format must MATCH the framebuffer this will blit scene depth
  // from: glBlitFramebuffer refuses a depth copy between different formats,
  // and the failure is SILENT (a warning, then nebulae stop being occluded).
  // Scene targets are 32F under reversed-Z, but the default framebuffer is
  // whatever GLFW gave us (24-bit normalised) and the scene is sometimes drawn
  // straight into it, so this cannot be a constant.
  // The attachment ENUM differs by target: the default framebuffer names its
  // depth GL_DEPTH, a real FBO names it GL_DEPTH_ATTACHMENT. Asking the wrong
  // one is an INVALID_ENUM that returns zeros, which reads exactly like "this
  // target has no depth" — that mistake cost a diagnosis here already.
  GLint srcFbo = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &srcFbo);
  const GLenum att = (srcFbo == 0) ? GL_DEPTH : GL_DEPTH_ATTACHMENT;
  while (glGetError() != GL_NO_ERROR) {}
  GLint srcBits = 0, srcType = 0;
  glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, att,
      GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE, &srcBits);
  glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, att,
      GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &srcType);
  while (glGetError() != GL_NO_ERROR) {}
  const unsigned wantFmt = (srcType == GL_FLOAT) ? GL_DEPTH_COMPONENT32F
                         : (srcBits >= 32)       ? GL_DEPTH_COMPONENT32
                         : (srcBits >  0)        ? GL_DEPTH_COMPONENT24
                                                 : GL_DEPTH_COMPONENT32F;
  if (nebFBO && w == nebFboW && h == nebFboH && wantFmt == nebFboDepthFmt) return;
  nebFboDepthFmt = wantFmt;
  if (!nebFBO) glGenFramebuffers(1, &nebFBO);
  if (!nebColorTex) glGenTextures(1, &nebColorTex);
  glBindTexture(GL_TEXTURE_2D, nebColorTex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (!nebDepthRBO) glGenRenderbuffers(1, &nebDepthRBO);
  glBindRenderbuffer(GL_RENDERBUFFER, nebDepthRBO);
  glRenderbufferStorage(GL_RENDERBUFFER, nebFboDepthFmt, w, h);
  glBindFramebuffer(GL_FRAMEBUFFER, nebFBO);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, nebColorTex, 0);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, nebDepthRBO);
  nebFboW = w; nebFboH = h;
}

void Renderer::BakeNebulaVolume(RenderedObject& ro) {
  if (!nebulaBakeProgram) {
    GLuint cs = compileShaderFromFile("src/shaders/nebulaBake.glsl", GL_COMPUTE_SHADER);
    if (!cs) return;
    nebulaBakeProgram = glCreateProgram();
    glAttachShader(nebulaBakeProgram, cs); glLinkProgram(nebulaBakeProgram);
    GLint ok = 0; glGetProgramiv(nebulaBakeProgram, GL_LINK_STATUS, &ok);
    glDeleteShader(cs);
    if (!ok) { std::cerr << "[nebula] bake program failed to link\n"; glDeleteProgram(nebulaBakeProgram); nebulaBakeProgram = 0; return; }
  }
  const int N = std::clamp(ro.nebVolumeWant, 32, 160);
  if (!ro.nebVolumeTex || ro.nebVolumeN != N) {
    if (!ro.nebVolumeTex) glGenTextures(1, &ro.nebVolumeTex);
    glBindTexture(GL_TEXTURE_3D, ro.nebVolumeTex);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA16F, N, N, N, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    ro.nebVolumeN = N;
  }
  glUseProgram(nebulaBakeProgram);
  glBindImageTexture(0, ro.nebVolumeTex, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
  GLint l;
  if ((l = glGetUniformLocation(nebulaBakeProgram, "uN"))             >= 0) glUniform1i(l, N);
  if ((l = glGetUniformLocation(nebulaBakeProgram, "uExtent"))        >= 0) glUniform3f(l, ro.nebExtent.x, ro.nebExtent.y, ro.nebExtent.z);
  if ((l = glGetUniformLocation(nebulaBakeProgram, "uHasSource"))     >= 0) glUniform1i(l, (ro.nebHasSource && ro.nebSourceTex) ? 1 : 0);
  if ((l = glGetUniformLocation(nebulaBakeProgram, "uNebSeed"))       >= 0) glUniform1f(l, ro.nebSeed);
  if ((l = glGetUniformLocation(nebulaBakeProgram, "uNebFront"))      >= 0) glUniform3f(l, ro.nebFront.x, ro.nebFront.y, ro.nebFront.z);
  if ((l = glGetUniformLocation(nebulaBakeProgram, "uNebLightCount")) >= 0) glUniform1i(l, ro.nebLightCount);
  if (ro.nebLightCount > 0 && (l = glGetUniformLocation(nebulaBakeProgram, "uNebLights")) >= 0)
    glUniform4fv(l, ro.nebLightCount, &ro.nebLights[0].x);
  if ((l = glGetUniformLocation(nebulaBakeProgram, "uNebExcitation")) >= 0) glUniform1f(l, ro.nebExcitation);
  if ((l = glGetUniformLocation(nebulaBakeProgram, "uNebDetail"))     >= 0) glUniform1f(l, ro.nebDetail);
  if ((l = glGetUniformLocation(nebulaBakeProgram, "uNebDensity"))    >= 0) glUniform1f(l, ro.nebDensity);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_3D, ro.nebSourceTex ? ro.nebSourceTex : ro.nebVolumeTex);
  if ((l = glGetUniformLocation(nebulaBakeProgram, "uSource"))        >= 0) glUniform1i(l, 1);
  glActiveTexture(GL_TEXTURE0);
  const int groups = (N + 7) / 8;
  glDispatchCompute(groups, groups, groups);
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  ro.nebBakeDirty = false;
}

// Splat a cloud's particles into the source volume: trilinear, normalised so
// the densest cell is ~1, in the nebula's box mapping (the two are aligned by
// "Attach": same position, rotation and extent).
void Renderer::SplatNebulaSource(RenderedObject& ro, const std::vector<CloudParticle>& pts, const vec3& cloudRotDeg) {
  const int N = std::clamp(ro.nebVolumeWant, 32, 160);
  std::vector<float> grid((size_t)N * N * N, 0.0f);
  const float R = ro.sphereRadius();
  if (R <= 0.0f || pts.empty()) { ro.nebHasSource = false; return; }
  (void)cloudRotDeg;   // aligned frames: particle local == box local
  const vec3 ext = ro.nebExtent;
  float mx = 0.0f;
  for (const auto& p : pts) {
    const float ux = (p.position.x / (R * ext.x)) * 0.5f + 0.5f;
    const float uy = (p.position.y / (R * ext.y)) * 0.5f + 0.5f;
    const float uz = (p.position.z / (R * ext.z)) * 0.5f + 0.5f;
    if (ux < 0.0f || ux >= 1.0f || uy < 0.0f || uy >= 1.0f || uz < 0.0f || uz >= 1.0f) continue;
    const float fx = ux * N - 0.5f, fy = uy * N - 0.5f, fz = uz * N - 0.5f;
    const int ix = (int)std::floor(fx), iy = (int)std::floor(fy), iz = (int)std::floor(fz);
    const float tx = fx - ix, ty = fy - iy, tz = fz - iz;
    for (int dz = 0; dz < 2; dz++) for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) {
      const int x = ix + dx, y = iy + dy, z = iz + dz;
      if (x < 0 || y < 0 || z < 0 || x >= N || y >= N || z >= N) continue;
      const float w = (dx ? tx : 1 - tx) * (dy ? ty : 1 - ty) * (dz ? tz : 1 - tz) * p.mass;
      float& g = grid[((size_t)z * N + y) * N + x];
      g += w; mx = std::max(mx, g);
    }
  }
  if (mx <= 0.0f) { ro.nebHasSource = false; return; }
  // Soft normalisation: sqrt so a few dense knots do not black out the rest.
  const float inv = 1.0f / mx;
  for (float& g : grid) g = std::sqrt(std::min(g * inv, 1.0f));
  if (!ro.nebSourceTex) glGenTextures(1, &ro.nebSourceTex);
  glBindTexture(GL_TEXTURE_3D, ro.nebSourceTex);
  glTexImage3D(GL_TEXTURE_3D, 0, GL_R16F, N, N, N, 0, GL_RED, GL_FLOAT, grid.data());
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
  ro.nebHasSource = true;
  ro.nebBakeDirty = true;
}

void Renderer::BeginNebulaPass() {
  nebPassActive = false;
  if (rayTracerView) return;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &nebSavedFBO);
  glGetIntegerv(GL_VIEWPORT, nebSavedVp);
  const int q = std::clamp(nebulaQuality, 1, 4);
  const int w = std::max(1, nebSavedVp[2] / q), h = std::max(1, nebSavedVp[3] / q);
  EnsureNebulaTarget(w, h);
  // The target is re-allocated whenever a differently sized pass runs
  // (viewport, PiP, capture), and a fresh depth buffer holds GARBAGE — which
  // depth-rejected the far face in jagged patches ("part of the mesh
  // missing"). Clear depth to far FIRST, then bring the scene depth in
  // (nearest is what GL allows for depth) so a planet in front still hides a
  // nebula; if the blit is refused (format mismatch, e.g. the default
  // framebuffer) we lose that occlusion but never draw holes.
  glBindFramebuffer(GL_FRAMEBUFFER, nebFBO);
  glViewport(0, 0, w, h);
  glDepthMask(GL_TRUE);
  glClearColor(0.f, 0.f, 0.f, 1.f);            // no emission, full transmittance
  glClearDepth(0.0);          // reversed-Z: 0 is FAR
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  while (glGetError() != GL_NO_ERROR) {}        // drop stale errors so the check below is ours
  glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)nebSavedFBO);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, nebFBO);
  glBlitFramebuffer(nebSavedVp[0], nebSavedVp[1], nebSavedVp[0] + nebSavedVp[2], nebSavedVp[1] + nebSavedVp[3],
                    0, 0, w, h, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
  if (glGetError() != GL_NO_ERROR) {
    static bool said = false;
    if (!said) { said = true; std::cerr << "[nebula] scene depth blit refused for this target; nebulae will not be occluded by solids here\n"; }
    glBindFramebuffer(GL_FRAMEBUFFER, nebFBO);
    glClear(GL_DEPTH_BUFFER_BIT);               // back to far: no holes
  }
  glBindFramebuffer(GL_FRAMEBUFFER, nebFBO);
  glViewport(0, 0, w, h);
  nebPassActive = true;
}

void Renderer::DrawNebula(PhysicsObject& obj, const std::vector<CloudParticle>* sourceParticles,
                          const vec3* sourceRotDeg) {
  if (!nebPassActive || obj.shaderType != ObjectType::Nebula) return;
  RenderedObject& ro = obj.renderedObject;
  if (obj.nebula.sourceCloud >= 0 && sourceParticles && obj.nebula.sourceDirty) {
    SplatNebulaSource(ro, *sourceParticles, sourceRotDeg ? *sourceRotDeg : vec3{0,0,0});
    obj.nebula.sourceDirty = false;
  }
  if (obj.nebula.sourceCloud < 0 && ro.nebHasSource) { ro.nebHasSource = false; ro.nebBakeDirty = true; }
  if (ro.nebBakeDirty || !ro.nebVolumeTex) {
    BakeNebulaVolume(ro);
    // The bake changed the bound program/textures; the pass FBO is untouched.
    glBindFramebuffer(GL_FRAMEBUFFER, nebFBO);
    glViewport(0, 0, nebFboW, nebFboH);
  }
  ro.realisticShading = realisticRasterView;
  // A nebula is part of the galaxy's diffuse light, so its emission sits on the
  // star-field scale like the haze and the glowing gas (see renderMesh).
  ro.cineStarFieldGain = StarScaleGain();
  // The far plane follows the nearest surface, so from beside a planet a
  // nebula a thousand light-years off lies beyond it and was clipped away
  // whole. Clamp instead, as the clouds do; this draw does not depth-test.
  glEnable(GL_DEPTH_CLAMP);
  ro.renderMesh(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight);
  glDisable(GL_DEPTH_CLAMP);
}

void Renderer::EndNebulaPass() {
  if (!nebPassActive) return;
  nebPassActive = false;
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)nebSavedFBO);
  glViewport(nebSavedVp[0], nebSavedVp[1], nebSavedVp[2], nebSavedVp[3]);
  if (!nebulaCompositeProgram || !blitVAO) return;
  glDisable(GL_DEPTH_TEST);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_SRC_ALPHA);              // dst = col + T * dst
  glUseProgram(nebulaCompositeProgram);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, nebColorTex);
  glUniform1i(nebCompLocTex, 0);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);   // scene alpha carries the lens depth map
  glBindVertexArray(blitVAO);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glBindVertexArray(0);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDisable(GL_BLEND);
  glEnable(GL_DEPTH_TEST);
}

static GLuint makeFgBuf(int w, int h) {
  GLuint t = 0;
  glGenTextures(1, &t);
  glBindTexture(GL_TEXTURE_2D, t);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);   // border: light 0 / extinction 1
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  return t;
}

void Renderer::DrawRings(PhysicsObject& obj) {
  if (InPieces(obj.renderedObject)) { if (!obj.inertSlot() && obj.hasVisibleRings()) DrawCollisionRings(obj); return; }
  if (obj.inertSlot()) return;
  if (rayTracerView) return;
  if (obj.shaderType != ObjectType::Planet || !obj.hasVisibleRings()) return;
  if (obj.simulateCollision && DrawRingSheets(obj)) return;
  const float r = obj.renderRadius() * activeSizeExag();
  {
    float outer = 0.0f;
    for (const auto& rg : obj.rings) if (rg.enabled) outer = std::max(outer, rg.outerRadius);
    if (BodyOutOfView(obj.renderedObject, (double)r * (double)outer * 1.5, 0.5f)) return;   // 1.5: a ring's centre offset and warp
  }
  obj.EnsureRingMesh();
  obj.ringMesh.coordinates = obj.data.position;
  obj.ringMesh.localOffset = obj.localOffset;
  int drawn = 0;
  for (const auto& rg : obj.rings) {
    if (!rg.enabled || rg.outerRadius <= rg.innerRadius) continue;
    if (drawn++ >= kMaxPlanetRings) break;
    obj.ringMesh.renderRing(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight,
                            r, rg, realisticRasterView);
  }
}

// Blit a list of 2D textures into a fresh GL_TEXTURE_2D_ARRAY (one per layer).
static GLuint packTextureArray(const std::vector<GLuint>& sources, int LW, int LH) {
  GLuint arr = 0;
  glGenTextures(1, &arr);
  glBindTexture(GL_TEXTURE_2D_ARRAY, arr);
  glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, LW, LH,
               (GLsizei)sources.size(), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

  GLuint readFbo = 0, drawFbo = 0;
  glGenFramebuffers(1, &readFbo);
  glGenFramebuffers(1, &drawFbo);
  for (int i = 0; i < (int)sources.size(); i++) {
    GLint sw = 0, sh = 0;
    glBindTexture(GL_TEXTURE_2D, sources[i]);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH,  &sw);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &sh);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sources[i], 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawFbo);
    glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, arr, 0, i);
    glBlitFramebuffer(0, 0, sw, sh, 0, 0, LW, LH, GL_COLOR_BUFFER_BIT, GL_LINEAR);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &readFbo);
  glDeleteFramebuffers(1, &drawFbo);
  return arr;
}

// Procedural surfaces: keep what is on the GPU in step with each object's
// recipe. A bake is a one-off pass (surfaceGen.cpp), so drawing costs what a
// textured planet costs; this only decides WHEN to bake.
//  - at most one a frame, so loading a scene full of them never hitches
//  - half resolution while the mouse is held (dragging a slider), full on release
//  - a generated universe body waits until it is more than a dot on screen
//  - a small body whose mesh was reset to a sphere (size change) is rebuilt
// The GPU's own clock, against its highest (amdgpu: pp_dpm_sclk). A GPU with
// room to spare slows its clock until it is busy most of the time, so the
// time it takes over a frame says nothing of how much more it could do, and
// a frame can come out long with the clock a quarter of the way up. Read on
// a thread of its own (a read is a third of a millisecond), only while the
// camera moves. 1 when it cannot be read: everything then goes by the times
// alone, as before. GPU_CLOCK=0 = not read.
namespace {
struct GpuClock {
  std::atomic<float>     ratio{1.0f};
  std::atomic<long long> liveMs{0};
  std::atomic<bool>      started{false};
  static long long nowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
  void touch() {
    liveMs.store(nowMs());
    if (started.exchange(true)) return;
    std::thread([this] {
      std::string path;
      for (int c = 0; c < 4 && path.empty(); ++c) {
        const std::string p = "/sys/class/drm/card" + std::to_string(c) + "/device/pp_dpm_sclk";
        if (std::ifstream(p).good()) path = p;
      }
      if (path.empty()) return;
      float ema = 1.0f;
      for (;;) {
        if (nowMs() - liveMs.load() > 500) { std::this_thread::sleep_for(std::chrono::milliseconds(200)); continue; }
        std::ifstream f(path);
        std::string line;
        float cur = 0.0f, mx = 0.0f;
        while (std::getline(f, line)) {
          const size_t c = line.find(':');
          if (c == std::string::npos) continue;
          const float v = (float)std::atof(line.c_str() + c + 1);
          mx = std::max(mx, v);
          if (line.find('*') != std::string::npos) cur = v;
        }
        if (mx > 0.0f && cur > 0.0f) { ema += 0.35f * (cur / mx - ema); ratio.store(ema); }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
      }
    }).detach();
  }
};
GpuClock gGpuClock;
}

void Renderer::NoteCameraMotion() {
  static const bool on = []{ const char* e = std::getenv("BAKE_TURNS"); return !e || std::atoi(e) != 0; }();
  double p[3];
  for (int i = 0; i < 3; ++i) p[i] = gCamAnchor[i] - (double)cameraTranslate[i];
  bool moved = (zoom != camWasZoom);
  for (int i = 0; i < 3; ++i) moved = moved || p[i] != camWasPos[i];
  for (int i = 0; i < 9; ++i) moved = moved || camMatrix[i] != camWasRot[i];
  for (int i = 0; i < 3; ++i) camWasPos[i] = p[i];
  for (int i = 0; i < 9; ++i) camWasRot[i] = camMatrix[i];
  camWasZoom = zoom;
  camMoving = on && moved;

  // ── Soft layers while the camera moves ───────────────────────────────────
  // Glow, gas and dust are most of a frame, and a moving picture does not
  // show their finest detail. While the camera moves they are drawn at a
  // share of their size chosen to keep the frame inside the display's
  // refresh: the share drops when the last frames cost more than that, and
  // creeps back up when they cost clearly less. It never goes under Motion
  // Detail (softMotionMin), and the moment the camera is still everything is
  // at full size again. SOFT_MOTION=0 = always full; SOFT_MIN / SOFT_TARGET_MS
  // override the floor and the frame time aimed for.
  {
    static const bool  softOn  = []{ const char* e = std::getenv("SOFT_MOTION"); return !e || std::atoi(e) != 0; }();
    static const float minEnv  = []{ const char* e = std::getenv("SOFT_MIN"); return e ? (float)std::atof(e) : -1.0f; }();
    static const float tgtEnv  = []{ const char* e = std::getenv("SOFT_TARGET_MS"); return e ? (float)std::atof(e) : -1.0f; }();
    static float    share = 1.0f, shown = 1.0f;
    // When the smallest size allowed still costs more than a frame has, the
    // layers are spread over frames instead (renderedObject.cpp, "soft layers
    // in turns"): 2, 3... up to SOFT_TURNS (default 6, 1 = never) frames.
    static const int turnsMax   = []{ const char* e = std::getenv("SOFT_TURNS"); return e ? std::clamp(std::atoi(e), 1, 6) : 6; }();
    static const int turnsForce = []{ const char* e = std::getenv("SOFT_TURNS_FORCE"); return e ? std::clamp(std::atoi(e), 0, 6) : 0; }();
    static int      turns = 1;
    ++gSoftTurnFrame;
    static unsigned seen = 0;
    static int      wait = 0;
    const float floorK = std::clamp(minEnv > 0.0f ? minEnv : softMotionMin, 0.3f, 1.0f);
    // Dust is drawn whole every frame, so more turns do not make it cheaper.
    // Where every turn is in use and the frame is still long (by a black
    // hole, deep in a disc), the layers go under Motion Detail, to no less
    // than two thirds of it: softer while the camera moves, and in the right place.
    // Not with Motion Detail at 1, which asks for full size always.
    const float hardK = (floorK >= 0.999f) ? 1.0f : std::max(0.3f, 0.67f * floorK);
    if (floorK >= 0.999f) share = shown = 1.0f;
    float target = tgtEnv;
    if (target <= 0.0f) {
      int hz = 60;
      if (GLFWmonitor* mon = glfwGetPrimaryMonitor()) if (const GLFWvidmode* vm = glfwGetVideoMode(mon)) if (vm->refreshRate > 0) hz = vm->refreshRate;
      target = 1000.0f / (float)hz - 1.2f;
    }
    // A simulating cloud that is taking steps changes the picture every
    // frame as a moving camera does, and is drawn the same way.
    const bool live = moved || sceneLiveHold > 0;
    if (sceneLiveHold > 0) --sceneLiveHold;
    softTargetMs = target;
    // After a stop the moving picture is kept until the sky picture's tiles
    // take over (SkyBeforeLight): they are the whole, sharp picture, made a
    // share a frame. Going back to drawing everything live for the frames in
    // between was the longest stretch of slow frames there was (70 ms each by
    // a black hole), just when the camera is most likely to be moved again.
    // No tiles on the way, or none within a second and a half: live at once.
    static const bool holdOn = []{ const char* e = std::getenv("SOFT_HOLD"); return !e || std::atoi(e) != 0; }();
    static bool wasLive = false;
    static int holdLeft = 0, sinceLive = 1000;
    if (live) { holdLeft = 90; sinceLive = 0; } else if (sinceLive < 1000) ++sinceLive;
    bool hold = false;
    if (holdOn && softOn && !live && holdLeft > 0 && (share < 0.999f || turns > 1)) {
      --holdLeft;
      const bool coming = sky.pendingAt + 2 >= aeFrameCounter, shownNow = sky.shownAt + 2 >= aeFrameCounter;
      if (coming && !shownNow) hold = true; else holdLeft = 0;
    }
    // What the soft layers themselves cost the GPU is measured (gSoftMs,
    // renderedObject.cpp), so each change is worked out, not felt for: their
    // cost goes as the square of the share and as one over the turns.
    // The size is held STEADY. It used to climb until a frame was long, fall
    // a fifth, and climb again, about once a second, and every change of
    // size shows: the galaxy's middle is a few percent brighter in a smaller
    // picture, the exposure follows it, and the whole screen flickered; and
    // the dust's fine edges are drawn or left out by the size of a pixel, so
    // they came and went. Now the size that held is remembered (ceilS) and
    // the next one up is tried only now and then: after holdLen frames, a
    // little further each time it holds, and twice as long after each time
    // it does not. One long frame alone changes nothing.
    static float ceilS = 1.0f, undoS = 1.0f;
    static int   ceilHold = 0, ceilWins = 0, holdLen = 45, sinceUp = 100000, turnBack = 300;
    static float upWas[4] = {1.0f, 1.0f, 1.0f, 1.0f};        // the last steps up: the size before each, and when
    static unsigned upAt[4] = {0, 0, 0, 0};
    static int   upN = 0;
    static int overRun = 0, noDown = 0, sinceDown = 100000;
    if (sinceDown < 100000) ++sinceDown;
    if (sinceUp < 100000) ++sinceUp;
    if (!wasLive && live) { wait = std::max(wait, 3); holdLen = 45; }   // the cost read is of frames before the move
    wasLive = live;
    if (noDown > 0) --noDown;
    // (A frame the CPU alone made long, a galaxy made real or a picture
    // baked, is not the soft layers' to make good: it used to send them to
    // their smallest and most turns for the seconds it takes to climb back.)
    const bool cpuHitch = gFrameCpuMs > (double)target && gFrameCpuMs > gFrameGpuMs + 2.0;
    static const bool clockOn = []{ const char* e = std::getenv("GPU_CLOCK"); return !e || std::atoi(e) != 0; }();
    if (clockOn && softOn && live) gGpuClock.touch();
    const float clk  = clockOn ? std::clamp(gGpuClock.ratio.load(), 0.1f, 1.0f) : 1.0f;
    const float clkK = std::pow(clk, 0.85f);                 // what the GPU's time would be with its clock all the way up, against what it is
    const bool  lazy = clk < 0.9f;                           // the clock is held back: a long frame is not for want of room
    if (softOn && live && gFrameGpuSerial != seen && cpuHitch) seen = gFrameGpuSerial;
    if (softOn && live && gFrameGpuSerial != seen && --wait <= 0) {
      seen = gFrameGpuSerial;
      const float cost = (float)std::max(gFrameGpuMs, gFrameCpuMs);
      const float goal = target * 0.95f;
      const float S = std::min((float)gSoftMs, cost);
      // Dust is drawn whole every frame (renderedObject.cpp, lowIsDust): its
      // part of the cost goes with the share alone, the rest also with the turns.
      const float Sd = gSoftDustFresh ? std::clamp((float)gSoftDustMs, 0.0f, S) : 0.0f, Sl = S - Sd;
      const int   N   = turns;
      const float s2 = share * share;
      // (Nor while the sky picture stands in for them, as it does through a
      // turn: its frames are cheap and say nothing of what drawing costs. The
      // share crept up to full on them and the first frames after were long.)
      const bool tilesUp = sky.shownAt + 4 >= aeFrameCounter || sky.restAt + 4 >= aeFrameCounter;   // (or a frame of rest)
      if (S < 0.3f || tilesUp) overRun = 0;                  // no soft layers were drawn small: nothing here changes the frame
      else if (cost > target * 1.03f && !lazy) {
        // What the soft layers may cost. Never under two milliseconds: a
        // frame that is long for some other reason is not theirs to make good.
        // (A GPU that cannot keep up reads as just over the display's own
        // period however far over it is, so a read that stays over counts
        // for more each time: the share used to come down a twelfth a step
        // through five seconds of late frames.)
        const float B    = std::max(S - (cost - goal) * (1.0f + 0.5f * (float)std::min(overRun, 2)), 2.0f);
        const bool  sure = overRun >= 1;                     // the second read over in a row: not one long frame
        ++overRun;
        if (!sure && cost < target * 1.3f) {
          wait = 1;                                          // one long frame: see whether the next is too
        } else if (sinceUp < 50 && share > undoS) {
          // A step up was one too many: back to the size before it (before
          // the first of them, when several were taken in the last third of
          // a second), and not past it again for twice as long as last time.
          float back = undoS;
          for (int i = 0; i < upN; ++i) if (gSoftTurnFrame - upAt[i] <= 24u) back = std::min(back, upWas[i]);
          share = back; ceilS = back; ceilWins = 0; upN = 0;
          holdLen = std::min(holdLen * 2, 1200); ceilHold = holdLen;
          sinceUp = 100000; overRun = 0; wait = 4;
        } else if (sinceDown < 50 && N < turnsMax) {
          // The turn given back was one too few: taken again, and not given
          // back for twice as long as last time.
          turns = N + 1; turnBack = std::min(turnBack * 2, 1200); noDown = turnBack;
          sinceDown = 100000; overRun = 0; wait = 8;
        } else {
        // Turns first, up to four. A kept share laid where it belongs is
        // hard to tell from one drawn this frame: against every sprite drawn
        // every frame at the same size, no pixel swings over 4 levels at two
        // turns and a hundred or so at six, where any smaller size differs
        // in thousands. Past four turns, laying the kept pictures costs what
        // the sprites save. Then the size, down to Motion Detail; then the
        // last turns.
        const int turnSoft = std::min(4, turnsMax);
        int n2 = N;
        if (N < turnSoft && Sl > 0.2f) {
          n2 = (B - Sd > 0.2f) ? (int)std::ceil((float)N * Sl / (B - Sd) - 0.15f) : turnSoft;
          n2 = std::clamp(n2, N + 1, turnSoft);
        } else if (share <= floorK * 1.001f && N < turnsMax) n2 = N + 1;
        if (n2 == N) {
          const float lowB = (N >= turnsMax && gSoftDustFresh) ? hardK : floorK;
          const float want2 = std::max(s2 * std::min(B / std::max(S, 1e-3f), 1.0f), 0.56f * s2);   // (the GPU's times overstate how far over it is: no fall of more than a quarter at once)
          share = std::sqrt(std::max(want2, lowB * lowB));
          ceilS = share; ceilHold = holdLen; ceilWins = 0;
        } else { ceilS = 1.0f; ceilHold = 0; ceilWins = 0; }   // more turns: what fits is not known any more
        sinceUp = 100000;
        wait  = 3;
        if (n2 != N) {                                       // (a new run starts with one whole frame: let it pass)
          turns = n2; wait = 8;
          noDown = (sinceDown < 150) ? 600 : 240;            // a turn given back too soon: not again for a while
        }
        }
      } else {
        overRun = 0;
        // (Under 0.955 of the frame, not 0.86: a GPU with room to spare slows
        // its own clock until it is busy about 0.85 to 0.9 of the time, so its
        // frame time reads 13 to 14.3 ms whatever the work, and "clearly
        // under" was a coin toss. The climb back from one long frame took ten
        // seconds of small, hopping dust.)
        // With the clock held back, the room there is can be worked out:
        // the frame as it would be with the clock all the way up (costN),
        // and the size that brings that to 0.85 of what a frame has.
        const float costN = std::max((float)gFrameGpuMs * clkK, (float)gFrameCpuMs);
        const float SN = S * clkK;
        // (At the size that held, the wait for the next try runs whatever the
        // times say: they sit just under a frame at any load, and waiting for
        // them to read low left the size small for minutes.)
        if ((lazy ? costN < goal * 0.82f : cost < target * 0.955f) || (share < 0.999f && share >= ceilS * 0.999f)) {
          const float H = 0.9f * (goal - cost);
          if (share < 0.999f) {
            float up = lazy ? share * std::min(std::sqrt(1.0f + (0.85f * goal - costN) / std::max(SN, 0.5f)), 1.25f)
                            : share * std::clamp(std::sqrt(1.0f + 0.5f * H / std::max(S, 0.5f)), 1.02f, 1.06f);
            if (share >= ceilS * 0.999f) {
              // at the size that held: the next one up after a while
              if (ceilHold > 0) { ceilHold -= 2; up = share; }
              else {
                static const float stepUp[3] = {0.06f, 0.08f, 0.10f};
                ceilS = lazy ? std::min(1.0f, up) : std::min(1.0f, share * (1.0f + stepUp[std::min(ceilWins, 2)]));
                up = ceilS; ++ceilWins;
                ceilHold = 12; holdLen = std::max(45, holdLen / 2);   // (the last one held: the next soon)
              }
            } else up = std::min(up, ceilS);
            if (up > share * 1.0001f) {
              undoS = share; sinceUp = 0;
              if (upN == 4) { for (int i = 0; i < 3; ++i) { upWas[i] = upWas[i + 1]; upAt[i] = upAt[i + 1]; } upN = 3; }
              upWas[upN] = share; upAt[upN] = gSoftTurnFrame; ++upN;
              share = std::min(1.0f, up);
            }
            wait = lazy ? 6 : 2;
          } else if (N > 1 && noDown == 0) {
            // At full size: one turn fewer is tried (what it costs cannot
            // be read off the GPU's times), and taken again if it is too much.
            turns = N - 1; wait = 8; noDown = 90; sinceDown = 0; ceilS = 1.0f;
          }
        }
      }
      share = std::clamp(share, (turns >= turnsMax && gSoftDustFresh) ? hardK : floorK, 1.0f);
    }
    share = std::clamp(share, (turns >= turnsMax && gSoftDustFresh) ? hardK : floorK, 1.0f);
    if (std::fabs(share / shown - 1.0f) > 0.05f || share == floorK || share == 1.0f) shown = share;   // not a new size every frame: the picture's grid would crawl
    softScaleNow = (softOn && (live || hold)) ? shown : 1.0f;
    softTurnsNow = (softOn && (live || hold)) ? (turnsForce > 0 ? turnsForce : turns) : 1;
    // Set by hand: the sizes and turns asked for, whenever the camera
    // moves, and nothing here changes them.
    {
      static const bool freshEnv = gSoftDustFresh, fadeEnv = gSoftFade;
      gSoftFade = fadeEnv && softFade;
      const bool manual = softManual && softOn;
      softScaleLNow = softScaleNow;
      gSoftDustFresh = manual ? softDustFresh : freshEnv;
      gSoftPuffMin = 0.0f; gSoftEdgeMin = 0.0f;
      if (manual && (live || hold || softAlways)) {
        softScaleNow  = std::clamp(softDustSize, 0.3f, 1.0f);
        softScaleLNow = std::clamp(softGlowSize, 0.3f, 1.0f);
        softTurnsNow  = std::clamp(softGlowTurns, 1, 6);
        gSoftPuffMin  = std::clamp(softPuffMin, 0.0f, 12.0f);
        gSoftEdgeMin  = std::clamp(softEdgeMin, 0.0f, 3.0f);
      }
    }
    { static const bool dbg = std::getenv("SOFT_DBG") != nullptr; static float was = -1.0f; static long n = 0; ++n;
      static int wasT = 0; if (dbg && (softScaleNow != was || softTurnsNow != wasT)) { std::fprintf(stderr, "[soft] frame %ld share %.3f turns %d (clock %.2f gpu %.1f cpu %.1f soft %.1f, dust %.1f of it, target %.1f)\n", n, softScaleNow, softTurnsNow, gGpuClock.ratio.load(), gFrameGpuMs, gFrameCpuMs, gSoftMs, gSoftDustMs, target); was = softScaleNow; wasT = softTurnsNow; } }
  }
}

void Renderer::UpdateProceduralSurfaces(std::vector<PhysicsObject>& physicsObjects) {
  const bool dragging = ImGui::IsMouseDown(ImGuiMouseButton_Left);
  bool baked = false;
  for (auto& o : physicsObjects) {
    if (o.inertSlot()) continue;
    const bool small = (o.shaderType == ObjectType::SmallBody);
    if (small) o.surface.enabled = true;
    const bool want = o.surface.enabled && (small || o.shaderType == ObjectType::Planet);
    RenderedObject& ro = o.renderedObject;
    if (!want) {
      if (o.surfaceBakedHash != 0) {             // switched off: back to the files, if any
        ro.clearTexture();
        ro.clearNormalMap();
        if (!o.texturePath.empty())   ro.loadTexture(o.texturePath, !ro.isFreeMesh());
        if (!o.normalMapPath.empty()) ro.loadNormalMap(o.normalMapPath, !ro.isFreeMesh());
        o.surfaceBakedHash = 0; o.surfaceBakedRes = 0;
        rtDirty = true;
      }
      continue;
    }
    if (baked) continue;
    const uint64_t h = SurfaceHash(o.surface) ^ (small ? 0x5bd1e995ULL : 0ULL);
    const int wantRes = dragging ? 512 : 1024;
    const bool stale = h != o.surfaceBakedHash || (!dragging && o.surfaceBakedRes < 1024)
                    || (small && !ro.isFreeMesh());
    if (!stale) continue;
    if (o.isUniverseSlot()) {
      const dvec3  rel = CameraRelative(ro.coordinates, ro.localOffset);
      const double d   = std::sqrt(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z);
      const double tanV = std::tan((double)zoom * M_PI / 360.0);
      const double px  = (d > 0.0 && tanV > 1e-9)
                           ? (double)o.visualRadius * (double)activeSizeExag() / (tanV * d) * 0.5 * (double)fbHeight
                           : 1e9;
      if (px < 3.0) continue;
    }
    if (!OneOffTurn(0)) break;                   // the camera is moving and this frame is a picture's
    if (BakeSurface(o.surface, ro, small, o.visualRadius * activeSizeExag(), wantRes)) {
      o.surfaceBakedHash = h;
      o.surfaceBakedRes  = wantRes;
      rtDirty = true;
      baked = true;
    }
  }
}

// Packs each object's diffuse texture and normal map into two GL_TEXTURE_2D_ARRAYs
// (one layer each) and assigns rtTexLayer / rtNormalLayer. Rebuilds only when the
// set of source images changes. Covers both planets and free models.
void Renderer::UpdateRtPlanetTextures(std::vector<PhysicsObject>& physicsObjects) {
  constexpr int LAYER_W = 1024, LAYER_H = 512;

  // ── Diffuse array ──
  {
    std::vector<GLuint> src; std::vector<std::string> sig;
    for (auto& obj : physicsObjects) {
      const bool baked = obj.surfaceBakedHash != 0;   // a procedural surface has no path: key on its hash
      if (obj.renderedObject.textureLoaded() && (baked || !obj.texturePath.empty())) {
        obj.renderedObject.rtTexLayer = (int)src.size();
        src.push_back(obj.renderedObject.textureHandle());
        sig.push_back(baked ? "proc:" + std::to_string(obj.surfaceBakedHash) + ":" + std::to_string(obj.surfaceBakedRes)
                            : obj.texturePath);
      } else {
        obj.renderedObject.rtTexLayer = -1;
      }
    }
    if (sig != rtTexArraySignature) {
      rtTexArraySignature = sig;
      if (rtPlanetTexArray) { glDeleteTextures(1, &rtPlanetTexArray); rtPlanetTexArray = 0; }
      if (!src.empty()) rtPlanetTexArray = packTextureArray(src, LAYER_W, LAYER_H);
      rtDirty = true;
    }
  }

  // ── Normal-map array ──
  {
    std::vector<GLuint> src; std::vector<std::string> sig;
    for (auto& obj : physicsObjects) {
      const bool baked = obj.surfaceBakedHash != 0;
      if (obj.renderedObject.normalMapLoaded() && (baked || !obj.normalMapPath.empty())) {
        obj.renderedObject.rtNormalLayer = (int)src.size();
        src.push_back(obj.renderedObject.normalMapHandle());
        sig.push_back(baked ? "proc:" + std::to_string(obj.surfaceBakedHash) + ":" + std::to_string(obj.surfaceBakedRes)
                            : obj.normalMapPath);
      } else {
        obj.renderedObject.rtNormalLayer = -1;
      }
    }
    if (sig != rtNormalArraySignature) {
      rtNormalArraySignature = sig;
      if (rtNormalTexArray) { glDeleteTextures(1, &rtNormalTexArray); rtNormalTexArray = 0; }
      if (!src.empty()) rtNormalTexArray = packTextureArray(src, LAYER_W, LAYER_H);
      rtDirty = true;
    }
  }

  // ── Night-lights array ──
  {
    std::vector<GLuint> src; std::vector<std::string> sig;
    for (auto& obj : physicsObjects) {
      if (obj.renderedObject.nightMapLoaded() && !obj.nightMapPath.empty()) {
        obj.renderedObject.rtNightLayer = (int)src.size();
        src.push_back(obj.renderedObject.nightMapHandle());
        sig.push_back(obj.nightMapPath);
      } else {
        obj.renderedObject.rtNightLayer = -1;
      }
    }
    if (sig != rtNightArraySignature) {
      rtNightArraySignature = sig;
      if (rtNightTexArray) { glDeleteTextures(1, &rtNightTexArray); rtNightTexArray = 0; }
      if (!src.empty()) rtNightTexArray = packTextureArray(src, LAYER_W, LAYER_H);
      rtDirty = true;
    }
  }
}

// Pivot for the stellar luminosity spread (see starLum() in cloudFrag.glsl).
//
// TWO pivots, because the core and the haze have different bases: the core's
// response rises with vMag (0.30 + 3.5v) while the haze's is a constant. Using
// the core's pivot for the haze made the whole scene 26% brighter, because the
// haze carries most of a galaxy's light.
//
// Solved so mean(base * exp(R*(v - p))) == mean(base) over the SAME distribution
// cloudVert draws, v = h^3 with h uniform. base and exp are correlated (both
// rise with v), so the naive E[exp(R*(v-p))] = 1 does not preserve the mean —
// it came out 2.9x too bright, which would have made the spread untunable
// because every galaxy would change brightness as you widened it.
// The pivot for one spread, solved exactly (2048 exp()).
static float SolveStarLumPivot(bool coreWeighted, float R)
{
  const int N = 2048;
  double num = 0.0, den = 0.0;
  for (int i = 0; i < N; ++i) {
    const double h = (i + 0.5) / N;
    const double v = h * h * h;                 // cloudVert: vMag = pow(h2, 3.0)
    const double base = coreWeighted ? (0.30 + 3.5 * v)   // non-starfield core
                                     : 1.0;               // haze: base is constant
    num += base * std::exp((double)R * v);
    den += base;
  }
  return (float)(std::log(num / std::max(den, 1e-12)) / (double)R);
}

float Renderer::starLumPivot(bool coreWeighted, float spread) const
{
  const float R = spread;
  if (!(R > 0.0f)) return 0.0f;
  const int kind = coreWeighted ? 1 : 0;
  // Called several times per cloud per frame. Solving it afresh each time was
  // 2048 exp() per call - with a few thousand galaxies, most of the frame.
  //
  // The PROJECT's spread is answered exactly, from a one-value cache, as it
  // always was, so nothing drawn with the project's value moves. Every other
  // value comes from a table: universe galaxies each have their own spread now
  // (seeded looks), so there are thousands of distinct values a frame and any
  // small cache of exact answers thrashes (a universe project went from 7 s to
  // 20 s to frame 90 before this). The pivot is smooth in R, so 512 samples
  // and a straight line between them are far inside what the eye can see.
  static float cachedR[2] = {-1.0f, -1.0f}, cachedPivot[2] = {0.0f, 0.0f};
  if (R == starLumSpread) {
    if (cachedR[kind] != R) { cachedR[kind] = R; cachedPivot[kind] = SolveStarLumPivot(coreWeighted, R); }
    return cachedPivot[kind];
  }
  constexpr int   kN = 512;
  constexpr float kMaxR = 9.2f;
  static float table[2][kN + 1];
  static bool  built[2] = {false, false};
  if (!built[kind]) {
    for (int i = 0; i <= kN; ++i) {
      const float r = std::max(kMaxR * (float)i / (float)kN, 1e-3f);
      table[kind][i] = SolveStarLumPivot(coreWeighted, r);
    }
    built[kind] = true;
  }
  const float x  = std::clamp(R / kMaxR, 0.0f, 1.0f) * (float)kN;
  const int   i0 = std::min((int)x, kN - 1);
  const float f  = x - (float)i0;
  return table[kind][i0] + (table[kind][i0 + 1] - table[kind][i0]) * f;
}

void Renderer::DrawCloudDust(RenderedObject& ro) {
  if (rayTracerView || ro.meshType != MeshType::cloud) return;
  // The dust loop starts once every cloud's light is down, so the first call
  // is where the far-galaxy batch belongs: its light joins the sum, then its
  // dust the product, and neither depends on the order among clouds.
  FlushFarGalaxies();
  // A cluster's card: its dust goes on here, where the cluster's own dust
  // would, and the light it draws over its dust after it. Its star points are
  // not in the card and follow, drawn as always.
  bool pointsOnly = false;
  if (ro.cardDustDue && farCacheSlot >= 0) {
    auto it = galaxyCards[farCacheSlot].find(&ro);
    if (it != galaxyCards[farCacheSlot].end() && it->second.split) {
      const double c[3] = {(ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0],
                           (ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1],
                           (ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2]};
      double cs[3] = {c[0], c[1], c[2]};
      if (gLfCount > 0 && LensTouches(ro)) LensWeak(ro, c, cs);
      DrawGalaxyCard(it->second, cs, 1);
      pointsOnly = true;
    }
  }
  ro.cardDustDue = false;
  if (ro.cloudFarHandled) {
    ro.cloudFarHandled = false;
    // The dust-density pass reads whatever dust scale the LAST cloud in the
    // loop left on the shared program. Keep leaving it.
    if (realisticRasterView) { dustLoopInfluence = ro.ownDustInfluence(dustInfluence); ro.uploadDustInfluenceOnly(dustLoopInfluence); }
    return;
  }
  if (!ro.cloudLightDrawn) return;
  ro.cloudLightDrawn = false;
  if (!ro.realisticShading) return;          // the nav path has no dust pass
  const LensHold lensHold(gLfCount > 0 && !LensTouches(ro));
  // Volumetric dust is a HYBRID: the screen look stays the signed-off sprite
  // dust (below, unchanged); the splat volume exists as the depth oracle for
  // the black-hole lens march (and future per-star/depth consumers). The full
  // marched-screen look was built and measured: the honest column through a
  // galaxy is smooth saturated fog — the granular look lives in the sprites.
  PrepCloudLook(ro);                 // another cloud's draw has been through the shared program since
  UploadCloudLook(ro);
  dustLoopInfluence = ro.ownDustInfluence(dustInfluence);
  ro.cloudDrawPhase = RenderedObject::CloudDrawPhase::Dust;
  gSkyMode = (ro.skyShow && farCacheSlot == 0 && !galaxyCardBaking) ? 2 : 0;
  gSkySeed = gSkyMode == 2 && ro.skySeed;
  gSoftScale = (farCacheSlot == 0 && !galaxyCardBaking && !skyBaking) ? softScaleNow : 1.0f; gSoftScaleL = (farCacheSlot == 0 && !galaxyCardBaking && !skyBaking) ? softScaleLNow : 1.0f; if (gSoftScale < softPassScale) softPassScale = gSoftScale; gSoftTurns = (farCacheSlot == 0 && !galaxyCardBaking && !skyBaking) ? softTurnsNow : 1; gSoftTimeOn = farCacheSlot == 0 && !galaxyCardBaking && !skyBaking;
  gCloudPointsOnly = pointsOnly;
  { PerfScope ps(ro.isStarfield ? "stand-in dust" : ro.skyShow ? "real cloud dust (sky shown)" : "real cloud dust");
  ro.renderCloud(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight); }
  gCloudPointsOnly = false;
  gSoftScale = 1.0f; gSoftScaleL = 1.0f; gSoftTurns = 1; gSoftTimeOn = false;
  gSkyMode = 0; gSkySeed = false;
  ro.cloudDrawPhase = RenderedObject::CloudDrawPhase::All;
}

// ── Impostor tuning (see DrawObjectImpostor) ──────────────────────────────────
// Sizes are in pixels AT spriteRefHeight and are scaled by the render height,
// so every one of these is really a fraction of frame height.
// Sprite RADIUS floor — and it must stay SMALL. The apparent size of one of
// these does not come from the sprite, it comes from the post chain: a bright
// point blooms, and spikeSourceFrag then gives it diffraction spikes. That pass
// keeps only the energy by which a pixel exceeds its brightest neighbour SIX
// half-res texels away (12 px at full res), so a wide soft disc cancels itself
// and gets no spikes at all — it just sits there as a ball. The floor is only
// as large as the anti-twinkle limit demands: under ~1.5 px the Gaussian's
// sigma drops below half a pixel and the dot's peak starts to depend on where
// inside a pixel it lands.
static constexpr double kImpostorDotPx  = 1.60;
static constexpr double kImpostorFadeLo = 1.00;  // below this the impostor carries everything
// The handover MUST sit at the dot radius. Below the floor the sprite is
// kImpostorDotPx across; the mesh at screenPx = kImpostorDotPx is exactly the
// same size on screen, so the object neither grows nor shrinks as one takes
// over from the other. Setting this anywhere else puts a visible step there.
static constexpr double kImpostorFadeHi = kImpostorDotPx;
// How much of the true dynamic range survives. The flux is computed EXACTLY —
// albedo x radius^2 x phase / (star distance^2 x camera distance^2) — and then
// raised to this power, which is order-preserving: whatever is really brighter
// stays brighter, the ratios just shrink. 1 = physically exact (and unviewable:
// one fixed exposure cannot hold 1e9), 0 = every object identical.
//
// The earlier version compressed the object's ANGULAR SIZE instead, as the
// cloud path does. That is right for a galaxy, where size and distance are the
// whole story, and wrong here: it squashed radius^2 to radius^0.1, so a body's
// own size stopped counting and only its distance from its star mattered.
// Jupiter came out SEVEN TIMES DIMMER than Mars, when it should be forty times
// brighter. Compressing the finished flux keeps the physics and only costs
// contrast.
static constexpr double kImpostorRange = 0.32;
// A black hole does not go through any of that: it emits nothing, so it has no
// flux to compress and its "size" is an event horizon a hundred-millionth of a
// pixel across, which any flux law sends to zero. The marker keeps the simple
// angular-size law, with its own exponent.
static constexpr double kImpostorMarkerFalloff = 0.05;
// The marker's own level. It cannot share kImpostorGain: that one multiplies a
// FLUX raised to kImpostorRange, this one multiplies a bare ratio, so the same
// number means nothing like the same thing on the two paths.
static constexpr double kImpostorMarkerGain = 0.60;
// Ceiling on a dot's peak, applied as a soft knee (x -> x/(1+x/max)) so it
// never introduces a hard edge and NEVER reorders anything: whatever was
// brighter stays brighter. Two things need bounding. A body's flux keeps
// growing right up to the handover, so just before its mesh appears the dot can
// sit a thousand times above the dim disc that replaces it — a flare as you
// approach. And one gain has to serve both a planet (flux ~1e-6) and a nebula
// (~0.2), which is six decades; without a ceiling the large end is pure white.
static constexpr double kImpostorPeakMax = 60.0;
// Overall level. Exact flux from a body a hundredth of a pixel across is ~1e-7,
// far under anything one fixed exposure can show, so the stand-in is lifted
// into a band the post chain can work with. It is deliberately high enough that
// a typical planet lands ABOVE 1.0 and therefore blooms and spikes: that halo
// and cross is what makes a point source read as an object rather than a dot,
// and it carries the object's colour outward even where the core saturates.
static constexpr double kImpostorGain = 100.0;
// Normalisation that makes the sprite's integral equal the light the resolved
// mesh would have delivered. The profile is exp(-k·r²) discarded outside r = 1,
// whose integral in sprite-radius units is π(1-e^-k)/k, so the factor that
// restores the mesh's flux is π / that = k/(1-e^-k). Change the profile in
// impostorFrag.glsl and this number must change with it.
static constexpr double kImpostorFluxNorm = 3.157248;   // k = 3
// Apparent radius (px at spriteRefHeight) at and below which a dot sits fully on
// the STAR brightness scale. Between here and the mesh handover (kImpostorFadeHi)
// it ramps, in log size, back to its planet-scale brightness, so a planet that
// resolves into a disc does not pop. Mars from Earth is ~0.1 px: fully star-like.
static constexpr double kImpostorStarLikePx = 0.25;
// Magnitude (cloudVert vMag, 0..1) of the star particle a far star object is
// never dimmer than. 0.512 = hash 0.8, brighter than ~80% of particles: clearly
// visible, not a standout. Median is 0.125.
static constexpr double kImpostorStarMag = 0.512;
// The one number here that is not derived from a shader: a black hole emits
// nothing, so this is a findability marker, not a brightness. Zero it to make
// distant black holes honestly invisible.
// It is ZERO: at 3.0 Sagittarius A* seen from Sol peaked ~25x a bright star
// particle. That went unnoticed only while galactic-centre dust behind the dot
// multiplied it down; once the dot's core wrote depth, the hole shone.
static constexpr float  kImpostorHoleGlow = 0.0f;
// Fitted, not derived: a ray-marched volume has no analytic disc-mean radiance.
static constexpr float  kImpostorNebula   = 0.35f;

// ─────────────────────────────────────────────────────────────────────────────
// Far object impostors: the stand-in for a solid that has shrunk below a pixel
// ─────────────────────────────────────────────────────────────────────────────
// A sphere under one pixel across IS a point source, and the rasterizer cannot
// draw one. There is no MSAA here, so a sub-pixel triangle produces a fragment
// only when a pixel centre happens to fall inside it: Saturn seen from Earth in
// projects/milky_way.json is 0.027 px across and flickers in and out rather
// than reading as a faint dot. Tessellation LOD cannot fix that — there is
// nothing left to tessellate. The stand-in has to be a point sprite.
//
// This is NOT the rejected `uSampleWeight` (CLAUDE.md, "ONE rendering model").
// That tried to make 8 sampled stars impersonate 50 000, which is a different
// look rather than a coarser one. One sphere collapsing to one point AT the
// resolution limit is the same object, and the handover is a fade, so nothing
// pops.
//
// Two rules the numbers below exist to keep:
//   * Brightness is the mean radiance the object's OWN surface shader would
//     have produced across its disc. That is what makes the impostor continuous
//     with the mesh instead of a second look to keep in sync — and it keeps the
//     value per-object, never a scene global (CLAUDE.md, "Never derive a
//     per-scene render parameter from ONE object").
//   * Below the pixel floor the sprite cannot shrink any further, so light has
//     to be removed explicitly or the deep field never dims. That is the same
//     problem FarFieldDim solves for clouds, so it uses the same law and the
//     same `farFalloff` dial: a galaxy and a star seen from the same distance
//     dim by the same rule.

// Blackbody → linear RGB. Mirrors blackbody() in brightStartFragShader.glsl
// exactly; if that changes, this must change with it or a star's impostor stops
// matching its own mesh at the handover.
static vec3 ImpostorBlackbody(float tempK) {
  const float t = std::clamp(tempK, 1000.0f, 40000.0f);
  auto sat = [](float v) { return std::clamp(v, 0.0f, 1.0f); };
  if (t <= 6600.0f) {
    return vec3{ 1.0f,
                 sat(0.39008158f * std::log(t / 100.0f) - 0.63184144f),
                 (t <= 1900.0f) ? 0.0f
                                : sat(0.54320679f * std::log(t / 100.0f - 10.0f) - 1.19625409f) };
  }
  return vec3{ sat((329.698727f * std::pow(t / 100.0f - 60.0f, -0.13320476f)) / 255.0f),
               sat((288.122170f * std::pow(t / 100.0f - 60.0f, -0.07551485f)) / 255.0f),
               1.0f };
}

// Disc-integrated brightness of a Lambert sphere at phase angle a, relative to
// fully lit. Φ(a) = [sin a + (π - a) cos a] / π — 1 head-on, 1/π at half phase,
// 0 at new. This is what gives a crescent Venus and a correctly dimmer Saturn
// for free, from geometry the surface shader already implies.
static float ImpostorLambertPhase(float cosAlpha) {
  const float ca = std::clamp(cosAlpha, -1.0f, 1.0f);
  const float a  = std::acos(ca);
  return (float)((std::sin(a) + (M_PI - a) * ca) / M_PI);
}

// The real stars inside this cloud, as points for its own core pass: the same
// sprite, distance rule, dust and lens as the cloud's stars. Each is a star of
// magnitude kImpostorStarMag whose size the shader sets from its luminosity
// and distance. The fade is
// the dot's: full below kImpostorFadeLo pixels of true size, gone at
// kImpostorFadeHi, where the sphere has taken over.
void Renderer::BuildHostedStars(RenderedObject& cloud)
{
  cloud.hostedStars.clear();
  if (!realisticRasterView || fbHeight <= 0) return;
  const auto it = hostedStars.find(&cloud);
  if (it == hostedStars.end()) return;
  const double tanV = std::tan((double)zoom * M_PI / 180.0 * 0.5);
  if (!(tanV > 1e-9)) return;
  const double hScale = (spriteRefHeight > 0.0f) ? (double)fbHeight / (double)spriteRefHeight : 1.0;
  const double fadeLo = kImpostorFadeLo * hScale, fadeHi = kImpostorFadeHi * hScale;
  for (const HostedStar& hs : it->second) {
    const dvec3 r = CameraRelative(hs.origin, hs.offset);
    const double depth = -(camMatrix[6]*r.x + camMatrix[7]*r.y + camMatrix[8]*r.z);
    double fade = 1.0;
    if (depth > (double)hs.radius) {
      const double screenPx = (double)hs.radius / (tanV * depth) * 0.5 * (double)fbHeight;
      if (screenPx >= fadeHi) continue;
      if (screenPx > fadeLo) {
        const double u = (screenPx - fadeLo) / (fadeHi - fadeLo);
        fade = 1.0 - u * u * (3.0 - 2.0 * u);
      }
    } else if (depth > -(double)hs.radius) continue;      // the camera is at or inside it
    const double tK    = std::clamp((double)(hs.temperature > 0.0f ? hs.temperature : 5778.0f), 1000.0, 40000.0) / 5772.0;
    // Root of its VISIBLE luminosity in Suns. Radius and temperature give all
    // its light; a very hot or very cool star puts most of that outside what
    // an eye or a camera sees, so the bolometric correction (Torres 2010)
    // takes that share off. Without it every blue giant outshone Sirius.
    auto bolCorr = [](double T) {
      const double x = std::log10(std::clamp(T, 2800.0, 40000.0));
      if (x < 3.70) return -0.190537291496456e5 + 0.155144866764412e5*x - 0.421278819301717e4*x*x + 0.381476328422343e3*x*x*x;
      if (x < 3.90) return -0.370510203809015e5 + 0.385672629965804e5*x - 0.150651486316025e5*x*x + 0.261724637119416e4*x*x*x
                           - 0.170623810323864e3*x*x*x*x;
      return -0.118115450538963e6 + 0.137145973583929e6*x - 0.636233812100225e5*x*x + 0.147412923562646e5*x*x*x
             - 0.170587278406872e4*x*x*x*x + 0.788731721804990e2*x*x*x*x*x;
    };
    const double vis   = std::pow(10.0, 0.2 * (bolCorr(tK * 5772.0) - bolCorr(5772.0)));
    const double sqrtL = std::max((double)hs.radius / (double)activeSizeExag() / 0.00465047 * tK * tK * vis, 1e-6);
    const float rec[10] = { (float)r.x, (float)r.y, (float)r.z,
                            (float)(hs.origin.x - cloud.coordinates.x + hs.offset.x),
                            (float)(hs.origin.y - cloud.coordinates.y + hs.offset.y),
                            (float)(hs.origin.z - cloud.coordinates.z + hs.offset.z),
                            hs.temperature > 0.0f ? hs.temperature : 5778.0f, (float)kImpostorStarMag, (float)fade,
                            (float)std::clamp(sqrtL, 1e-3, 1e5) };
    cloud.hostedStars.insert(cloud.hostedStars.end(), rec, rec + 10);
  }
}

bool Renderer::DrawObjectImpostor(const RenderedObject& ro, float temperature,
                                  float objectType, vec3 color)
{
  if (impostorStrength <= 0.0f || impostorInitFailed) return false;
  if (ro.meshType != MeshType::sphere) return false;
  const double radius = (double)ro.sphereRadius();  // already includes size exaggeration
  if (!(radius > 0.0) || fbHeight <= 0) return false;

  // ── Where it is, and how big ──
  // Camera-relative in DOUBLE (CLAUDE.md, "Large-world coordinates"): at 1e15 AU
  // a float view-space position resolves to ~1e8 AU, so the whole projection is
  // done here and the shader is handed a finished NDC coordinate.
  const double rx = (ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0] + ro.localOffset.x;
  const double ry = (ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1] + ro.localOffset.y;
  const double rz = (ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2] + ro.localOffset.z;
  const double vx = camMatrix[0]*rx + camMatrix[1]*ry + camMatrix[2]*rz;
  const double vy = camMatrix[3]*rx + camMatrix[4]*ry + camMatrix[5]*rz;
  const double vz = camMatrix[6]*rx + camMatrix[7]*ry + camMatrix[8]*rz;
  const double depth = -vz;                          // camera looks down -Z
  if (!(depth > radius)) return false;               // behind us, or we are inside it

  const double tanV = std::tan((double)zoom * M_PI / 180.0 * 0.5);
  if (!(tanV > 1e-9)) return false;
  const double aspect  = (double)fbWidth / (double)fbHeight;
  const double screenPx = radius / (tanV * depth) * 0.5 * (double)fbHeight;

  // Sizes are a FRACTION OF RENDER HEIGHT, not absolute pixels (CLAUDE.md,
  // "Sprite sizes are a FRACTION OF RENDER HEIGHT"). Scaling the dot floor AND
  // the handover band by the same factor is what keeps the look identical at
  // 720p and 4K: the object crosses over at the same apparent size and the dot
  // covers the same share of the frame. spriteRefHeight 0 = off = absolute px,
  // matching every other sprite here.
  const double hScale = (spriteRefHeight > 0.0f)
                          ? (double)fbHeight / (double)spriteRefHeight : 1.0;
  const double dotR  = kImpostorDotPx  * hScale;     // sprite radius floor
  const double fadeLo = kImpostorFadeLo * hScale;
  const double fadeHi = kImpostorFadeHi * hScale;

  // Hand back to the mesh once it resolves. Above fadeHi this returns before
  // touching any GL state, so an object big enough to see normally renders
  // exactly as it did before this existed.
  if (screenPx >= fadeHi) return false;
  // Below the fade band the dot IS the object. The mesh must not be drawn on
  // top: it is opaque, and a sub-pixel sphere only produces a fragment on the
  // frames a pixel centre lands inside it — where it painted plain surface
  // colour over the dot's core and killed its spike. That was the "spike, no
  // spike, spike" as a planet or star moved across the screen.
  const bool carries = screenPx <= fadeLo;
  double fade = 1.0;
  if (screenPx > fadeLo) {
    const double u = (screenPx - fadeLo) / (fadeHi - fadeLo);
    fade = 1.0 - u * u * (3.0 - 2.0 * u);            // smoothstep out
  }

  const int type = (int)(objectType + 0.5f);
  // A star inside a cloud with a Depth is drawn by that cloud's own star pass
  // (BuildHostedStars), with this same fade toward its sphere. No dot: its
  // depth-writing core would punch a hole in the middle of that star.
  if (type == 1 && ro.hostedByCloud && realisticRasterView) return carries;

  // ── What it is worth ──
  // S is the mean radiance across the object's disc, in the units its own
  // surface shader writes.
  vec3 S{0.0f, 0.0f, 0.0f};
  if (type == 1) {                                   // Star — brightStartFragShader
    // Disc mean of (0.4 + 0.6·cosθ) + 0.6·cosθ^8 weighted by projected area
    // (∫2μ·… dμ) = 0.8 + 0.12. The ×6 is that shader's own HDR emissive lift.
    const vec3 bb = ImpostorBlackbody(temperature > 0.0f ? temperature : 5778.0f);
    // Must match brightStartFragShader's level, or a star jumps in brightness
    // as the mesh takes over from the point sprite.
    const float k = 0.92f * (realisticRasterView ? 1.45f : 1.0f);
    S = vec3{bb.x * k, bb.y * k, bb.z * k};
  } else if (type == 3) {                            // Black hole
    // A black hole emits NOTHING — blackHoleFrag writes pure black — so there
    // is no physical radiance to be continuous with. This is a findability
    // marker and the one invented number in this function; kImpostorHoleGlow is
    // named so it is easy to retune or zero.
    S = vec3{0.25f * kImpostorHoleGlow, 0.28f * kImpostorHoleGlow, 0.40f * kImpostorHoleGlow};
  } else if (ro.isNebulaVolume) {                    // Nebula volume
    // Approximate: the marched volume's mean radiance is not analytic, so this
    // is emission x a species colour at mid excitation x the share of the
    // bounding sphere the box actually fills. The one place here that is fitted
    // rather than derived.
    const vec3 pal = (ro.nebPalette == 1) ? vec3{0.503f, 0.736f, 0.561f}
                                          : vec3{0.825f, 0.412f, 0.425f};
    const float fill = std::cbrt(std::max(ro.nebExtent.x * ro.nebExtent.y * ro.nebExtent.z, 1e-6f));
    // On the star-field scale, exactly as the volume it stands in for.
    const float sfGain = realisticRasterView ? StarScaleGain() : 1.0f;
    const float k = ro.nebEmission * std::sqrt(std::max(ro.nebDensity, 0.0f)) * fill * kImpostorNebula * sfGain;
    S = vec3{pal.x * k, pal.y * k, pal.z * k};
  } else {                                           // Planet / free model — defaultFrag
    // Albedo: the texture's average when there is one, because that is what the
    // surface shader actually shades with. Falling back to `color` for a
    // textured planet gives every one of them the same default brown.
    if (ro.hasMeanColor()) color = ro.meanColor;
    // Reflected light, reproducing that shader's own terms: albedo x Σ over the
    // lights of (colour / dist²) x the Lambert phase function, x 2/3 for the
    // disc mean of cosθ on a fully lit sphere. Both the realistic and the nav
    // branch of defaultFrag carry the same 1/dist² and the same N·L, so one
    // expression covers both.
    const int nL = (int)std::min(ro.litPositions.size(), ro.litColors.size());
    // Loop-invariant: the camera is the origin of these camera-relative
    // coordinates, so this is the object's distance from the viewer.
    const double camLen = std::sqrt(rx*rx + ry*ry + rz*rz);
    if (nL == 0) {
      // defaultFrag's own no-lights branch: one unattenuated light. Matching it
      // keeps a starless scene consistent between the mesh and the impostor.
      S = vec3{color.x * (2.0f / 3.0f), color.y * (2.0f / 3.0f), color.z * (2.0f / 3.0f)};
    }
    for (int i = 0; i < nL; ++i) {
      const vec3& lp = ro.litPositions[i];
      const float tx = lp.x - (float)rx, ty = lp.y - (float)ry, tz = lp.z - (float)rz;
      const float d2 = tx*tx + ty*ty + tz*tz;
      if (!(d2 > 1e-12f)) continue;
      const float inv = 1.0f / std::sqrt(d2);
      if (!(camLen > 0.0)) continue;
      const float cosA = (float)((-rx * tx - ry * ty - rz * tz) * inv / camLen);
      const float w = (2.0f / 3.0f) * ImpostorLambertPhase(cosA) / d2;
      S.x += ro.litColors[i].x * w;
      S.y += ro.litColors[i].y * w;
      S.z += ro.litColors[i].z * w;
    }
    if (nL > 0) { S.x *= color.x; S.y *= color.y; S.z *= color.z; }
  }
  if (!(S.x > 0.0f || S.y > 0.0f || S.z > 0.0f)) return false;
  // Off screen: nothing is drawn, so what follows (how bright the dot is) is
  // not worked out. This test used to come after it, for every body in every
  // pass, and most bodies of a universe are not in view.
  const double ndcX = vx / (tanV * aspect * depth);
  const double ndcY = vy / (tanV * depth);
  if (std::fabs(ndcX) > 1.05 || std::fabs(ndcY) > 1.05) return carries;

  // ── The pixel floor, and the light that has to come off because of it ──
  // Above the floor the sprite is the object's true size and carries its exact
  // flux. Below it the sprite cannot shrink, so an uncorrected impostor would
  // hold its brightness for ever and the deep field would never dim — the
  // failure FarFieldDim exists to prevent. Same law, same dial: with
  // ratio = trueRadius / spriteRadius, exact flux is ratio², and farFalloff
  // is the exponent that compresses it (1 = physically exact, 0.08 = the
  // default, barely dims). One fixed exposure spans 1 AU to 1e15 AU, so how
  // hard to compress is a LOOK choice, which is why it is a setting.
  const double spriteR = std::max(screenPx, dotR);
  double amp;
  if (type == 3) {
    // Marker, not flux (see kImpostorMarkerFalloff).
    const double ratio = screenPx / spriteR;
    amp = kImpostorFluxNorm * kImpostorMarkerGain
        * std::min(1.0, std::pow(ratio, 2.0 * kImpostorMarkerFalloff));
  } else if (ro.isNebulaVolume) {
    // A nebula is DIFFUSE, not a point light. The flux law below compresses a
    // body's light so hard that a nebula 8 kly away peaked a thousand times
    // above the stars around it and threw a cross over the whole galaxy. So it
    // follows the rule galaxies do: at the handover size the dot carries the
    // volume's own light (same radiance over the same disc, so nothing jumps
    // when one takes over from the other), and below it dims with the same
    // Distance falloff as everything else too small to resolve.
    const double ratio = screenPx / spriteR;
    const double g = std::clamp((double)farFalloff, 0.05, 1.0);
    amp = kImpostorFluxNorm * std::min(1.0, std::pow(ratio, 2.0 * g));
  } else {
    // Exact flux: radiance x solid angle. screenPx is divided back out to the
    // reference height first, so the number is a property of the OBJECT and not
    // of the render resolution — otherwise peak brightness would scale as
    // height^(2*range) and the same scene would look different at 720p and 4K.
    const double screenPxRef = screenPx / hScale;
    const double Smax = std::max({S.x, S.y, S.z});
    const double flux = Smax * M_PI * screenPxRef * screenPxRef;
    // Compress the LUMINANCE only and scale all three channels by the same
    // factor: compressing per channel would pull them together and wash the
    // colour out of exactly the objects that are meant to be recognisable.
    const double shaped = std::pow(flux, kImpostorRange);
    // Unity below the pixel floor; only above it, where the sprite is the
    // object's true size, does spreading the same light further dim it.
    const double areaCorr = (dotR * dotR) / (spriteR * spriteR);
    const double peak     = kImpostorGain * shaped * areaCorr;
    amp = (peak / (1.0 + peak / kImpostorPeakMax)) / Smax;   // soft knee
  }
  amp *= fade * (double)impostorStrength;
  // ── A POINT sits on the star scale ──
  // The star field and the sky are dimmed by starFieldStops against sunlit
  // planets, because a RESOLVED planet should outshine the galaxy behind it. A
  // planet or star far enough away to be a sub-pixel dot is no longer a lit
  // surface, it is a light source like any star — Mars from Earth is about as
  // bright as the brightest stars. Left on the planet scale, this dot came out
  // ~2000x brighter than a star particle: Sun-sized crosses on Mars, and the
  // exposure pulled down by a dot. The gain fades out by the handover, so at the
  // moment the mesh takes over the dot is exactly as bright as it always was.
  // The black-hole marker is not a light source, and a nebula's dot is already
  // on the star scale (its radiance carries the star-field gain above).
  if (type != 3 && !ro.isNebulaVolume) {
    const double pointGain = (double)StarScaleGain() * std::pow(2.0, (double)pointObjectStops);
    const double lo = kImpostorStarLikePx * hScale, hi = fadeHi;
    double t = (std::log(std::max(screenPx, 1e-12)) - std::log(lo)) / (std::log(hi) - std::log(lo));
    t = std::clamp(t, 0.0, 1.0);
    t = t * t * (3.0 - 2.0 * t);
    amp *= std::exp((1.0 - t) * std::log(std::max(pointGain, 1e-12)));
  }
  // ── A far STAR never goes dimmer than a star particle ──
  // A star particle does not dim with distance: its core is a fixed sprite at a
  // brightness set by its magnitude. The flux above keeps falling as the true
  // size shrinks (d^-0.64), so the Sun dropped below the faintest particle at
  // ~16 ly and was ~300x under it from half across the galaxy. Past the point
  // where the two cross, the dot holds the light of a particle of magnitude
  // kImpostorStarMag, computed with the particle's own terms (cloudVert/
  // cloudFrag core: coreI, starLum, uStarSize, uStarFieldGain), so the Dynamic
  // Range, Star Size and star field sliders move both together. Matched by
  // INTEGRATED flux, not peak, because the two sprites differ in size.
  if (type == 1) {
    const double v      = kImpostorStarMag;
    const double coreI  = 0.30 + 3.5 * v;
    const double lum    = (starLumSpread > 0.0f)
                            ? std::exp((double)starLumSpread * (v - (double)starLumPivot(true))) : 1.0;
    const double diam   = std::max(std::clamp(2.0 + 5.0 * v, 2.0, 9.0) * (double)starSize, 1.0);
    const double pFlux  = coreI * lum * (double)StarScaleGain()
                        * 0.82746 * 0.25 * diam * diam;            // ref px
    const double dotRef = dotR / hScale;
    const double dotInt = M_PI * dotRef * dotRef * (1.0 - std::exp(-3.0)) / 3.0;
    const double Smax   = std::max({S.x, S.y, S.z});
    const double floorAmp = (pFlux / dotInt) / std::max(Smax, 1e-12);
    const double floorNow = floorAmp * fade * (double)impostorStrength;
    amp = std::max(amp, floorNow);
  }
  // The core is deliberately allowed to run past 1.0 and clip. That is what a
  // bright point source does through a real lens, and it is what feeds the
  // bloom and the spikes; the halo they draw carries the colour outward, so the
  // hue survives even where the centre saturates.

  // ── Draw ──
  if (!impostorProgram) {
    GLuint vs = compileShaderFromFile("src/shaders/impostorVert.glsl", GL_VERTEX_SHADER);
    GLuint fs = compileShaderFromFile("src/shaders/impostorFrag.glsl", GL_FRAGMENT_SHADER);
    if (!vs || !fs) {
      std::cerr << "[impostor] shader compile failed\n";
      if (vs) glDeleteShader(vs);
      if (fs) glDeleteShader(fs);
      impostorInitFailed = true;
      return false;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, vs); glAttachShader(p, fs); glLinkProgram(p);
    GLint ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok);
    glDeleteShader(vs); glDeleteShader(fs);
    if (!ok) {
      char b[1024]; glGetProgramInfoLog(p, 1024, nullptr, b);
      std::cerr << "[impostor] link: " << b << "\n";
      glDeleteProgram(p);
      impostorInitFailed = true;
      return false;
    }
    impostorProgram = p;
    impLocNdc       = glGetUniformLocation(p, "uNdc");
    impLocPointPx   = glGetUniformLocation(p, "uPointPx");
    impLocColor     = glGetUniformLocation(p, "uColor");
    impLocDepthOnly = glGetUniformLocation(p, "uDepthOnly");
    glGenVertexArrays(1, &impostorVao);
  }

  // NDC, in double. z is the real perspective depth so a nearer solid still
  // hides the dot, but clamped just inside the far plane: sZFar is only
  // nearestSurface x 1e5, so anything genuinely distant projects past it and
  // would be clipped away. Clouds solve this with GL_DEPTH_CLAMP; doing the
  // clamp arithmetically here is the same fix without the state change.
  // REVERSED-Z (see InitWindow): depth is n/d, near -> 1, far -> 0, clip z in
  // [0, w]. This must match RenderedObject::perspective exactly. The floor is
  // strictly ABOVE zero because the buffer is cleared to 0 and the test is
  // GL_GREATER: a dot sitting exactly at the cleared value would be rejected,
  // so everything past the far plane would silently vanish.
  const double n = (double)RenderedObject::sZNear, f = (double)RenderedObject::sZFar;
  double ndcZ = (n * f) / ((f - n) * depth) - n / (f - n);
  ndcZ = std::clamp(ndcZ, 1e-7, 1.0);

  if (impostorBatchOn) {
    const float rec[7] = { (float)ndcX, (float)ndcY, (float)ndcZ,
                           (float)(2.0 * spriteR * (double)currentPixelScale),
                           (float)(S.x * amp), (float)(S.y * amp), (float)(S.z * amp) };
    impostorBatch.insert(impostorBatch.end(), rec, rec + 7);
    return carries;
  }

  GLboolean depthMask = GL_TRUE;
  glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
  const GLboolean blendWas = glIsEnabled(GL_BLEND);
  const GLboolean psWas    = glIsEnabled(GL_PROGRAM_POINT_SIZE);

  glUseProgram(impostorProgram);
  glBindVertexArray(impostorVao);
  glEnable(GL_PROGRAM_POINT_SIZE);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE);                 // additive: a point source adds light
  glDepthMask(GL_FALSE);
  glUniform3f(impLocNdc, (float)ndcX, (float)ndcY, (float)ndcZ);
  // Every size above is in DISPLAY pixels; under SSAA the buffer is
  // currentPixelScale times taller, so the sprite has to be too, or the dot
  // shrinks below the anti-twinkle limit (at the default 1.5x it drew 2/3 size).
  glUniform1f(impLocPointPx, (float)(2.0 * spriteR * (double)currentPixelScale));
  glUniform3f(impLocColor, (float)(S.x * amp), (float)(S.y * amp), (float)(S.z * amp));
  glUniform1i(impLocDepthOnly, 0);
  glDrawArrays(GL_POINTS, 0, 1);

  // Then the CORE writes depth, colour masked off. Without it the dot left the
  // depth buffer empty, so galaxy dust drawn later — even far BEHIND the
  // planet — passed its GL_GEQUAL test and multiplied the dot down. Panning
  // slid the dot across dust wisps and its spike came and went. Drawn after the
  // colour pass, because that pass would fail GL_GREATER against its own depth.
  glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
  glDepthMask(GL_TRUE);
  glUniform1i(impLocDepthOnly, 1);
  glDrawArrays(GL_POINTS, 0, 1);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

  glDepthMask(depthMask);
  if (!blendWas) glDisable(GL_BLEND);
  if (!psWas) glDisable(GL_PROGRAM_POINT_SIZE);
  glBindVertexArray(0);

  static const bool impostorDebug = std::getenv("IMPOSTOR_DEBUG") != nullptr;   // asked once: this runs for every body in every pass
  if (impostorDebug)
    std::cerr << "[impostor] type " << type
              << "  px(" << (ndcX + 1.0) * 0.5 * fbWidth << "," << (1.0 - ndcY) * 0.5 * fbHeight << ")"
              << "  screenPx " << screenPx << "  sprite " << spriteR
              << "  fade " << fade
              << "  rgb " << (S.x * amp) << "," << (S.y * amp) << "," << (S.z * amp) << "\n";
  return carries;
}

// The far dots of a live pass in two draws. Each dot used to be two draws of
// its own with a dozen state changes round them, and a universe project has
// hundreds in view: that was most of what a pass over the bodies cost.
// Every dot's light is added first and every core's depth written after, so
// where two dots share pixels the far one's light is no longer kept off the
// near one's core when it happened to be drawn second.
void Renderer::BeginImpostorBatch() {
  static const bool on = []{ const char* e = std::getenv("IMPOSTOR_BATCH"); return !e || std::atoi(e) != 0; }();
  impostorBatch.clear();
  impostorBatchOn = on && !impostorBatchFailed && !rayTracerView;
}

void Renderer::FlushImpostorBatch() {
  if (!impostorBatchOn) return;
  impostorBatchOn = false;
  if (impostorBatch.empty()) return;
  if (!impostorBatchProgram) {
    GLuint vs = compileShaderFromFile("src/shaders/impostorBatchVert.glsl", GL_VERTEX_SHADER);
    GLuint fs = compileShaderFromFile("src/shaders/impostorBatchFrag.glsl", GL_FRAGMENT_SHADER);
    GLuint p = 0; GLint ok = 0;
    if (vs && fs) {
      p = glCreateProgram();
      glAttachShader(p, vs); glAttachShader(p, fs); glLinkProgram(p);
      glGetProgramiv(p, GL_LINK_STATUS, &ok);
    }
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    if (!ok) {
      std::cerr << "[impostor] batch shader failed\n";
      if (p) glDeleteProgram(p);
      impostorBatchFailed = true;      // the dots of this pass are lost; the next draws them one by one
      impostorBatch.clear();
      return;
    }
    impostorBatchProgram = p;
    impBatchLocDepthOnly = glGetUniformLocation(p, "uDepthOnly");
    glGenVertexArrays(1, &impostorBatchVao);
    glGenBuffers(1, &impostorBatchVbo);
    glBindVertexArray(impostorBatchVao);
    glBindBuffer(GL_ARRAY_BUFFER, impostorBatchVbo);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (void*)(3 * sizeof(float)));
    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (void*)(4 * sizeof(float)));
    glBindVertexArray(0);
  }
  const GLsizei n = (GLsizei)(impostorBatch.size() / 7);
  GLboolean depthMask = GL_TRUE;
  glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
  const GLboolean blendWas = glIsEnabled(GL_BLEND);
  const GLboolean psWas    = glIsEnabled(GL_PROGRAM_POINT_SIZE);

  glUseProgram(impostorBatchProgram);
  glBindVertexArray(impostorBatchVao);
  glBindBuffer(GL_ARRAY_BUFFER, impostorBatchVbo);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(impostorBatch.size() * sizeof(float)), impostorBatch.data(), GL_STREAM_DRAW);
  glEnable(GL_PROGRAM_POINT_SIZE);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE);
  glDepthMask(GL_FALSE);
  glUniform1i(impBatchLocDepthOnly, 0);
  glDrawArrays(GL_POINTS, 0, n);
  glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
  glDepthMask(GL_TRUE);
  glUniform1i(impBatchLocDepthOnly, 1);
  glDrawArrays(GL_POINTS, 0, n);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

  glDepthMask(depthMask);
  if (!blendWas) glDisable(GL_BLEND);
  if (!psWas) glDisable(GL_PROGRAM_POINT_SIZE);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glBindVertexArray(0);
  impostorBatch.clear();
}

void Renderer::ResetAutoExposureTransition() {
  aeLiveSmooth.valid = false;
  aeRecSmooth.valid  = false;
}

// The exposure ceiling is what a frame of STARS needs (2^-starFieldStops, about
// 115x). Sunlight falls as 1/d^2, so that ceiling also happens to be enough for
// a planet out to about Saturn, and past it a body simply stays dark: Pluto
// gets a tenth of the exposure it needs, Eris an eightieth. So a lit body that
// is big enough in the frame to be something you are looking AT raises the
// ceiling by what its sunlight is short of 10 AU's. The meter still decides the
// exposure; this only lets it go further. Faded in by size so a body growing
// in the frame does not snap it.
void Renderer::NoteLitBodyForExposure(const RenderedObject& ro) {
  const double radius = (double)ro.sphereRadius();
  const double rx = (ro.coordinates.x - gCamAnchor[0]) + cameraTranslate[0] + ro.localOffset.x;
  const double ry = (ro.coordinates.y - gCamAnchor[1]) + cameraTranslate[1] + ro.localOffset.y;
  const double rz = (ro.coordinates.z - gCamAnchor[2]) + cameraTranslate[2] + ro.localOffset.z;
  const double vx = camMatrix[0]*rx + camMatrix[1]*ry + camMatrix[2]*rz;
  const double vy = camMatrix[3]*rx + camMatrix[4]*ry + camMatrix[5]*rz;
  const double depth = -(camMatrix[6]*rx + camMatrix[7]*ry + camMatrix[8]*rz);
  const double tanV = std::tan((double)zoom * M_PI / 180.0 * 0.5);
  if (!(depth > radius) || !(tanV > 1e-9) || fbHeight <= 0) return;
  const double share  = radius / (tanV * depth) * 0.5;            // radius as a share of frame height
  const double aspect = (double)fbWidth / (double)fbHeight;
  if (std::abs(vy) > (tanV + 2.0 * share * tanV) * depth) return;  // off the top or bottom
  if (std::abs(vx) > (tanV * aspect + 2.0 * share * tanV) * depth) return;
  double light = 0.0;
  const int nL = (int)std::min(ro.litPositions.size(), ro.litColors.size());
  for (int i = 0; i < nL; ++i) {
    const double tx = ro.litPositions[i].x - rx, ty = ro.litPositions[i].y - ry, tz = ro.litPositions[i].z - rz;
    const double d2 = tx*tx + ty*ty + tz*tz;
    if (!(d2 > 1e-12)) continue;
    const vec3& c = ro.litColors[i];
    light += (double)std::max(c.x, std::max(c.y, c.z)) / d2;
  }
  if (!(light > 0.0)) return;
  const double need = std::clamp(0.01 / light, 1.0, 128.0);       // 0.01 = sunlight at 10 AU
  double w = std::clamp((share - 0.008) / (0.03 - 0.008), 0.0, 1.0);
  w = w * w * (3.0 - 2.0 * w);
  aeBodyLift = std::max(aeBodyLift, (float)std::exp(std::log(need) * w));
}

void Renderer::DrawPhysicsObject(RenderedObject& ro, float mass, float temperature, float objectType,
                                  vec3 velocity, vec3 color) {
  if (ro.inert) return;            // an unassigned universe-content slot
  if ((ro.landedHide || LandHides(ro)) && !rayTracerView) return;   // the ground is drawn instead (landingMode.cpp)
  ro.cloudShow = 1.0f - LandSkyShare(ro);
  // Far stand-in FIRST, and before the nebula early-out: a nebula that has
  // shrunk below a pixel needs one too, and DrawNebula runs in its own reduced
  // -resolution pass which a sub-pixel volume would never survive.
  const bool dotOnly = !rayTracerView && DrawObjectImpostor(ro, temperature, objectType, color);
  if (ro.collisionPart >= 0 && !dotOnly && DrawCollision(ro)) {
    if (!rayTracerView) NoteLitBodyForExposure(ro);
    return;
  }
  if (ro.isNebulaVolume) return;   // drawn by DrawNebula after the clouds; never an RT solid
  if (!rayTracerView) {
    if (dotOnly) {
      AddRimOccluder(ro);
    } else if (ro.meshType == MeshType::sphere && !ro.lensSkipMesh) {
      // A sphere wholly outside the view puts nothing on screen, and its mesh
      // still went through the vertex stage: a universe project holds a
      // hundred such bodies a pass (unlit planets and black holes have no far
      // dot, so their mesh is drawn at any size and in any direction).
      static const bool meshCull = []{ const char* e = std::getenv("MESH_CULL"); return !e || std::atoi(e) != 0; }();
      // The same for one a twentieth of a pixel in radius: it covers a pixel
      // centre on fewer than one frame in a hundred.
      const double meshR = (double)ro.sphereRadius() * (double)std::max(ro.lensMeshScale, 1.0f);
      // One never drawn yet is drawn all the same, for what a first draw
      // sets up, but only a few of those a frame (one while the camera
      // moves): a solar system that has only ever been dots, turned out of
      // view, was some hundred such draws in two frames (5 ms each) for
      // nothing on screen.
      static unsigned long long firstFrame = 0; static int firstDraws = 0;
      if (firstFrame != aeFrameCounter) { firstFrame = aeFrameCounter; firstDraws = 0; }
      const bool outOfView = meshCull && (BodyOutOfView(ro, 4.0 * meshR, 0.0f) || BodyOutOfView(ro, 2.0 * meshR, 0.05f));
      const bool unseen = outOfView && (ro.drawnOnce() || firstDraws >= (camMoving ? 1 : 3));
      if (!unseen) {
        if (outOfView) ++firstDraws;
        ro.uploadPlanetColor(color);
        ro.realisticShading = realisticRasterView;
        ro.renderMesh(cameraTranslate, camMatrix, zoom, fbWidth, fbHeight);
      }
      AddRimOccluder(ro, objectType != 1.0f && objectType != 3.0f, objectType == 3.0f);
      if (objectType != 1.0f && objectType != 3.0f) NoteLitBodyForExposure(ro);   // RT type codes: not a star, not a black hole
    }
  }
  if (rayTracerView) {
    if (ro.meshType == MeshType::sphere) {
      ro.renderMeshRaytraced(cameraTranslate, rayTracedObjects, mass, temperature, objectType, color,
                             &rtTriangles, &rtNodes);
      AppendRtRings(ro, cameraTranslate, rtRings, (int)rayTracedObjects.size() - 1);
      if (dopplerMode) {
        ro.renderMeshRaytracedDoppler(cameraTranslate, rtDopplerObjects, velocity, mass, temperature, objectType, color,
                                      &rtTriangles, &rtNodes);
        // Owner index is per-list: clouds push different counts into each, so
        // the two object lists can diverge and each needs its own ring list.
        AppendRtRings(ro, cameraTranslate, rtDopplerRings, (int)rtDopplerObjects.size() - 1);
      }
    }
  }
}

void Renderer::UploadStarLights(std::vector<RenderedObject*>& planetShaders,
                                 const std::vector<vec3>& positions,
                                 const std::vector<vec3>& colors)
{
  for (auto* ro : planetShaders) {
    ro->uploadStarLighting(positions, colors);
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// UpdateInputs  (keyboard — all shortcuts kept)
// ─────────────────────────────────────────────────────────────────────────────
bool Renderer::UpdateInputs() {
  // ── Floating camera origin: rebase ──
  // cameraTranslate holds only the SMALL local part of the camera position;
  // gCamAnchor holds the large part (true camera pos = anchor - translate).
  // Fold the local part into the anchor when it grows, so camera motion keeps
  // full double precision anywhere — a single absolute double at 2.6e15 AU
  // quantises movement to 0.5 AU steps (visible jitter, blocky gizmos).
  // Rebasing changes no observable state: every consumer recomputes
  // (pos - anchor) + translate per frame.
  {
    // Harness gate: CAM_ANCHOR=0 freezes the anchor at 0 (the old single
    // absolute double), so the precision A/B can be measured headlessly.
    static const char* envAnchor = std::getenv("CAM_ANCHOR");
    static const bool anchorOff = envAnchor && std::atoi(envAnchor) == 0;
    double m = std::max({std::fabs(cameraTranslate[0]), std::fabs(cameraTranslate[1]),
                         std::fabs(cameraTranslate[2])});
    if (!anchorOff && m > 1.0e6) {
      for (int i = 0; i < 3; ++i) {
        gCamAnchor[i] -= cameraTranslate[i];
        cameraTranslate[i] = 0.0;
      }
    }
  }

  // If ImGui wants the keyboard, skip game keys
  ImGuiIO& io = ImGui::GetIO();

  // Esc = open quit dialog (edge-triggered so it doesn't re-fire).
  // Suppressed while the text editor owns the keyboard — there ESC is a vim
  // mode switch, not a request to quit.
  // While the Explore search is open, Esc closes it instead. Decided at the
  // PRESS, so the release that follows closing it cannot open the quit dialog.
  if (glfwGetKey(window, GLFW_KEY_ESCAPE) == GLFW_PRESS) {
    // A text field has already let go of the keyboard by now; WantTextInput still
    // says that it had it. In the editor Esc in any field only leaves that field.
    if (!escKeyPressed)
      escStartedInSearch = exploreSearchOpen || sceneSearchActive ||
                           (!launchMenu && !exploring() && !textEditorCaptured && (io.WantTextInput || sceneQuery[0] != '\0'));
    escKeyPressed = true;
  } else {
    if (escKeyPressed) {
      if (escStartedInSearch)       { CloseExploreSearch(); sceneQuery[0] = '\0'; sceneSearchActive = sceneSearchFocus = false; sceneShutNow = true; }
      else if (menuSaveAs && (launchMenu || exploreMenuOpen)) menuSaveAs = false;   // Esc backs out of the name field
      else if (launchMenu) {
        if (showSettingsPanel && !showQuitDialog) showSettingsPanel = false;   // Esc closes Settings first
        else                                      showQuitDialog = !showQuitDialog;
      }
      else if (exploring()) {
        if (showQuitDialog)       showQuitDialog = false;
        else if (exploreMenuOpen) CloseExploreMenu();
        else if (aimPinned)       aimPinned = aimActive = false;      // Esc lets the search's pick go first
        else                      exploreMenuOpen = true;
      }
      else if (!textEditorCaptured) showQuitDialog = true;
    }
    escKeyPressed = false;
    escStartedInSearch = false;
  }

  // Intercept GLFW window-close button → show quit dialog instead of closing
  if (glfwWindowShouldClose(window)) {
    glfwSetWindowShouldClose(window, 0); // cancel the close
    showQuitDialog = true;
  }

  SyncFlightCapture();

  // The menu (opening screen or pause) owns the keyboard: its arrow keys pick a
  // row, and must not also turn or move the camera behind it.
  // With a menu, the search or a text field up, the keys below are not read
  // at all: a key or button still down when it closes must not act here.
  if (!exploreFlying() || io.WantTextInput || textEditorCaptured) {
    goKeyArmed = goKeyPressed = goKeyShift = false;
    travelClickArmed = backClickArmed = travelClickPressed = backClickPressed = false;
  }
  if (!io.WantTextInput && !textEditorCaptured && !LaunchBusy() && !(exploring() && exploreMenuOpen)) {
    // ── Distance-adaptive move speed ──
    // step = factor · d^exponent (normalised so that factor 1.0 at d = 3
    // matches the old fixed speed). d = selected-object distance, or the
    // nearest object's surface when nothing is selected. Slow near planets,
    // fast in open space.
    // kSpeedGain: UI shows 1.0x but the effective multiplier is UI · 1.2.
    constexpr float kSpeedGain = 1.2f;
    float userFactor = cameraSpeedFactor * kSpeedGain;

    // Gentle zoom scaling for movement: sqrt curve so deep zoom damps flying
    // without making travel unbearably slow (45° → 1x, 5° → 0.33x, 0.5° → 0.1x)
    float zoomScale = std::clamp(std::sqrt(zoom / 45.0f), 0.1f, 1.3f);

    float moveStep = cameraSpeed * userFactor * zoomScale;
    if (focusDistance > 0.0f) {
      constexpr float kExponent = 1.0f;
      // Caps scale with the focus distance: approaching a true-scale planet
      // needs micro-steps, crossing 26,000 ly needs comically large ones.
      float lo = 1e-10f;   // was 1e-7 (15 km a frame): faster than a small moon is wide
      // The cap used to ignore the speed slider, so "10x" did nothing once the
      // clamp bit — which is why max speed still felt frozen in a scene 1e10 AU
      // across. Let the user's factor raise the ceiling too.
      float hi = std::max(0.3f, focusDistance * 0.05f * std::max(userFactor, 1.0f));
      moveStep = std::clamp(
        cameraSpeed * userFactor * zoomScale * std::pow(focusDistance / 3.0f, kExponent),
        lo, hi);
    }

    // Low over a world you can land on, the speed goes by the height above its
    // ground, down to a walk: the same rule the ground view flies by, so the
    // two hand over with no change of pace.
    const bool lowOver = landFreeHeightM >= 0.0 && !landed;
    if (lowOver) {
      const double mToAU = (double)activeSizeExag() / (units::kKmPerAU * 1000.0);
      moveStep = std::min(moveStep, (float)(LandFlySpeed(landFreeHeightM) * mToAU / 60.0));
    }
    // Ctrl = fast, by as much as in the air of the ground view.
    const bool fastKey = glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS;
    const float plainStep = moveStep;
    if (fastKey) moveStep *= kFlyBoost;
    if (lowOver) moveStep *= landFreeSlow;

    // ── Zoom-adaptive pan speed ──
    // Rotation scales with FOV: zoomed in = slower panning, so one keypress
    // never throws the target out of a narrow view.
    // Scale straight down to the deep-zoom floor: at a 0.002° FOV the old
    // 0.0005 rad floor was ~15× the whole view per step, so panning was
    // uncontrollable. Now it stays proportional to the FOV at any magnification.
    float rotStep = std::clamp(cameraRotationSpeed * (zoom / 45.0f),
                               cameraRotationSpeed * (0.00001f / 45.0f),
                               cameraRotationSpeed * 2.0f);

    // ── Real time, not frames ──
    // Every step below was "per frame", so a laggy frame rate meant a slow
    // camera. frameScale is how many 60 fps frames this frame is worth: 1 at
    // 60 fps (the feel everything was tuned at), 2 at 30 fps. One frame never
    // counts for more than 0.1 s, so a hitch cannot throw you across the scene.
    const float frameScale = std::clamp(io.DeltaTime, 0.0f, 0.1f) * 60.0f;
    moveStep *= frameScale;
    // A boosted step in one long frame must not pass through what is ahead.
    if (fastKey && focusDistance > 0.0f) moveStep = std::min(moveStep, std::max(plainStep * frameScale, focusDistance * 0.35f));
    rotStep  *= frameScale;
    const float rollStep = cameraRotationSpeed * frameScale;

    // Steering ends a trip where you are.
    if (exploreTripActive()) {
      for (int k : {GLFW_KEY_W, GLFW_KEY_A, GLFW_KEY_S, GLFW_KEY_D, GLFW_KEY_SPACE})
        if (glfwGetKey(window, k) == GLFW_PRESS) { if (landDescentActive) std::cerr << "[land] descent dropped: steering key " << k << "\n"; exploreTravelActive = travelBackActive = landDescentActive = false; break; }
    }

    // Remember when you last moved under your own power: it dismisses the
    // arrival description (looking around does not).
    if (exploring())
      for (int k : {GLFW_KEY_W, GLFW_KEY_A, GLFW_KEY_S, GLFW_KEY_D, GLFW_KEY_SPACE, GLFW_KEY_LEFT_SHIFT})
        if (glfwGetKey(window, k) == GLFW_PRESS) { exploreLastMoveAt = ImGui::GetTime(); break; }

    // Standing on a planet, the walker owns the camera (Renderer::StepLanding).
    if (!landed) {
    // WASD = position movement (yaw-aware, horizontal plane)
    if (glfwGetKey(window, GLFW_KEY_W)          == GLFW_PRESS) move(vec3{0,  0,  moveStep});
    if (glfwGetKey(window, GLFW_KEY_S)          == GLFW_PRESS) move(vec3{0,  0, -moveStep});
    if (glfwGetKey(window, GLFW_KEY_A)          == GLFW_PRESS) move(vec3{ moveStep, 0, 0});
    if (glfwGetKey(window, GLFW_KEY_D)          == GLFW_PRESS) move(vec3{-moveStep, 0, 0});
    // Space = down, Shift = up
    if (glfwGetKey(window, GLFW_KEY_SPACE)      == GLFW_PRESS) move(vec3{0, -moveStep, 0});
    if (glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS && !(io.KeyCtrl && !exploring())) move(vec3{0,  moveStep, 0});   // Ctrl+Shift+Z is redo

    // Arrow keys + roll = camera-local rotation via matrix.
    // Yaw/pitch scale with zoom (panning a narrow view needs finesse);
    // roll spins around the view axis, so it always runs at full speed.
    float dyaw = 0, dpitch = 0, droll = 0;
    if (!exploring()) {      // in exploration the mouse looks around; left and right set the pace of time there
    if (glfwGetKey(window, GLFW_KEY_LEFT)   == GLFW_PRESS) dyaw   -= rotStep;
    if (glfwGetKey(window, GLFW_KEY_RIGHT)  == GLFW_PRESS) dyaw   += rotStep;
    if (glfwGetKey(window, GLFW_KEY_UP)     == GLFW_PRESS) dpitch -= rotStep;
    if (glfwGetKey(window, GLFW_KEY_DOWN)   == GLFW_PRESS) dpitch += rotStep;
    }
    if (glfwGetKey(window, GLFW_KEY_COMMA)  == GLFW_PRESS) droll  -= rollStep;
    if (glfwGetKey(window, GLFW_KEY_PERIOD) == GLFW_PRESS) droll  += rollStep;
    // A two-finger twist on the trackpad rolls by the angle the fingers turned.
    droll += gesture::TakeRotation();
    // A pinch zooms as the scroll does, through the same easing: spreading
    // the fingers to twice as far apart is worth four scroll notches in.
    if (const float pz = gesture::TakeZoom(); pz != 0.0f && !io.WantCaptureMouse) zoomScrollAccum += (double)pz * 4.0;
    if (dyaw != 0 || dpitch != 0 || droll != 0)
      rotateCamera(dyaw, dpitch, droll);

    // ── Right-mouse drag = look around (same as the arrow keys) ──
    // Drag left -> look left (== Left arrow); drag up -> look up (== Up arrow).
    // The first person convention: the mouse moves the view, not the world.
    // Only begins when the press starts over the viewport (not a panel).
    if (landed) {
      rightLookActive = false;                  // the walker reads the mouse (StepLanding)
    } else if (flightCaptured) {
      rightLookActive = false;
      double x, y;
      glfwGetCursorPos(window, &x, &y);
      const double dx = x - flightLastX, dy = y - flightLastY;
      flightLastX = x; flightLastY = y;
      if ((dx != 0.0 || dy != 0.0) && !exploreTripActive()) {   // a trip steers itself
        float sens = 0.0035f * std::clamp(zoom / 45.0f, 0.00001f / 45.0f, 1.5f);
        rotateCamera((float)dx * sens, (float)dy * sens, 0.0f);
        aimLookX += dx * sens; aimLookY += dy * sens;
      }
    } else {
      // The scene sits inside the "Viewport" ImGui window in editor mode, so
      // WantCaptureMouse is true over it — use the viewport-hover flag instead.
      bool sceneHovered = editorViewport ? viewportHovered : !io.WantCaptureMouse;
      // Read the button + motion from RAW GLFW, not ImGui: while the cursor is
      // disabled its virtual position leaves the window, which makes ImGui drop
      // the button state (ending the drag) — raw state is unaffected.
      bool rmb = ImGui::IsMouseDown(ImGuiMouseButton_Right);
      if (rmb && !rightLookActive && sceneHovered) rightLookActive = true;
      if (!rmb) rightLookActive = false;
      if (rightLookActive && rmb) {
        ImVec2 d = ImGui::GetIO().MouseDelta;
        if (d.x != 0.0f || d.y != 0.0f) {
          // Proportional to FOV all the way down (floor = minFov/45), so
          // mouse-look stays fine and controllable however deep the zoom is.
          float sens = 0.0035f * std::clamp(zoom / 45.0f, 0.00001f / 45.0f, 1.5f);
          rotateCamera(d.x * sens, d.y * sens, 0.0f);
        }
      }
    }

    // Zoom: scroll (accumulated, eased in for momentum) + the =/- keys, all via
    // applyZoom — narrows FOV, then seamlessly continues as a forward dolly.
    if (std::abs(zoomScrollAccum) > 1e-4) {
      // 30% of what is left per 60 fps frame, as a rate, so the ease takes the
      // same time at any frame rate.
      double eased = zoomScrollAccum * (1.0 - std::pow(0.70, (double)frameScale));
      zoomScrollAccum -= eased;
      if (std::abs(zoomScrollAccum) < 5e-3) { eased += zoomScrollAccum; zoomScrollAccum = 0.0; }
      applyZoom((float)eased);
    }
    if (glfwGetKey(window, GLFW_KEY_EQUAL) == GLFW_PRESS)  applyZoom( 0.25f * frameScale); // + / = : zoom in
    if (glfwGetKey(window, GLFW_KEY_MINUS) == GLFW_PRESS)  applyZoom(-0.25f * frameScale); // -     : zoom out
    // Safety clamp only at the top — applyZoom owns the deep-zoom floor.
    if (zoom < 0.00001f) zoom = 0.00001f;
    if (zoom > 120.0f)   zoom = 120.0f;
    }

    // E = switch between Creative and Exploration (fires on release, both modes).
    if (glfwGetKey(window, GLFW_KEY_E) == GLFW_PRESS)  modeKeyPressed = true;
    else {
      if (modeKeyPressed) { if (exploring()) LeaveExploration(); else EnterExploration(); }
      modeKeyPressed = false;
    }

    // K = search (exploration: the Explore window; editor: the Scene panel's
    // box; fires on release). Not
    // reachable while typing, so Esc is the way out of it.
    if (glfwGetKey(window, GLFW_KEY_K) == GLFW_PRESS)  exploreKeyPressed = true;
    else {
      if (exploreKeyPressed) {
        if (!exploring())            sceneSearchFocus = true;      // the editor: the Scene panel's search box
        else if (!exploreSearchOpen) OpenExploreSearch();
      }
      exploreKeyPressed = false;
    }

    // At a body you can stand on, with nothing further highlighted: the next
    // step of the way is its ground.
    const bool canLandNow = !aimPinned && !landed && !exploreTripActive() &&
                            (landHintObj >= 0 || (landMarkCount > 0 && exploreFocusObj < 0 && exploreFocusCloud < 0));
    // t = travel to the highlighted object, or down to the ground of the one you
    // are at; Shift+t = at once (exploration only, fires on release;
    // StepExploreTravel and HandleLandRequest act on the request).
    if (exploring() && glfwGetKey(window, GLFW_KEY_T) == GLFW_PRESS) {
      travelKeyPressed = true;
      if (glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
          glfwGetKey(window, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS) travelKeyShift = true;
    } else {
      if (travelKeyPressed && exploreFlying()) {
        const int how = travelKeyShift ? 2 : 1;
        if (landDescentActive || landAscentActive) { if (how == 2) landRequest = 2; }      // on the way already: T arrives now
        else if (canLandNow) landRequest = how;
        else                 exploreTravelRequest = how;
      }
      travelKeyPressed = travelKeyShift = false;
    }

    // p = play / pause from the locked body's point of view (exploration; the
    // Creative P below is switched off there). StepExplorePlay acts on it.
    // With Shift it turns time round.
    if (exploring() && glfwGetKey(window, GLFW_KEY_P) == GLFW_PRESS) {
      if (!explorePlayKeyPressed)
        explorePlayKeyShift = glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS || glfwGetKey(window, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS;
      explorePlayKeyPressed = true;
    }
    else {
      if (explorePlayKeyPressed && exploreFlying()) explorePlayRequest = explorePlayKeyShift ? 2 : 1;
      {
        static bool wasR = false, wasU = false, wasD = false;
        const bool typing = ImGui::GetIO().WantTextInput;
        const bool r = glfwGetKey(window, GLFW_KEY_R) == GLFW_PRESS, u = glfwGetKey(window, GLFW_KEY_UP) == GLFW_PRESS,
                   d = glfwGetKey(window, GLFW_KEY_DOWN) == GLFW_PRESS;
        if (exploring() && !typing) {
          if (r && !wasR && (ExploreRecording() || exploreFlying())) { if (ExploreRecording()) StopExploreRecording(); else StartExploreRecording(); }
          if (!ExploreRecording() && exploreFlying()) {
            if (u && !wasU) xrecMode = (xrecMode + 1) % 4;
            if (d && !wasD) xrecMode = (xrecMode + 3) % 4;
          }
        }
        wasR = r; wasU = u; wasD = d;
      }
      {
        static bool wasL = false, wasR = false;
        const bool l = glfwGetKey(window, GLFW_KEY_LEFT) == GLFW_PRESS, r = glfwGetKey(window, GLFW_KEY_RIGHT) == GLFW_PRESS;
        if (exploreFlying() && !ImGui::GetIO().WantTextInput) {
          if (l && !wasL) exploreRateRequest = -1;
          if (r && !wasR) exploreRateRequest = 1;
        }
        wasL = l; wasR = r;
      }
      explorePlayKeyPressed = false;
    }

    // The mouse does the same while flying: left click = t (travel to what is
    // highlighted), right click = b (travel back), Shift for the instant
    // versions. Read straight from the window, since the UI ignores the mouse
    // while the cursor is captured. A press only counts if it BEGAN while
    // flying, so the click that closes a menu does not also start a trip.
    {
      const bool flying = exploreFlying() && flightCaptured;
      const bool shift  = glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
                          glfwGetKey(window, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS;
      const bool lmb = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT)  == GLFW_PRESS;
      const bool rmb = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
      // A left click on a body you are at and can stand on lands on it (it
      // is not offered as a trip: you are there), and a right click on the
      // ground leaves: a landing is the last step of the way you came, and
      // going back undoes it first. On the way down a right click gives the
      // landing up.
      // A press counts only after the button or key has been seen RELEASED
      // while flying. "Not held last frame" was not enough: the Enter or the
      // double click that picks a search result is still down when the
      // search closes, and it went on to act here as well (travelled there,
      // then landed).
      if (!flying) { travelClickArmed = backClickArmed = false; travelClickPressed = backClickPressed = false; }
      else { if (!lmb) travelClickArmed = true; if (!rmb) backClickArmed = true; }
      if (lmb) { if (flying && travelClickArmed && !travelClickHeld) { travelClickPressed = true; travelClickShift = shift; } }
      else {
        if (travelClickPressed && flying) { if (canLandNow) landRequest = travelClickShift ? 2 : 1; else exploreTravelRequest = travelClickShift ? 2 : 1; }
        travelClickPressed = false;
      }
      if (rmb) { if (flying && backClickArmed && !backClickHeld) { backClickPressed = true; backClickShift = shift; } }
      else {
        if (backClickPressed && flying) {
          if (aimPinned)                      aimPinned = aimActive = false;      // a right click lets the search's pick go, and does nothing else
          else if (landed && !exploreTripActive()) landRequest = backClickShift ? 2 : 1;
          else if (landDescentActive)         landRequest = 3;
          else                                exploreBackRequest = backClickShift ? 2 : 1;
        }
        backClickPressed = false;
      }
      travelClickHeld = lmb; backClickHeld = rmb;
      // Enter = the fast way of what a left click would do: land at once on
      // a body you are at, else jump to what is highlighted. With a trip
      // under way (a flight, a way down or up) it arrives now. As with the
      // mouse, a press only counts if it began while flying: the Enter that
      // picks a search result must not also act here.
      const bool ent = glfwGetKey(window, GLFW_KEY_ENTER) == GLFW_PRESS || glfwGetKey(window, GLFW_KEY_KP_ENTER) == GLFW_PRESS;
      const bool fly = exploreFlying() && !ImGui::GetIO().WantTextInput;
      if (!fly) goKeyArmed = goKeyPressed = goKeyShift = false;
      else if (!ent) goKeyArmed = true;
      if (ent) { if (fly && goKeyArmed) { goKeyPressed = true; if (shift) goKeyShift = true; } }
      else {
        if (goKeyPressed && fly) {
          // Enter is t and l in one key: fly there, or fly down. Shift is
          // the at-once version, as with T, L and a Shift click.
          if (landDescentActive || landAscentActive)        landRequest = 2;
          else if (exploreTravelActive || travelBackActive) exploreSkipRequest = 1;
          else if (canLandNow)                              landRequest = goKeyShift ? 2 : 1;
          else                                              exploreTravelRequest = goKeyShift ? 2 : 1;
        }
        goKeyPressed = goKeyShift = false;
      }
    }

    // l = turn time round (exploration; the same key as in the editor).
    if (exploring() && glfwGetKey(window, GLFW_KEY_L) == GLFW_PRESS) exploreTurnKeyPressed = true;
    else {
      if (exploreTurnKeyPressed && exploreFlying()) explorePlayRequest = 3;
      exploreTurnKeyPressed = false;
    }

    // i = show the highlighted object's description (exploration).
    if (exploring() && glfwGetKey(window, GLFW_KEY_I) == GLFW_PRESS) infoKeyPressed = true;
    else {
      if (infoKeyPressed && exploreFlying()) exploreInfoRequest = 1;
      infoKeyPressed = false;
    }

    // b = travel back to where the last trip started, Shift+b = jump back.
    if (exploring() && glfwGetKey(window, GLFW_KEY_B) == GLFW_PRESS) {
      backKeyPressed = true;
      if (glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
          glfwGetKey(window, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS) backKeyShift = true;
    } else {
      if (backKeyPressed && exploreFlying()) {         // (as the right click: on the ground, back is up)
        if (landed && !exploreTripActive()) landRequest = backKeyShift ? 2 : 1;
        else if (landDescentActive)         landRequest = 3;
        else                                exploreBackRequest = backKeyShift ? 2 : 1;
      }
      backKeyPressed = backKeyShift = false;
    }

    // M = show / hide everything drawn over the view: the maps, the labels,
    // the key hints, the date, and the landing marker and its lines.
    if (glfwGetKey(window, GLFW_KEY_M) == GLFW_PRESS)  atlasKeyPressed = true;
    else {
      if (atlasKeyPressed && exploring()) {
        atlasVisible = !atlasVisible;
        if (atlasVisible) atlasShownAt = ImGui::GetTime();
      }
      atlasKeyPressed = false;
    }

    // Toggle keys (fire on release). None of them exist in exploration: there
    // is no PiP to flip, no view to toggle, no timeline to record or scrub, and
    // no panel to open. Their edge state is cleared so a key held across the
    // switch cannot fire the moment you return to Creative.
    if (exploring()) {
      flipKeyPressed = rtToggleKeyPressed = viewportKeyPressed = recordKeyPressed = false;
      reverseButtonPressed = pauseButtonPressed = false;
      spawnPanelKeyPressed = scenePanelKeyPressed = false;
      captureKeyPressed = clearCaptureKeyPressed = false;
      recStartKeyPressed = recStopKeyPressed = false;
    } else {
    // F = flip main/PiP views
    if (glfwGetKey(window, GLFW_KEY_F) == GLFW_PRESS)  flipKeyPressed = true;
    else { if (flipKeyPressed) cinematicFullscreen = !cinematicFullscreen; flipKeyPressed = false; }

    // T = toggle the Cinematic View on/off (edge-triggered)
    if (glfwGetKey(window, GLFW_KEY_T) == GLFW_PRESS)  rtToggleKeyPressed = true;
    else { if (rtToggleKeyPressed) cinematicViewEnabled = !cinematicViewEnabled; rtToggleKeyPressed = false; }

    // V = toggle editor viewport mode (edge-triggered)
    if (glfwGetKey(window, GLFW_KEY_V) == GLFW_PRESS)  viewportKeyPressed = true;
    else { if (viewportKeyPressed) editorViewport = !editorViewport; viewportKeyPressed = false; }

    // R = toggle recording (edge-triggered)
    // If both rec markers are set and not currently recording, trigger marker-based recording.
    // Otherwise, toggle recording immediately (legacy behaviour).
    if (glfwGetKey(window, GLFW_KEY_R) == GLFW_PRESS)  recordKeyPressed = true;
    else {
      if (recordKeyPressed) recordToggleRequested = true;  // handled uniformly in main
      recordKeyPressed = false;
    }

    if (glfwGetKey(window, GLFW_KEY_L) == GLFW_PRESS)  reverseButtonPressed = true;
    else { if (reverseButtonPressed) playingForward = !playingForward; reverseButtonPressed = false; }

    if (glfwGetKey(window, GLFW_KEY_P) == GLFW_PRESS)  pauseButtonPressed = true;
    else { if (pauseButtonPressed) paused = !paused; pauseButtonPressed = false; }

    // N = toggle spawn panel
    if (glfwGetKey(window, GLFW_KEY_N) == GLFW_PRESS)  spawnPanelKeyPressed = true;
    else { if (spawnPanelKeyPressed) showSpawnPanel = !showSpawnPanel; spawnPanelKeyPressed = false; }

    // H = toggle scene panel
    if (glfwGetKey(window, GLFW_KEY_H) == GLFW_PRESS)  scenePanelKeyPressed = true;
    else { if (scenePanelKeyPressed) showScenePanel = !showScenePanel; scenePanelKeyPressed = false; }

    // C = capture camera keyframe, Shift+C = clear camera keyframe (edge-triggered)
    if (glfwGetKey(window, GLFW_KEY_C) == GLFW_PRESS) {
      captureKeyPressed = true;
      if (glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
          glfwGetKey(window, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS)
        clearCaptureKeyPressed = true;
    } else {
      if (captureKeyPressed) {
        if (clearCaptureKeyPressed) clearCaptureRequested = true;
        else                        captureRequested = true;
      }
      captureKeyPressed = false;
      clearCaptureKeyPressed = false;
    }

    // 1 = set recording start keyframe (edge-triggered)
    if (glfwGetKey(window, GLFW_KEY_1) == GLFW_PRESS)  recStartKeyPressed = true;
    else { if (recStartKeyPressed) { recStartRequested = true; } recStartKeyPressed = false; }

    // 2 = set recording stop keyframe (edge-triggered)
    if (glfwGetKey(window, GLFW_KEY_2) == GLFW_PRESS)  recStopKeyPressed = true;
    else { if (recStopKeyPressed) { recStopRequested = true; } recStopKeyPressed = false; }
    }   // !exploring()
  }

  // Q = open quit dialog. Suppressed while a text field / the editor owns the
  // keyboard, so typing 'q' doesn't quit the app.
  if (glfwGetKey(window, GLFW_KEY_Q) == GLFW_PRESS)  quitButtonPressed = true;
  else {
    if (quitButtonPressed && !io.WantTextInput && !textEditorCaptured)
      showQuitDialog = true;
    quitButtonPressed = false;
  }

  if (quitConfirmed) return false;
  return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Camera orientation helpers
// ─────────────────────────────────────────────────────────────────────────────

// Build camMatrix from current Euler angles (rotation/pitch/roll).
// Matrix is row-major:  V = Rx(pitch) * Ry(yaw) * Rz(roll)
//   row 0 = m[0..2],  row 1 = m[3..5],  row 2 = m[6..8]
void Renderer::syncMatrixFromEuler() {
  float cy = std::cos(rotation), sy = std::sin(rotation);
  float cp = std::cos(pitch),    sp = std::sin(pitch);
  float cr = std::cos(roll),     sr = std::sin(roll);

  camMatrix[0] = cy*cr + sy*sp*sr;   camMatrix[1] = -cy*sr + sy*sp*cr;  camMatrix[2] = sy*cp;
  camMatrix[3] = cp*sr;               camMatrix[4] = cp*cr;               camMatrix[5] = -sp;
  camMatrix[6] = -sy*cr + cy*sp*sr;   camMatrix[7] = sy*sr + cy*sp*cr;   camMatrix[8] = cy*cp;
  // Mirror the view rotation into gViewRotD (double) for the deep-zoom CPU view
  // transform. Built in double from the angles so it stays consistent with the
  // float camMatrix above.
  const double dcy=std::cos((double)rotation), dsy=std::sin((double)rotation);
  const double dcp=std::cos((double)pitch),    dsp=std::sin((double)pitch);
  const double dcr=std::cos((double)roll),     dsr=std::sin((double)roll);
  gViewRotD[0]=dcy*dcr+dsy*dsp*dsr; gViewRotD[1]=-dcy*dsr+dsy*dsp*dcr; gViewRotD[2]=dsy*dcp;
  gViewRotD[3]=dcp*dsr;             gViewRotD[4]=dcp*dcr;              gViewRotD[5]=-dsp;
  gViewRotD[6]=-dsy*dcr+dcy*dsp*dsr;gViewRotD[7]=dsy*dsr+dcy*dsp*dcr;  gViewRotD[8]=dcy*dcp;
}

// Build a view-rotation matrix from a camera object's Euler angles, using the
// SAME convention as the freecam (yaw = rot.y, pitch = rot.x, roll = rot.z).
void Renderer::CameraViewMatrix(const vec3& rotationDeg, float out[9]) const {
  const float d2r = 0.01745329252f;
  float yaw = rotationDeg.y*d2r, pit = rotationDeg.x*d2r, rol = rotationDeg.z*d2r;
  float cy = std::cos(yaw), sy = std::sin(yaw);
  float cp = std::cos(pit), sp = std::sin(pit);
  float cr = std::cos(rol), sr = std::sin(rol);
  out[0] = cy*cr + sy*sp*sr;  out[1] = -cy*sr + sy*sp*cr;  out[2] = sy*cp;
  out[3] = cp*sr;             out[4] = cp*cr;              out[5] = -sp;
  out[6] = -sy*cr + cy*sp*sr; out[7] = sy*sr + cy*sp*cr;   out[8] = cy*cp;
}

// Wireframe frustum trapezoid for each spawned camera (rasterized view only).
void Renderer::DrawCameraFrustums() {
  if (rayTracerView || sceneRenderW <= 0 || sceneRenderH <= 0) return;
  ImDrawList* dl = SceneDrawList();
  int selCam = SelectedCameraIndex();

  for (int ci = 0; ci < (int)sceneCameras.size(); ++ci) {
    const SceneCamera& cam = sceneCameras[ci];
    float M[9];
    CameraViewMatrix(cam.rotationDeg, M);
    // Camera world axes (view matrix rows: right, up, -forward)
    dvec3 right   { M[0], M[1], M[2] };
    dvec3 up      { M[3], M[4], M[5] };
    dvec3 forward { -M[6], -M[7], -M[8] };

    // Frustum depth scaled to ~90px on screen (distance-adaptive)
    float px = (float)((cam.position.x - gCamAnchor[0]) + cameraTranslate[0]);
    float py = (float)((cam.position.y - gCamAnchor[1]) + cameraTranslate[1]);
    float pz = (float)((cam.position.z - gCamAnchor[2]) + cameraTranslate[2]);
    float vz = camMatrix[6]*px + camMatrix[7]*py + camMatrix[8]*pz;
    float clipW = -vz;
    if (clipW <= 1e-10f) continue;
    float fovy = zoom * (float)M_PI / 180.0f;
    float f    = 1.0f / std::tan(fovy * 0.5f);
    float depth = 90.0f * 2.0f * clipW / (f * (float)sceneRenderH);

    float half   = std::tan(cam.fov * 0.5f * (float)M_PI / 180.0f) * depth;
    float aspect = (float)sceneRenderW / (float)sceneRenderH;
    float hw = half * aspect, hh = half;

    dvec3 apex = cam.position;
    dvec3 c    = { apex.x + forward.x*depth, apex.y + forward.y*depth, apex.z + forward.z*depth };
    auto corner = [&](float sx, float sy) {
      return dvec3{ c.x + right.x*(sx*hw) + up.x*(sy*hh),
                    c.y + right.y*(sx*hw) + up.y*(sy*hh),
                    c.z + right.z*(sx*hw) + up.z*(sy*hh) };
    };
    dvec3 corners[4] = { corner(-1,-1), corner(1,-1), corner(1,1), corner(-1,1) };

    float ax, ay; bool aok = WorldToScreen(apex, ax, ay);
    float sc[4][2]; bool cok[4];
    for (int k = 0; k < 4; ++k) cok[k] = WorldToScreen(corners[k], sc[k][0], sc[k][1]);

    ImU32 col = (selCam == ci) ? IM_COL32(255, 220, 120, 255) : IM_COL32(180, 190, 210, 220);
    // apex → corners
    if (aok) for (int k = 0; k < 4; ++k)
      if (cok[k]) dl->AddLine({ax,ay}, {sc[k][0],sc[k][1]}, col, 1.6f);
    // far rectangle
    for (int k = 0; k < 4; ++k) {
      int n = (k+1)%4;
      if (cok[k] && cok[n]) dl->AddLine({sc[k][0],sc[k][1]}, {sc[n][0],sc[n][1]}, col, 1.6f);
    }
    if (aok) {
      dl->AddCircleFilled({ax,ay}, (selCam==ci)?5.0f:4.0f, col);
      dl->AddText({ax + 7, ay - 7}, col, cam.name.c_str());
    }
  }
}

// Extract Euler angles from camMatrix.
// V = Rx(p) * Ry(y) * Rz(r)  →  m[5] = -sin(p), m[2] = sy*cp, m[8] = cy*cp,
//                                 m[3] = cp*sr,   m[4] = cp*cr
void Renderer::syncEulerFromMatrix() {
  // Save previous angles so we can unwrap for continuity
  float prevRotation = rotation;
  float prevPitch    = pitch;
  float prevRoll     = roll;

  // Clamp to avoid NaN from asin
  float sp = -camMatrix[5];
  if (sp >  1.0f) sp =  1.0f;
  if (sp < -1.0f) sp = -1.0f;
  pitch = std::asin(sp);

  float cp = std::cos(pitch);
  if (std::abs(cp) > 1e-4f) {
    rotation = std::atan2(camMatrix[2], camMatrix[8]);
    roll     = std::atan2(camMatrix[3], camMatrix[4]);
  } else {
    // Gimbal lock — keep yaw, solve roll
    rotation = std::atan2(-camMatrix[6], camMatrix[0]);
    roll     = 0.0f;
  }

  // Unwrap angles to stay continuous with previous values.
  // atan2 returns [-π, +π]; without this, crossing ±π causes a 2π jump
  // that breaks keyframe interpolation for rotations beyond 360°.
  constexpr float TWO_PI = 2.0f * (float)M_PI;
  auto unwrap = [](float cur, float prev) {
    float d = cur - prev;
    if (d >  (float)M_PI) cur -= TWO_PI * std::ceil((d - (float)M_PI) / TWO_PI);
    if (d < -(float)M_PI) cur += TWO_PI * std::ceil((-d - (float)M_PI) / TWO_PI);
    return cur;
  };
  rotation = unwrap(rotation, prevRotation);
  pitch    = unwrap(pitch,    prevPitch);
  roll     = unwrap(roll,     prevRoll);
}

// Apply a camera-local incremental rotation.
// Pre-multiplies a small rotation D onto the current matrix:
//   camMatrix = D * camMatrix
// Then extracts Euler angles for the shaders.
void Renderer::rotateCamera(float dyaw, float dpitch, float droll) {
  // NOTE: rotation does NOT invalidate the zoom anchor — the zoom line is fixed
  // in world space, so you can look around mid-zoom and still zoom back out to
  // exactly where you started. Only a POSITION change (fly/keyframe/Locate) does.
  // Build small rotation matrix D = Rx(dpitch) * Ry(dyaw) * Rz(droll)
  float dcy = std::cos(dyaw),   dsy = std::sin(dyaw);
  float dcp = std::cos(dpitch), dsp = std::sin(dpitch);
  float dcr = std::cos(droll),  dsr = std::sin(droll);

  float d0 = dcy*dcr + dsy*dsp*dsr,  d1 = -dcy*dsr + dsy*dsp*dcr, d2 = dsy*dcp;
  float d3 = dcp*dsr,                 d4 = dcp*dcr,                 d5 = -dsp;
  float d6 = -dsy*dcr + dcy*dsp*dsr,  d7 = dsy*dsr + dcy*dsp*dcr,  d8 = dcy*dcp;

  // N = D * camMatrix
  float n[9];
  n[0] = d0*camMatrix[0] + d1*camMatrix[3] + d2*camMatrix[6];
  n[1] = d0*camMatrix[1] + d1*camMatrix[4] + d2*camMatrix[7];
  n[2] = d0*camMatrix[2] + d1*camMatrix[5] + d2*camMatrix[8];
  n[3] = d3*camMatrix[0] + d4*camMatrix[3] + d5*camMatrix[6];
  n[4] = d3*camMatrix[1] + d4*camMatrix[4] + d5*camMatrix[7];
  n[5] = d3*camMatrix[2] + d4*camMatrix[5] + d5*camMatrix[8];
  n[6] = d6*camMatrix[0] + d7*camMatrix[3] + d8*camMatrix[6];
  n[7] = d6*camMatrix[1] + d7*camMatrix[4] + d8*camMatrix[7];
  n[8] = d6*camMatrix[2] + d7*camMatrix[5] + d8*camMatrix[8];

  for (int i = 0; i < 9; ++i) camMatrix[i] = n[i];
  for (int i = 0; i < 9; ++i) gViewRotD[i] = (double)camMatrix[i];   // keep the double mirror in sync

  syncEulerFromMatrix();
}

// ─────────────────────────────────────────────────────────────────────────────
// move (camera — uses camMatrix inverse for view→world transform)
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::move(vec3&& mv) {
  invalidateZoomAnchor();   // camera flew → re-anchor the reversible zoom
  float x = mv.x, y = mv.y, z = mv.z;

  // camMatrix is the view rotation (world→camera).
  // Its inverse (= transpose, since it's orthonormal) maps camera→world.
  // Transpose columns become rows:
  //   world_x = m[0]*x + m[3]*y + m[6]*z
  //   world_y = m[1]*x + m[4]*y + m[7]*z
  //   world_z = m[2]*x + m[5]*y + m[8]*z
  cameraTranslate[0] += camMatrix[0]*x + camMatrix[3]*y + camMatrix[6]*z;
  cameraTranslate[1] += camMatrix[1]*x + camMatrix[4]*y + camMatrix[7]*z;
  cameraTranslate[2] += camMatrix[2]*x + camMatrix[5]*y + camMatrix[8]*z;
}

void Renderer::movePublic(float dx, float dy, float dz) {
  move(vec3{dx, dy, dz});
}

// ── Deep zoom: reversible seamless FOV-narrow → forward-dolly (see renderer.h) ─
// The camera pose is a PURE FUNCTION of `zoomLevel` from a fixed anchor captured
// at the start of a gesture, so any level round-trips exactly (a zoom, not
// accumulated movement). Notch layout, in magnification-per-notch units:
//   level < 0            : FOV widens from anchorFov toward kMaxFov (camera at anchor)
//   0 .. fovNotches      : FOV narrows anchorFov → kMinFov          (camera at anchor)
//   > fovNotches         : FOV pinned at kMinFov, camera dollies anchor → target
// Clamped below at the level where FOV hits kMaxFov (no infinite zoom-out, and
// the camera never dollies out PAST the anchor).
void Renderer::applyZoom(float ticks) {
  if (ticks == 0.0f) return;
  // PURE FOV magnification — the camera never moves, so there is no parallax and
  // no "travel" feel: it is a real optical zoom. It just isn't capped at 0.5°
  // any more, so you keep magnifying far past the old limit. Detail loads itself
  // because the LOD ladder is driven by on-screen size (view share = angular
  // size / FOV, UpdateUniverseDetail): as the FOV narrows a galaxy fills more of
  // the view, so it climbs star rungs and promotes to real particles — exactly
  // as if you had flown closer, but you didn't. Reversible by construction (FOV
  // is a single scalar; the camera stays put). Widen back out to kMaxFov.
  //   Floor: below ~0.002° a star's ~1e-7 rad float position error grows past a
  //   pixel and the far field starts to shimmer — that is the honest optical
  //   limit of magnifying fixed float positions, not a hard stop.
  // Pure FOV magnification (camera never moves): the feel you signed off on.
  // Floor is very small — with the cloud/planet clip-space splits the stars stay
  // precise, so you can keep magnifying to reach and resolve distant galaxies
  // while standing still. (f = 1/tan(fov/2) ≈ 1e6 at the floor, still fine.)
  constexpr float kMinFov = 0.00001f, kMaxFov = 120.0f, kRate = 0.08f;
  zoom = std::clamp(zoom * std::pow(1.0f - kRate, ticks), kMinFov, kMaxFov);
}

void Renderer::ComputeFrameAdvance() {
  static float accum = 0.0f;
  if (paused) { framesThisTick = 0; return; }

  // Cap: playback bottoms out at the data resolution — the point where every
  // recorded frame is consumed (framesPerTick == 1). Derived from the same
  // constant as the frame advance, so it always tracks the sim speed.
  playbackSpeed = std::max(playbackSpeed, minPlaybackSpeed());

  // Steps are taken as often as real time asks (Playback's frames per tick,
  // sixty ticks a second), so the pace is the same in the editor and in
  // exploration and does not depend on the frame rate. A recording's frame is
  // a set number of steps however long it takes to draw.
  const bool setTick = recording || (fixedTick && !exploring());
  float framesPerTick = kBaseFramesPerTick * playbackSpeed * (setTick ? 1.0f : std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f) * 60.0f);
  framesPerTickExact = framesPerTick;   // exact rate for the continuous camera playhead
  accum += framesPerTick;
  framesThisTick = (int)accum;

  // A galaxy's step costs real time, and catching up on a slow frame makes the
  // next one slower still: two steps a frame at most there, so below 30 fps the
  // galaxy turns a little slower than the pace says instead of stalling.
  const int kMaxSteps = ExploreGalaxyPlay() ? std::max(2, (int)std::ceil(2.0f * kBaseFramesPerTick * playbackSpeed)) : 64;   // cap physics catch-up per tick
  if (framesThisTick > kMaxSteps) {
    framesThisTick = kMaxSteps;
    accum = 0.0f;                 // drop the backlog instead of spiralling
  } else {
    accum -= (float)framesThisTick;
  }
  simClockStep = units::kDtYears * (double)simSpeed;
  simClockYears += (playingForward ? 1.0 : -1.0) * (double)framesThisTick * simClockStep;
}

void Renderer::resetCamera() {
  gCamAnchor[0] = gCamAnchor[1] = gCamAnchor[2] = 0.0;
  cameraTranslate[0] = cameraTranslate[1] = cameraTranslate[2] = 0.0f;
  rotation = 0.0f;
  pitch = 0.0f;
  roll = 0.0f;
  zoom = 45.0f;
  // Reset matrix to identity
  camMatrix[0]=1; camMatrix[1]=0; camMatrix[2]=0;
  camMatrix[3]=0; camMatrix[4]=1; camMatrix[5]=0;
  camMatrix[6]=0; camMatrix[7]=0; camMatrix[8]=1;
  for (int i = 0; i < 9; ++i) gViewRotD[i] = (double)camMatrix[i];   // double mirror
}

// ─────────────────────────────────────────────────────────────────────────────
// Project browser helpers
// ─────────────────────────────────────────────────────────────────────────────
static std::string PrettyTexLabel(const std::string& filename); // defined below

// "My Cool Scene" → "my_cool_scene" (for default save filenames)
static std::string SanitizeProjectFileName(const char* name) {
  std::string s;
  for (const char* c = name; *c; ++c) {
    if (std::isalnum((unsigned char)*c)) s += (char)std::tolower((unsigned char)*c);
    else if (*c == ' ' || *c == '-' || *c == '_') s += '_';
  }
  if (s.empty()) s = "project";
  return s;
}

// Cached GL textures for project thumbnails, keyed by path + mtime so an
// overwritten image (new screenshot) reloads automatically.
struct ProjectThumb { GLuint id{0}; int w{0}, h{0}; };
static ProjectThumb GetProjectThumb(const std::string& path) {
  static std::map<std::string, std::pair<std::string, ProjectThumb>> cache;
  if (path.empty()) return {};
  std::error_code ec;
  auto mt = std::filesystem::last_write_time(path, ec);
  if (ec) return {};
  std::string stamp = std::to_string(mt.time_since_epoch().count());
  auto it = cache.find(path);
  if (it != cache.end()) {
    if (it->second.first == stamp) return it->second.second;
    if (it->second.second.id) glDeleteTextures(1, &it->second.second.id);
    cache.erase(it);
  }
  ProjectThumb th;
  int n = 0;
  unsigned char* px = stbi_load(path.c_str(), &th.w, &th.h, &n, 4);
  if (px) {
    glGenTextures(1, &th.id);
    glBindTexture(GL_TEXTURE_2D, th.id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, th.w, th.h, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    stbi_image_free(px);
  }
  cache[path] = {stamp, th};
  return th;
}

// List files with matching extensions across a set of directories.
static std::vector<std::string> ScanFilesByExt(
  const std::vector<std::string>& dirs, const std::vector<std::string>& exts)
{
  std::vector<std::string> out;
  for (const auto& d : dirs) {
    if (!std::filesystem::exists(d)) continue;
    for (const auto& entry : std::filesystem::directory_iterator(d)) {
      if (!entry.is_regular_file()) continue;
      std::string ext = entry.path().extension().string();
      for (auto& c : ext) c = (char)std::tolower((unsigned char)c);
      if (std::find(exts.begin(), exts.end(), ext) == exts.end()) continue;
      std::string p = entry.path().generic_string();
      if (p.rfind("./", 0) == 0) p = p.substr(2);
      out.push_back(p);
    }
  }
  std::sort(out.begin(), out.end());
  return out;
}

// Native file dialog via zenity (no-op if zenity isn't installed).
// Returns true and fills buf with a path (relative to cwd when possible).
static bool ZenityPickFile(char* buf, size_t bufSize, const char* title) {
  char cmd[512];
  std::snprintf(cmd, sizeof(cmd),
                "zenity --file-selection --title=\"%s\" 2>/dev/null", title);
  FILE* p = popen(cmd, "r");
  if (!p) return false;
  char line[512] = {0};
  bool got = fgets(line, sizeof(line), p) != nullptr;
  int status = pclose(p);
  if (!got || status != 0) return false;
  line[std::strcspn(line, "\n")] = '\0';
  if (line[0] == '\0') return false;
  std::string s = line;
  std::error_code ec;
  std::string cwd = std::filesystem::current_path(ec).generic_string() + "/";
  if (!ec && s.rfind(cwd, 0) == 0) s = s.substr(cwd.size());
  std::strncpy(buf, s.c_str(), bufSize - 1);
  buf[bufSize - 1] = '\0';
  return true;
}

// Text input with a placeholder hint plus a dropdown of candidate files.
// `width` is the total row width used by input + arrow button.
static bool FilePickerInput(const char* id, char* buf, size_t bufSize,
                            const char* hint,
                            const std::vector<std::string>& candidates,
                            float width)
{
  bool changed = false;
  float arrowW = ImGui::GetFrameHeight();
  ImGui::SetNextItemWidth(width - arrowW - 2.0f);
  changed |= ImGui::InputTextWithHint(id, hint, buf, bufSize);
  ImGui::SameLine(0, Em(2));
  std::string btnId   = std::string(id) + "_dd";
  std::string popupId = std::string(id) + "_pop";
  if (ImGui::ArrowButton(btnId.c_str(), ImGuiDir_Down))
    ImGui::OpenPopup(popupId.c_str());
  if (ImGui::BeginPopup(popupId.c_str())) {
    if (candidates.empty()) ImGui::TextDisabled("(no files found)");
    for (const auto& f : candidates) {
      if (ImGui::Selectable(f.c_str())) {
        std::strncpy(buf, f.c_str(), bufSize - 1);
        buf[bufSize - 1] = '\0';
        changed = true;
      }
    }
    ImGui::EndPopup();
  }
  return changed;
}

static std::vector<std::string> ListImageFiles() {
  return ScanFilesByExt({".", "assets", "projects"},
                        {".bmp", ".png", ".jpg", ".jpeg"});
}

// Project fields show a fixed "projects/" prefix, so entries inside projects/
// are listed as bare filenames; files elsewhere keep an explicit path.
static std::vector<std::string> ListProjectEntries() {
  std::vector<std::string> out;
  for (auto& f : ScanFilesByExt({"projects"}, {".json"}))
    out.push_back(f.substr(std::strlen("projects/")));
  for (auto& f : ScanFilesByExt({"."}, {".json"}))
    out.push_back("./" + f);
  return out;
}

// "my_scene" → "projects/my_scene.json". Anything containing '/' is treated
// as an explicit path and passed through untouched.
static std::string ResolveProjectPath(const char* buf) {
  std::string s(buf);
  if (s.empty() || s.find('/') != std::string::npos) return s;
  if (s.size() < 5 || s.compare(s.size() - 5, 5, ".json") != 0) s += ".json";
  return "projects/" + s;
}

// Strip a leading "projects/" so browsed files show in their short form
static void StripProjectsPrefix(char* buf) {
  const char* pfx = "projects/";
  size_t n = std::strlen(pfx);
  if (std::strncmp(buf, pfx, n) == 0)
    std::memmove(buf, buf + n, std::strlen(buf + n) + 1);
}

void Renderer::RescanProjects() {
  projectList.clear();
  const std::string dir = "projects";
  if (std::filesystem::exists(dir)) {
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
      if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
      ProjectInfo pi;
      pi.file = entry.path().generic_string();
      try {
        std::ifstream f(pi.file);
        nlohmann::json root;
        f >> root;
        pi.name  = root.value("projectName", std::string{});
        pi.image = root.value("imagePath",  std::string{});
      } catch (...) {}
      if (pi.name.empty())
        pi.name = PrettyTexLabel(entry.path().filename().string());
      projectList.push_back(pi);
    }
    std::sort(projectList.begin(), projectList.end(),
              [](const ProjectInfo& a, const ProjectInfo& b) { return a.name < b.name; });
  }
  projectsScanned = true;
}

// Draws one selectable row per project (thumbnail + name + filename).
// Returns the clicked index, or -1.
static int DrawProjectCards(const std::vector<Renderer::ProjectInfo>& list,
                            float thumbW = 160.0f) {
  int clicked = -1;
  const float thumbH = thumbW * 9.0f / 16.0f;
  const float rowH   = thumbH + 8.0f;
  for (int i = 0; i < (int)list.size(); ++i) {
    const auto& p = list[i];
    ImVec2 pos = ImGui::GetCursorScreenPos();
    char id[32];
    std::snprintf(id, sizeof(id), "##proj%d", i);
    if (ImGui::Selectable(id, false, 0, ImVec2(0, rowH))) clicked = i;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 t0(pos.x + 4, pos.y + 4);
    ImVec2 t1(t0.x + thumbW, t0.y + thumbH);
    ProjectThumb th = GetProjectThumb(p.image);
    if (th.id) {
      dl->AddImage((ImTextureID)(uintptr_t)th.id, t0, t1);
    } else {
      dl->AddRectFilled(t0, t1, ImGui::GetColorU32(ImGuiCol_FrameBg), 3.0f);
      dl->AddRect(t0, t1, ImGui::GetColorU32(ImGuiCol_Border), 3.0f);
      const char* lbl = "no image";
      ImVec2 ts = ImGui::CalcTextSize(lbl);
      dl->AddText(ImVec2(t0.x + (thumbW - ts.x) * 0.5f, t0.y + (thumbH - ts.y) * 0.5f),
                  ImGui::GetColorU32(ImGuiCol_TextDisabled), lbl);
    }
    float midY = pos.y + thumbH * 0.5f;
    dl->AddText(ImVec2(t1.x + 16, midY - 18), ImGui::GetColorU32(ImGuiCol_Text), p.name.c_str());
    dl->AddText(ImVec2(t1.x + 16, midY + 6),  ImGui::GetColorU32(ImGuiCol_TextDisabled), p.file.c_str());
  }
  return clicked;
}

// ─────────────────────────────────────────────────────────────────────────────
// Launch menu
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::NoteProjectOpened(const std::string& file) {
  if (file.empty()) return;
  recentOpened[file] = (long long)std::time(nullptr);
  SaveAppSettings();
}

// Most recently opened first, then the never-opened ones by name.
void Renderer::SortProjectsByRecent() {
  if (!projectsScanned) RescanProjects();
  auto when = [&](const ProjectInfo& p) {
    auto it = recentOpened.find(p.file);
    return it == recentOpened.end() ? 0LL : it->second;
  };
  std::stable_sort(projectList.begin(), projectList.end(), [&](const ProjectInfo& a, const ProjectInfo& b) {
    const long long wa = when(a), wb = when(b);
    if (wa != wb) return wa > wb;
    return a.name < b.name;
  });
}

std::string Renderer::MostRecentProject() {
  SortProjectsByRecent();
  for (const auto& p : projectList)
    if (recentOpened.count(p.file)) return p.file;
  for (const auto& p : projectList)
    if (p.file.find("milky_way.json") != std::string::npos) return p.file;
  return projectList.empty() ? std::string{} : projectList.front().file;
}

// One black frame that says so, shown before a load blocks the program.
void Renderer::DrawLoadingScreen() {
  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  dl->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y), IM_COL32(0, 0, 0, 255));
  ImFont* font = exploreFont ? exploreFont : ImGui::GetFont();
  const float sz = Em(20.0f);
  const char* txt = "Loading";
  const ImVec2 ts = font->CalcTextSizeA(sz, FLT_MAX, 0.0f, txt);
  dl->AddText(font, sz, ImVec2(std::floor(vp->Pos.x + (vp->Size.x - ts.x) * 0.5f),
                               std::floor(vp->Pos.y + (vp->Size.y - ts.y) * 0.5f)),
              IM_COL32(220, 228, 240, 220), txt);
}

// The camera starts ahead of where the project was saved, on a wider lens, and
// backs out while the lens closes in, so that what you were looking at holds
// its size and the space around it settles into place. It ends on exactly the
// saved view. The pull is a share of the distance to the nearest surface, so
// it can never pass through anything.
void Renderer::StartLaunchAnim(double seconds) {
  for (int i = 0; i < 3; ++i) { launchAnchor[i] = gCamAnchor[i]; launchTrans[i] = cameraTranslate[i]; }
  launchZoom     = zoom;
  launchZoomFrom = std::min(zoom * 1.9f, 100.0f);
  const double t1 = std::tan((double)launchZoom     * M_PI / 360.0);
  const double t0 = std::tan((double)launchZoomFrom * M_PI / 360.0);
  const double d1 = (focusDistance > 0.0f) ? (double)focusDistance : 1.0;
  launchPull   = (t0 > 1e-9) ? d1 * (1.0 - t1 / t0) : 0.0;
  for (int i = 0; i < 9; ++i) launchRot[i] = camMatrix[i];           // the saved facing, restored exactly at the end
  launchAnimT  = 0.0;
  launchAnimDur = std::max(seconds, 0.05);
  launchAnim   = true;
}

void Renderer::BeginSceneWarmup(bool hideMenu) {
  warmHideMenu = hideMenu;
  sceneWarming = true; warmFrames = 0; warmCalm = 0; warmWork = 0;
  warmBest = 1.0f; warmFade = 1.0f; warmStart = ImGui::GetTime();
}

void Renderer::StepSceneWarmup() {
  const float dt = ImGui::GetIO().DeltaTime;
  if (sceneWarming) {
    ++warmFrames;
    // The fastest recent frame, let rise slowly so one early quick frame does
    // not set a mark nothing later can meet.
    warmBest = std::min(dt, warmBest * 1.02f);
    const bool calm = warmWork == 0 && !launchAnimPending && warmFrames > 20 &&
                      dt < std::max(2.2f * warmBest, 0.022f);
    warmCalm = calm ? warmCalm + 1 : 0;
    if (warmCalm >= 30 || ImGui::GetTime() - warmStart > kWarmMaxSec) sceneWarming = false;
  } else if (warmFade > 0.0f) {
    warmFade = std::max(0.0f, warmFade - std::min(dt, 0.05f) / 0.7f);
  }
  warmWork = 0;
  if (!(warmFade > 0.0f)) { warmHideMenu = false; return; }
  ImGuiViewport* vp = ImGui::GetMainViewport();
  const int a = (int)(255.0f * warmFade);
  // Under the opening menu's text; over everything once the menu is gone,
  // where it says what it is waiting for.
  const bool under = launchMenu && !warmHideMenu;
  ImDrawList* dl = under ? ImGui::GetBackgroundDrawList() : ImGui::GetForegroundDrawList();
  dl->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y), IM_COL32(0, 0, 0, a));
  if (!under && sceneWarming) {
    ImFont* font = exploreFont ? exploreFont : ImGui::GetFont();
    const float sz = Em(20.0f);
    const ImVec2 ts = font->CalcTextSizeA(sz, FLT_MAX, 0.0f, "Loading");
    dl->AddText(font, sz, ImVec2(std::floor(vp->Pos.x + (vp->Size.x - ts.x) * 0.5f),
                                 std::floor(vp->Pos.y + (vp->Size.y - ts.y) * 0.5f)),
                IM_COL32(220, 228, 240, 220), "Loading");
  }
}

void Renderer::StepLaunchAnim() {
  // The pull is sized from the distance to the nearest surface, which the
  // first frames work out; wait for it.
  if (launchAnimPending && launchAnimHold > 0) { --launchAnimHold; return; }
  if (launchAnimPending && focusDistance > 0.0f) { launchAnimPending = false; StartLaunchAnim(5.0); }
  if (!launchAnim) return;
  if (!sceneWarming)                                                  // held on its first frame, behind black, until the world is ready
    launchAnimT += (double)std::min(ImGui::GetIO().DeltaTime, 0.1f) / launchAnimDur;
  double u = std::clamp(launchAnimT, 0.0, 1.0);
  const double e = 1.0 - (1.0 - u) * (1.0 - u) * (1.0 - u);          // ease out
  const double fwd[3] = { -(double)camMatrix[6], -(double)camMatrix[7], -(double)camMatrix[8] };
  const double pull = launchPull * (1.0 - e);
  for (int i = 0; i < 3; ++i)                                         // position = anchor - translate
    cameraTranslate[i] = launchTrans[i] + (gCamAnchor[i] - launchAnchor[i]) - fwd[i] * pull;
  zoom = launchZoomFrom + (launchZoom - launchZoomFrom) * (float)e;
  // And it turns about its own line of sight as it settles: it starts rolled
  // over and levels out onto the saved horizon. Rebuilt from the saved facing
  // every frame, so nothing accumulates and the end is exact.
  SetCameraMatrix(launchRot);
  if (u < 1.0) rotateCamera(0.0f, 0.0f, kLaunchRoll * (float)(1.0 - e));
  if (u >= 1.0) { launchAnim = false; zoom = launchZoom; }
}

// ONE menu for both moments it is needed: when the program opens (launchMenu)
// and when Esc pauses exploration (exploreMenuOpen). Plain text over the live
// world, the same rows in the same place; pausing only adds the rows that are
// about the world you are in. It replaced a boxed button menu and, in
// exploration, the separate Project window: opening, saving and leaving a
// world are all here.
void Renderer::DrawLaunchMenu(const SceneCallbacks& cb) {
  // A world was chosen last frame and the screen now says Loading: load it.
  if (!launchPendingFile.empty() || launchPendingKind == 1) {
    DrawLoadingScreen();
    if (!launchPendingShown) { launchPendingShown = true; return; }
    const std::string file = launchPendingFile;
    const int kind = launchPendingKind;
    launchPendingFile.clear(); launchPendingKind = 0; launchPendingShown = false;
    launchPrevPhase = 0; launchPrevFade = 0.0f; launchPrevRest.clear();
    if (launchAnim) { launchAnim = false; zoom = launchZoom; SetCameraMatrix(launchRot); }
    launchAnimPending = false;
    launchMenu = false;
    CloseExploreMenu();
    if (kind == 1) {
      if (cb.newProject) cb.newProject();
      paused = true; playingForward = true;
      LeaveExploration();                       // an empty world has nothing to explore: the editor
    } else if (cb.loadProject) {
      cb.loadProject(file);
      EnterExploration(true);
      BeginSceneWarmup();
      launchLoadedFile = file;
      NoteProjectOpened(file);
      atlasShownAt = ImGui::GetTime();
    }
    return;
  }

  const bool pause = !launchMenu;               // Esc in exploration, not the opening screen
  SortProjectsByRecent();
  const std::string current = (projectFileBuf[0] != '\0') ? std::string(projectFileBuf) : launchLoadedFile;

  // kind: -1 heading, -2 gap; 0 world, 1 new, 2 from file, 3 settings,
  //        4 continue, 5 save, 6 save as, 7 editor, 8 quit
  struct Row { std::string label; int kind; int proj; };
  static std::vector<Row> rows;
  rows.clear();
  if (pause) {
    rows.push_back({ "Continue", 4, -1 });
    rows.push_back({ "Save", 5, -1 });
    rows.push_back({ "Save as...", 6, -1 });
    rows.push_back({ "Editor", 7, -1 });
    rows.push_back({ "", -2, -1 });
  }
  rows.push_back({ "Worlds:", -1, -1 });
  int currentRow = -1;
  for (int i = 0; i < (int)projectList.size(); ++i) {
    const bool cur = projectList[i].file == current;
    if (cur) currentRow = (int)rows.size();
    rows.push_back({ projectList[i].name + (cur ? (pause ? "  (current)" : "  (continue)") : ""), 0, i });
  }
  rows.push_back({ "New empty world", 1, -1 });
  rows.push_back({ "Load from file...", 2, -1 });
  rows.push_back({ "", -2, -1 });
  rows.push_back({ "Settings", 3, -1 });
  rows.push_back({ "Quit", 8, -1 });
  auto selectable = [&](int i) { return i >= 0 && i < (int)rows.size() && rows[i].kind >= 0; };

  // Opening it puts the selection on the obvious row: Continue, or the world
  // behind the opening screen.
  static double lastDrawn = -10.0;
  const double now = ImGui::GetTime();
  if (now - lastDrawn > 0.25) {
    launchSel = pause ? 0 : (currentRow >= 0 ? currentRow : 1);
    menuSaveAs = false;
  }
  lastDrawn = now;
  launchSel = std::clamp(launchSel, 0, (int)rows.size() - 1);
  while (!selectable(launchSel) && launchSel < (int)rows.size() - 1) ++launchSel;

  ImGuiIO& io = ImGui::GetIO();
  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImDrawList* dl = ImGui::GetBackgroundDrawList();
  ImFont* font = exploreFont ? exploreFont : ImGui::GetFont();
  // The black a previewed world fades through, under the menu's text.
  if (pause) { launchPrevPhase = 0; launchPrevFade = 0.0f; launchPrevRest.clear(); }
  if (launchPrevFade > 0.0f)
    dl->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
                      IM_COL32(0, 0, 0, (int)(255.0f * std::clamp(launchPrevFade, 0.0f, 1.0f))));
  const float titleSz = Em(40.0f), headSz = Em(15.0f), rowSz = Em(19.0f), rowH = Em(30.0f);
  const float headRowH = headSz + Em(9.0f), gapH = Em(14.0f);
  const float x = std::floor(vp->WorkPos.x + std::max(Em(60.0f), vp->WorkSize.x * 0.09f));
  float listH = 0.0f;
  for (const Row& r : rows) listH += (r.kind == -1) ? headRowH : (r.kind == -2) ? gapH : rowH;
  // A plain title in the menu's own type; no logo image.
  const float headH = titleSz;
  float y = std::floor(vp->WorkPos.y + std::max(Em(24.0f), (vp->WorkSize.y - (headH + Em(22.0f) + listH)) * 0.42f));
  auto text = [&](float sz, float tx, float ty, ImU32 col, const char* t, bool bold) {
    dl->AddText(font, sz, ImVec2(tx + 1.0f, ty + 1.0f), IM_COL32(0, 0, 0, 170), t);
    dl->AddText(font, sz, ImVec2(tx, ty), col, t);
    if (bold) dl->AddText(font, sz, ImVec2(tx + 0.8f, ty), col, t);      // the font has one weight: overstrike
  };
  text(titleSz, x, y, IM_COL32(236, 240, 248, 240), "Saul's Sim", false);
  y += headH + Em(22.0f);

  // The settings window, the quit dialog and the name field each own the keys
  // and the mouse while they are up.
  const bool keysFree = !showQuitDialog && !showSettingsPanel && !menuSaveAs;
  if (keysFree) {
    int step = 0;
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) step = 1;
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))   step = -1;
    if (step != 0) {
      int k = launchSel + step;
      while (k >= 0 && k < (int)rows.size() && !selectable(k)) k += step;
      if (selectable(k)) launchSel = k;
    }
  }
  int chosen = -1;
  const bool mouseMoved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
  for (int i = 0; i < (int)rows.size(); ++i) {
    const Row& r = rows[i];
    if (r.kind == -2) { y += gapH; continue; }
    if (r.kind == -1) { text(headSz, x, y, IM_COL32(200, 210, 226, 150), r.label.c_str(), false); y += headRowH; continue; }
    const ImVec2 ts = font->CalcTextSizeA(rowSz, FLT_MAX, 0.0f, r.label.c_str());
    const bool over = keysFree && !io.WantCaptureMouse && io.MousePos.x >= x - Em(8.0f) &&
                      io.MousePos.x <= x + ts.x + Em(24.0f) && io.MousePos.y >= y && io.MousePos.y < y + rowH;
    if (over && mouseMoved) launchSel = i;                              // the mouse selects only when it moves
    if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) { launchSel = i; chosen = i; }
    const bool sel = (i == launchSel);
    const float ty = y + (rowH - rowSz) * 0.5f;
    if (r.kind == 6 && menuSaveAs) {
      // The row becomes the field: type a name, Enter saves, Esc backs out.
      ImGui::SetNextWindowPos(ImVec2(x - Em(6.0f), y - Em(1.0f)));
      ImGui::SetNextWindowBgAlpha(0.55f);
      ImGui::Begin("##menuSaveAs", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking);
      ImGui::TextDisabled("Save as  projects/");
      ImGui::SameLine(0, Em(2));
      ImGui::SetNextItemWidth(Em(220.0f));
      if (menuSaveAsFocus) { ImGui::SetKeyboardFocusHere(); menuSaveAsFocus = false; }
      const bool enter = ImGui::InputTextWithHint("##menuSaveAsName", SanitizeProjectFileName(projectNameBuf).c_str(),
                                                  projectSaveAsBuf, sizeof(projectSaveAsBuf),
                                                  ImGuiInputTextFlags_EnterReturnsTrue);
      ImGui::End();
      if (enter) {
        const std::string hint = SanitizeProjectFileName(projectNameBuf);
        if (projectSaveAsBuf[0] != '\0') {                              // the typed name is the world's name too
          std::strncpy(projectNameBuf, projectSaveAsBuf, sizeof(projectNameBuf) - 1);
          projectNameBuf[sizeof(projectNameBuf) - 1] = '\0';
        }
        const std::string target = ResolveProjectPath(projectSaveAsBuf[0] != '\0' ? projectSaveAsBuf : hint.c_str());
        std::strncpy(projectFileBuf, target.c_str(), sizeof(projectFileBuf) - 1);
        projectFileBuf[sizeof(projectFileBuf) - 1] = '\0';
        if (cb.saveProject) cb.saveProject();
        RescanProjects();
        NoteProjectOpened(target);
        projectSaveAsBuf[0] = '\0';
        menuSaveAs = false;
        menuSavedAt = now;
      }
    } else {
      text(rowSz, x, ty, sel ? IM_COL32(255, 255, 255, 255) : IM_COL32(205, 214, 230, 150), r.label.c_str(), sel);
      if (r.kind == 5 && now - menuSavedAt < 2.0)                       // a quiet receipt beside Save
        text(headSz, x + ts.x + Em(14.0f), ty + (rowSz - headSz) * 0.6f, IM_COL32(170, 220, 180, 200), "saved", false);
    }
    y += rowH;
  }
  // The highlighted world's own picture, on the side opposite the list. Not
  // for the world already running behind the menu: that one you can see.
  // Kept modest: a fixed 16:9 frame (cropped to fit, never stretched), a
  // hairline border in place of a drop shadow, a quiet caption, and a short
  // fade when the selection moves so pictures do not snap.
  {
    static std::string shown; static double shownAt = 0.0;
    std::string want;
    if (selectable(launchSel) && rows[launchSel].kind == 0 && projectList[rows[launchSel].proj].file != current)
      want = projectList[rows[launchSel].proj].file;
    if (want != shown) { shown = want; shownAt = now; }
    if (!shown.empty()) {
      const ProjectInfo& pi = projectList[rows[launchSel].proj];
      ProjectThumb th = pi.image.empty() ? ProjectThumb{} : GetProjectThumb(pi.image);
      if (th.id && th.w > 0 && th.h > 0) {
        const float a = (float)std::clamp((now - shownAt) / 0.22, 0.0, 1.0);
        const float margin = std::max(Em(60.0f), vp->WorkSize.x * 0.09f);
        float w = std::floor(std::clamp(vp->WorkSize.x * 0.30f, Em(280.0f), Em(540.0f)));
        float h = std::floor(w * 9.0f / 16.0f);
        const float ar = (float)th.w / (float)th.h, slot = 16.0f / 9.0f;
        ImVec2 uv0(0, 0), uv1(1, 1);
        if (ar > slot) { const float k = slot / ar; uv0.x = (1.0f - k) * 0.5f; uv1.x = 1.0f - uv0.x; }
        else           { const float k = ar / slot; uv0.y = (1.0f - k) * 0.5f; uv1.y = 1.0f - uv0.y; }
        const ImVec2 p0(std::floor(vp->WorkPos.x + vp->WorkSize.x - margin - w),
                        std::floor(vp->WorkPos.y + (vp->WorkSize.y - h) * 0.42f));
        const ImVec2 p1(p0.x + w, p0.y + h);
        const float r = Em(3.0f);
        dl->AddImageRounded((ImTextureID)(uintptr_t)th.id, p0, p1, uv0, uv1, IM_COL32(255, 255, 255, (int)(235 * a)), r);
        dl->AddRect(ImVec2(p0.x - 0.5f, p0.y - 0.5f), ImVec2(p1.x + 0.5f, p1.y + 0.5f), IM_COL32(255, 255, 255, (int)(46 * a)), r, 0, 1.0f);
        const float cy = p1.y + Em(10.0f);
        dl->AddText(font, headSz, ImVec2(p0.x + 1.0f, cy + 1.0f), IM_COL32(0, 0, 0, (int)(170 * a)), pi.name.c_str());
        dl->AddText(font, headSz, ImVec2(p0.x, cy), IM_COL32(225, 231, 242, (int)(215 * a)), pi.name.c_str());
        const ImVec2 fs = font->CalcTextSizeA(headSz * 0.9f, FLT_MAX, 0.0f, pi.file.c_str());
        dl->AddText(font, headSz * 0.9f, ImVec2(p1.x - fs.x, cy + headSz * 0.1f), IM_COL32(200, 210, 226, (int)(110 * a)), pi.file.c_str());
      }
    }
  }

  // Opening screen only: rest on another world for two seconds and it takes
  // the place of the one behind the menu. Not when paused, where it would
  // replace a world with unsaved changes; and it is not recorded as opened
  // until it is actually entered.
  if (!pause) {
    const float dt = std::min(io.DeltaTime, 0.05f);
    std::string want;
    if (keysFree && selectable(launchSel) && rows[launchSel].kind == 0 &&
        projectList[rows[launchSel].proj].file != current)
      want = projectList[rows[launchSel].proj].file;
    if (want != launchPrevRest) {
      launchPrevRest = want; launchPrevRestAt = now;
      if (launchPrevPhase == 1 || launchPrevPhase == 2) launchPrevPhase = 3;   // moved on: come back
    }
    if ((launchPrevPhase == 0 || launchPrevPhase == 3) && !want.empty() && now - launchPrevRestAt > 2.0)
      launchPrevPhase = 1;
    if (launchPrevPhase == 1) {
      launchPrevFade += dt / 0.5f;
      if (launchPrevFade >= 1.0f) { launchPrevFade = 1.0f; launchPrevPhase = 2; launchPrevBlackShown = false; }
    } else if (launchPrevPhase == 2) {
      if (!launchPrevBlackShown) launchPrevBlackShown = true;                  // one fully black frame first
      else if (cb.loadProject) {
        if (launchAnim) { launchAnim = false; zoom = launchZoom; SetCameraMatrix(launchRot); }
        cb.loadProject(want);
        EnterExploration(true);
        launchLoadedFile  = want;
        launchAnimPending = true; launchAnimHold = 3;
        BeginSceneWarmup();
        launchPrevRest.clear();
        launchPrevPhase = 3;
        return;
      }
    } else if (launchPrevPhase == 3) {
      if (!launchAnimPending) launchPrevFade -= dt / 0.9f;                     // wait for the camera move to start
      if (launchPrevFade <= 0.0f) { launchPrevFade = 0.0f; launchPrevPhase = 0; }
    }
  }

  if (keysFree && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
    chosen = launchSel;
  if (chosen < 0 || !selectable(chosen)) return;

  const Row& r = rows[chosen];
  switch (r.kind) {
    case 3: showSettingsPanel = !showSettingsPanel; break;
    case 4: CloseExploreMenu(); break;
    case 5:
      if (projectFileBuf[0] == '\0') {
        const std::string p2 = "projects/" + SanitizeProjectFileName(projectNameBuf) + ".json";
        std::strncpy(projectFileBuf, p2.c_str(), sizeof(projectFileBuf) - 1);
        projectFileBuf[sizeof(projectFileBuf) - 1] = '\0';
      }
      if (cb.saveProject) cb.saveProject();
      RescanProjects();
      menuSavedAt = now;
      break;
    case 6: menuSaveAs = true; menuSaveAsFocus = true; break;
    case 7: CloseExploreMenu(); LeaveExploration(); break;
    case 8: showQuitDialog = true; break;
    case 0:
      if (projectList[r.proj].file == current) {
        // This world is already running behind the menu: hand over. On the
        // opening screen, whatever is left of the camera move finishes quickly.
        launchMenu = false;
        launchAnimPending = false;
        if (launchAnim) { const double left = 1.0 - launchAnimT; launchAnimDur = std::min(launchAnimDur, 0.6 / std::max(left, 1e-3)); }
        CloseExploreMenu();
        NoteProjectOpened(current);
        atlasShownAt = now;
      } else {
        launchPendingFile = projectList[r.proj].file; launchPendingKind = 0; launchPendingShown = false;
      }
      break;
    case 1: launchPendingFile.clear(); launchPendingKind = 1; launchPendingShown = false; break;
    case 2: {
      char buf[512] = {0};
      if (ZenityPickFile(buf, sizeof(buf), "Load Project")) {
        StripProjectsPrefix(buf);
        launchPendingFile = ResolveProjectPath(buf); launchPendingKind = 0; launchPendingShown = false;
      }
    } break;
    default: break;
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawStartupModal
// ─────────────────────────────────────────────────────────────────────────────
bool Renderer::DrawStartupModal() {
  if (!showStartupModal) return false;
  if (!projectsScanned) RescanProjects();

  ImGuiIO& io = ImGui::GetIO();
  ImDrawList* bg = ImGui::GetBackgroundDrawList();

  // ── Fullscreen background image (cover-scaled, centre-cropped) ──
  ProjectThumb back = GetProjectThumb("assets/background.bmp");
  if (back.id && back.w > 0 && back.h > 0) {
    float scale = std::max(io.DisplaySize.x / (float)back.w,
                           io.DisplaySize.y / (float)back.h);
    float bw2 = back.w * scale, bh2 = back.h * scale;
    ImVec2 p0((io.DisplaySize.x - bw2) * 0.5f, (io.DisplaySize.y - bh2) * 0.5f);
    bg->AddImage((ImTextureID)(uintptr_t)back.id, p0, ImVec2(p0.x + bw2, p0.y + bh2));
  }

  // Scale the modal with the display so big screens get a big browser
  float mw = std::clamp(io.DisplaySize.x * 0.55f, 660.0f, 1100.0f);
  float mh = std::clamp(io.DisplaySize.y * 0.72f, 600.0f, 880.0f);

  // ── Logo above the project box, drawn straight onto the background ──
  ProjectThumb logo = GetProjectThumb("assets/logo.png");
  float lw = mw * 0.5f;
  float lh = (logo.id && logo.w > 0) ? lw * (float)logo.h / (float)logo.w : 0.0f;
  float gap = (lh > 0.0f) ? 18.0f : 0.0f;

  // Centre the logo + modal block vertically
  float totalH = lh + gap + mh;
  float startY = std::max(8.0f, (io.DisplaySize.y - totalH) * 0.5f);
  if (lh > 0.0f) {
    ImVec2 l0((io.DisplaySize.x - lw) * 0.5f, startY);
    bg->AddImage((ImTextureID)(uintptr_t)logo.id, l0, ImVec2(l0.x + lw, l0.y + lh));
  }

  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, startY + lh + gap),
                          ImGuiCond_Always, ImVec2(0.5f, 0.0f));
  ImGui::SetNextWindowSize(ImVec2(mw, mh), ImGuiCond_Always);
  ImGui::SetNextWindowBgAlpha(0.97f);

  ImGuiWindowFlags flags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize
                         | ImGuiWindowFlags_NoCollapse;
  ImGui::Begin("##startup", nullptr, flags);

  // ── Project browser ──
  ImGui::AlignTextToFramePadding();
  ImGui::Text("Projects");
  ImGui::SameLine();
  if (ImGui::Button("Rescan##startup")) RescanProjects();
  // Fill everything except the bottom section (empty-project + custom path)
  ImGui::BeginChild("##startupProjects", ImVec2(0, Em(-150)), true);
  if (projectList.empty()) {
    ImGui::TextDisabled("No projects found in the projects/ directory.");
  } else {
    int clicked = DrawProjectCards(projectList, 288.0f);
    if (clicked >= 0) {
      std::strncpy(startupLoadPath, projectList[clicked].file.c_str(),
                   sizeof(startupLoadPath) - 1);
      startupLoadPath[sizeof(startupLoadPath) - 1] = '\0';
      startupChoice    = StartupChoice::Load;
      showStartupModal = false;
    }
  }
  ImGui::EndChild();
  ImGui::Spacing();

  // ── Empty ──
  if (ImGui::Button("New Empty Project", ImVec2(-1, 0))) {
    startupChoice  = StartupChoice::Empty;
    showStartupModal = false;
  }
  ImGui::TextDisabled("  Start with a blank canvas and spawn your own objects");
  ImGui::Spacing();

  // ── Load from custom path ──
  ImGui::Separator();
  ImGui::Spacing();
  ImGui::Text("Load from file:");
  ImGui::TextDisabled("projects/");
  ImGui::SameLine(0, Em(2));
  FilePickerInput("##loadpath", startupLoadPath, sizeof(startupLoadPath),
                  "my_project", ListProjectEntries(),
                  ImGui::GetContentRegionAvail().x - 200.0f);
  ImGui::SameLine();
  if (ImGui::Button("Browse...##startup", ImVec2(Em(95), 0))) {
    if (ZenityPickFile(startupLoadPath, sizeof(startupLoadPath), "Load Project"))
      StripProjectsPrefix(startupLoadPath);
  }
  ImGui::SameLine();
  if (ImGui::Button("Load", ImVec2(Em(90), 0)) && startupLoadPath[0] != '\0') {
    std::string full = ResolveProjectPath(startupLoadPath);
    std::strncpy(startupLoadPath, full.c_str(), sizeof(startupLoadPath) - 1);
    startupLoadPath[sizeof(startupLoadPath) - 1] = '\0';
    startupChoice  = StartupChoice::Load;
    showStartupModal = false;
  }

  ImGui::End();
  return true; // modal still open
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawProjectPanel — project name/image, save, save-as, and project browser
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DrawProjectPanel(const SceneCallbacks& cb) {
  if (!showProjectPanel) return;
  if (!projectsScanned) RescanProjects();

  ImGui::SetNextWindowSize(ImVec2(Em(480), Em(700)), ImGuiCond_FirstUseEver);
  // Exploration gets its own window id: the Creative one may be docked into a
  // dockspace that exploration never draws, which would leave it invisible.
  if (!ImGui::Begin(exploring() ? "Project###ProjectExplore" : "Project", &showProjectPanel)) { ImGui::End(); return; }

  // ── New ──
  if (ImGui::Button("New Empty Project", ImVec2(-1, 0)) && cb.newProject)
    cb.newProject();
  ImGui::TextDisabled("Clears the scene — save first if you want to keep it.");
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  // ── Identity ──
  ImGui::Text("Name");
  ImGui::SetNextItemWidth(-1);
  ImGui::InputText("##projname", projectNameBuf, sizeof(projectNameBuf));

  ImGui::Spacing();
  ImGui::Text("Image");
  if (projectImageBuf[0] != '\0') {
    ProjectThumb th = GetProjectThumb(projectImageBuf);
    if (th.id) {
      float w = std::min(360.0f, ImGui::GetContentRegionAvail().x);
      float h = (th.w > 0) ? w * (float)th.h / (float)th.w : w * 0.5625f;
      ImGui::Image((ImTextureID)(uintptr_t)th.id, ImVec2(w, h));
    } else {
      ImGui::TextDisabled("(image not found: %s)", projectImageBuf);
    }
  } else {
    ImGui::TextDisabled("No image yet — the first screenshot you take\n"
                        "becomes the project image automatically.");
  }
  FilePickerInput("##projimg", projectImageBuf, sizeof(projectImageBuf),
                  "screenshot.bmp", ListImageFiles(),
                  ImGui::GetContentRegionAvail().x);
  if (ImGui::Button("Use Last Screenshot##projimg")) {
    std::strncpy(projectImageBuf, imagePathBuf, sizeof(projectImageBuf) - 1);
    projectImageBuf[sizeof(projectImageBuf) - 1] = '\0';
  }
  ImGui::SameLine();
  if (ImGui::Button("Browse...##projimg"))
    ZenityPickFile(projectImageBuf, sizeof(projectImageBuf), "Choose Project Image");
  ImGui::SameLine();
  if (ImGui::Button("Clear##projimg")) projectImageBuf[0] = '\0';

  // ── Save ──
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  if (projectFileBuf[0] != '\0')
    ImGui::TextDisabled("File: %s", projectFileBuf);
  else
    ImGui::TextDisabled("File: (not saved yet)");

  if (ImGui::Button("Save", ImVec2(Em(120), 0))) {
    if (projectFileBuf[0] == '\0') {
      std::string p = "projects/" + SanitizeProjectFileName(projectNameBuf) + ".json";
      std::strncpy(projectFileBuf, p.c_str(), sizeof(projectFileBuf) - 1);
      projectFileBuf[sizeof(projectFileBuf) - 1] = '\0';
    }
    if (cb.saveProject) cb.saveProject();
    RescanProjects();
  }
  ImGui::SameLine();
  ImGui::TextDisabled("saves to the file above");

  std::string saveAsHint = SanitizeProjectFileName(projectNameBuf);
  ImGui::TextDisabled("projects/");
  ImGui::SameLine(0, Em(2));
  ImGui::SetNextItemWidth(Em(-100.f));
  ImGui::InputTextWithHint("##saveas", saveAsHint.c_str(),
                           projectSaveAsBuf, sizeof(projectSaveAsBuf));
  ImGui::SameLine();
  if (ImGui::Button("Save As", ImVec2(Em(90), 0))) {
    std::string target = ResolveProjectPath(
      projectSaveAsBuf[0] != '\0' ? projectSaveAsBuf : saveAsHint.c_str());
    std::strncpy(projectFileBuf, target.c_str(), sizeof(projectFileBuf) - 1);
    projectFileBuf[sizeof(projectFileBuf) - 1] = '\0';
    if (cb.saveProject) cb.saveProject();
    RescanProjects();
  }

  // ── Load ──
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  ImGui::AlignTextToFramePadding();
  ImGui::Text("Load Project");
  ImGui::SameLine();
  if (ImGui::Button("Rescan##projpanel")) RescanProjects();
  ImGui::TextDisabled("Loading replaces the current scene — save first!");
  ImGui::BeginChild("##panelProjects", ImVec2(0, Em(200)), true);
  if (projectList.empty()) {
    ImGui::TextDisabled("No projects found in the projects/ directory.");
  } else {
    int clicked = DrawProjectCards(projectList);
    if (clicked >= 0 && cb.loadProject)
      cb.loadProject(projectList[clicked].file);
  }
  ImGui::EndChild();

  ImGui::TextDisabled("projects/");
  ImGui::SameLine(0, Em(2));
  FilePickerInput("##panelloadpath", loadPathBuf, sizeof(loadPathBuf),
                  "my_project", ListProjectEntries(),
                  ImGui::GetContentRegionAvail().x - 200.0f);
  ImGui::SameLine();
  if (ImGui::Button("Browse...##panel", ImVec2(Em(95), 0))) {
    if (ZenityPickFile(loadPathBuf, sizeof(loadPathBuf), "Load Project"))
      StripProjectsPrefix(loadPathBuf);
  }
  ImGui::SameLine();
  if (ImGui::Button("Load##panel", ImVec2(Em(90), 0)) && loadPathBuf[0] != '\0') {
    if (cb.loadProject) cb.loadProject(ResolveProjectPath(loadPathBuf));
  }

  ImGui::End();
}

// ─────────────────────────────────────────────────────────────────────────────
// Blackbody colour helper (shared between spawn panel and inspector)
// ─────────────────────────────────────────────────────────────────────────────
static void BlackbodyColor(float t, float& r, float& g, float& b) {
  if (t < 1000.f) { r = 0; g = 0; b = 0; return; }
  if (t <= 6600.f) {
    r = 1.0f;
    g = std::max(0.0f, std::min(1.0f, 0.39008157876f * std::log(t/100.f) - 0.63184144f));
    b = (t <= 1900.f) ? 0.0f
      : std::max(0.0f, std::min(1.0f, 0.54320678f * std::log(t/100.f - 10.f) - 1.196254f));
  } else {
    r = std::max(0.0f, std::min(1.0f, 329.698727f * std::pow(t/100.f - 60.f, -0.13320f) / 255.f));
    g = std::max(0.0f, std::min(1.0f, 288.122169f * std::pow(t/100.f - 60.f, -0.07551f) / 255.f));
    b = 1.0f;
  }
}

// ── Helper: extract a numeric size hint from formation filenames ──
// Handles patterns like "milky_way_5k.json" → 5000, "milky_way_1m.json" → 1000000
static int extractParticleCount(const std::string& name) {
  // Find the last segment before ".json" that looks like a number+suffix
  auto dot = name.rfind('.');
  if (dot == std::string::npos) dot = name.size();
  // Walk backwards from dot to find the numeric part
  auto us = name.rfind('_', dot);
  if (us == std::string::npos) return 0;
  std::string token = name.substr(us + 1, dot - us - 1); // e.g. "5k", "100k", "1m", "simple"
  if (token.empty()) return 0;
  char suffix = token.back();
  int multiplier = 1;
  if (suffix == 'k' || suffix == 'K') { multiplier = 1000; token.pop_back(); }
  else if (suffix == 'm' || suffix == 'M') { multiplier = 1000000; token.pop_back(); }
  try { return std::stoi(token) * multiplier; } catch (...) { return 0; }
}

// ── Helper: scan templates/formations/ for .json files ──
static std::vector<std::string> ScanFormationFiles() {
  std::vector<std::string> files;
  const std::string dir = "templates/formations";
  if (!std::filesystem::exists(dir)) return files;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".json")
      files.push_back(entry.path().filename().string());
  }
  // Sort by particle count (extracted from filename), then alphabetically as tiebreak
  std::sort(files.begin(), files.end(), [](const std::string& a, const std::string& b) {
    int ca = extractParticleCount(a);
    int cb = extractParticleCount(b);
    if (ca != cb) return ca < cb;
    return a < b;
  });
  return files;
}

std::vector<std::string> Renderer::ListFormationFiles() { return ScanFormationFiles(); }

static std::vector<std::string> ScanModelFiles() {
  std::vector<std::string> files;
  const std::string dir = "models";
  if (!std::filesystem::exists(dir)) return files;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (!entry.is_regular_file()) continue;
    std::string ext = entry.path().extension().string();
    for (auto& c : ext) c = (char)std::tolower((unsigned char)c);
    if (ext == ".obj") files.push_back(entry.path().filename().string());
  }
  std::sort(files.begin(), files.end());
  return files;
}

static std::vector<std::string> ScanTextureFiles() {
  std::vector<std::string> files;
  const std::string dir = "assets";
  if (!std::filesystem::exists(dir)) return files;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (!entry.is_regular_file()) continue;
    std::string ext = entry.path().extension().string();
    for (auto& c : ext) c = (char)std::tolower((unsigned char)c);
    if (ext == ".jpg" || ext == ".jpeg" || ext == ".png")
      files.push_back(entry.path().filename().string());
  }
  std::sort(files.begin(), files.end());
  return files;
}

// "earth_nightmap.jpg" → "Earth Nightmap"
static std::string PrettyTexLabel(const std::string& filename) {
  std::string s = filename.substr(0, filename.find_last_of('.'));
  bool newWord = true;
  for (auto& c : s) {
    if (c == '_' || c == '-') { c = ' '; newWord = true; }
    else if (newWord) { c = (char)std::toupper((unsigned char)c); newWord = false; }
  }
  return s;
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawUI  — master call: fullscreen dockspace + programmatic layout + all panels
// ─────────────────────────────────────────────────────────────────────────────
// Scene scale: near/far clip planes, focus distance and the deep-zoom forward
// target, over EVERYTHING in the scene. MUST run before objects draw each frame
// (see the early call in the main loop) — computing it after they drew made the
// clip planes lag one frame behind a fast camera, so a zoomed-in surface was
// clipped for a frame while its atmosphere shell still showed ("clouds, then the
// planet") and objects appeared to teleport during animation playback.
void Renderer::UpdateSceneScale(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds,
                                const std::vector<int>* only, const std::vector<FarBody>* far) {
  // ── Adaptive near plane: 10% of the nearest object's surface distance ──
  // ── Scene scale: the nearest SURFACE, over EVERYTHING in the scene ────────
  // One rule for every project. This used to consider only physics objects,
  // and the camera-speed fallback below then skipped clouds entirely whenever
  // a single planet existed — so one distant planet dropped into a universe
  // drove the speed for 3555 galaxies, and a universe with no planets left
  // the near plane at 0.05 AU, which swallowed any true-scale planet whole.
  // A planet, a galaxy and a hand-made cloud are all just "something with a
  // surface at a distance" here.
  double nearestSurface = 1e30;
  bool   nearestIsField  = false;   // nearest thing is a diffuse cloud/galaxy
  double largestFieldRad = 0.0;
  // Forward (screen-centre) target for the deep zoom: the nearest object the
  // camera's forward ray actually passes through. Solids give the surface
  // distance (asymptote at the surface); diffuse clouds/galaxies give the
  // CENTRE depth (so a zoom flies INTO them). See applyZoom/dollyForward.
  const double fwd[3] = { -(double)camMatrix[6], -(double)camMatrix[7], -(double)camMatrix[8] };
  double fwdBestEntry = 1e30, fwdDist = -1.0, fwdRad = 0.0;
  auto considerForward = [&](double rx, double ry, double rz, double radius, bool diffuse) {
    if (!(radius > 0.0)) return;
    const double tc = rx*fwd[0] + ry*fwd[1] + rz*fwd[2];
    if (tc <= 0.0) return;                                  // behind the camera
    const double perp2 = (rx*rx + ry*ry + rz*rz) - tc*tc;
    if (perp2 >= radius*radius) return;                     // ray misses this object
    const double entry = tc - std::sqrt(radius*radius - perp2);
    if (entry < fwdBestEntry) {
      fwdBestEntry = entry;
      fwdDist = diffuse ? tc : entry;                       // diffuse: centre; solid: surface
      fwdRad  = radius;
    }
  };
  {
    for (auto& o : physicsObjects) {
      if (o.inertSlot()) continue;
      // Frame origin differenced first, exact offset added after.
      double dx = (o.data.position.x - gCamAnchor[0]) + cameraTranslate[0] + o.localOffset.x;
      double dy = (o.data.position.y - gCamAnchor[1]) + cameraTranslate[1] + o.localOffset.y;
      double dz = (o.data.position.z - gCamAnchor[2]) + cameraTranslate[2] + o.localOffset.z;
      const double orad = (double)(o.renderRadius() * activeSizeExag());
      double d  = std::sqrt(dx*dx + dy*dy + dz*dz) - orad;
      if (d < nearestSurface) { nearestSurface = d; nearestIsField = false; }
      considerForward(dx, dy, dz, orad, false);
    }
    const size_t nLoop = only ? only->size() : clouds.size();
    for (size_t li = 0; li < nLoop; ++li) {
      const size_t ci = only ? (size_t)(*only)[li] : li;
      if (ci >= clouds.size()) continue;
      const auto& cl = clouds[ci];
      if (!cl) continue;
      const RenderedObject& ro = cl->renderedObject;
      const double cx = (cl->position.x - gCamAnchor[0]) + cameraTranslate[0];
      const double cy = (cl->position.y - gCamAnchor[1]) + cameraTranslate[1];
      const double cz = (cl->position.z - gCamAnchor[2]) + cameraTranslate[2];
      if (ro.isStarfield && !ro.starChunks.empty()) {
        // Per chunk, so a galaxy you are INSIDE reports its own local scale
        // rather than the distance to its far side.
        for (const auto& sc : ro.starChunks) {
          const double dx = cx + sc.center.x, dy = cy + sc.center.y, dz = cz + sc.center.z;
          double d = std::sqrt(dx*dx + dy*dy + dz*dz) - (double)sc.extent;
          if (d < sc.extent * 0.25) d = sc.extent * 0.25;   // inside: use its own size
          if (d < nearestSurface) { nearestSurface = d; nearestIsField = true; }
          largestFieldRad = std::max(largestFieldRad, (double)sc.extent);
          considerForward(dx, dy, dz, (double)sc.extent, true);
        }
      } else {
        dvec3 cen; double rad = 1.0;
        cl->boundsEstimate(cen, rad);
        const double dx = (cen.x - gCamAnchor[0]) + cameraTranslate[0];
        const double dy = (cen.y - gCamAnchor[1]) + cameraTranslate[1];
        const double dz = (cen.z - gCamAnchor[2]) + cameraTranslate[2];
        double d = std::sqrt(dx*dx + dy*dy + dz*dz) - rad;
        if (d < rad * 0.25) d = rad * 0.25;
        if (d < nearestSurface) { nearestSurface = d; nearestIsField = true; }
        largestFieldRad = std::max(largestFieldRad, rad);
        considerForward(dx, dy, dz, rad, true);
      }
    }
    // The sleeping galaxies, from the list: the same sums as the chunk above.
    if (only && far) for (const FarBody& fb : *far) {
      const double dx = (fb.pos.x - gCamAnchor[0]) + cameraTranslate[0] + fb.off.x;
      const double dy = (fb.pos.y - gCamAnchor[1]) + cameraTranslate[1] + fb.off.y;
      const double dz = (fb.pos.z - gCamAnchor[2]) + cameraTranslate[2] + fb.off.z;
      double d = std::sqrt(dx*dx + dy*dy + dz*dz) - (double)fb.ext;
      if (d < fb.ext * 0.25) d = fb.ext * 0.25;
      if (d < nearestSurface) { nearestSurface = d; nearestIsField = true; }
      largestFieldRad = std::max(largestFieldRad, (double)fb.ext);
      considerForward(dx, dy, dz, (double)fb.ext, true);
    }
    if (nearestSurface > 1e29) nearestSurface = 3.0;   // empty scene
    // Adaptive planes. The FAR plane used to be a fixed 1e10, so with a near of
    // ~0.05 the ratio was 2e11 → only ~15 depth buckets across a planet, and its
    // back hemisphere z-fought through the front at the limb when deeply zoomed
    // (streaks/holes). Scaling far to the scene keeps the ratio small → hundreds
    // of depth levels, no z-fight, no back-face culling needed. Galaxies/clouds
    // draw with GL_DEPTH_CLAMP so a smaller far never clips them.
    // The floor is 1e-9 AU (150 m): at the old 1e-7 (15 km) the near plane was
    // as large as a small moon, so one could not be approached at all.
    RenderedObject::sZNear = (float)std::clamp(nearestSurface * 0.1, 1e-9, 0.5);
    RenderedObject::sZFar  = (float)std::clamp(nearestSurface * 1.0e5, 1.0e3, 1.0e10);
    forwardTargetDist = (fwdDist > 0.0) ? (float)fwdDist : -1.0f;
    forwardTargetRad  = (float)fwdRad;
  }

  // ── Focus distance (drives distance-adaptive camera speed) ──
  // Selected object wins; with nothing selected, fall back to the nearest
  // object's surface so open-space flight speeds up with remoteness
  // (crossing the galaxy deselected is as fast as it would be focused).
  focusDistance = -1.0f;
  auto focusRel = [&](const dvec3& r) {
    focusDistance = (float)std::sqrt(r.x*r.x + r.y*r.y + r.z*r.z);
  };
  auto focusFrom = [&](const dvec3& p) {
    double dx = (p.x - gCamAnchor[0]) + cameraTranslate[0];
    double dy = (p.y - gCamAnchor[1]) + cameraTranslate[1];
    double dz = (p.z - gCamAnchor[2]) + cameraTranslate[2];
    focusDistance = (float)std::sqrt(dx*dx + dy*dy + dz*dz);
  };
  int camSel = SelectedCameraIndex();
  int cloudSel = (selectedIdx <= -2 && selectedIdx > -kCameraSelBase) ? -(selectedIdx + 2) : -1;
  if (selectedIdx >= 0 && selectedIdx < (int)physicsObjects.size()) {
    focusRel(CameraRelative(physicsObjects[selectedIdx].data.position,
                            physicsObjects[selectedIdx].localOffset));
  } else if (camSel >= 0 && camSel < (int)sceneCameras.size()) {
    focusFrom(sceneCameras[camSel].position);
  } else if (cloudSel >= 0 && cloudSel < (int)clouds.size()) {
    focusFrom(dvec3(clouds[cloudSel]->position));
  } else {
    // Nothing selected: the SCENE's own scale. One rule for every project —
    // the nearest surface, whether that is a planet, a galaxy or a hand-made
    // cloud. This used to be "nearest planet if any planet exists, else scan
    // clouds", so a single far-away planet in a universe set the speed for
    // 3555 galaxies and approaching one never slowed you down.
    double scale = std::max(nearestSurface, 1e-9);   // was 1e-6: too coarse beside a 15 km moon
    // Standing inside a diffuse field, the nearest surface is a poor scale for
    // TRAVEL — crossing it would take tens of thousands of keypresses. Allow
    // field-scale movement, but only when a field really is the closest thing;
    // next to a planet the planet still wins.
    if (nearestIsField) scale = std::max(scale, largestFieldRad * 0.02);
    focusDistance = (float)scale;
  }
  if (std::getenv("SCALE_DEBUG")) {
    static int n = 0;
    if ((n++ % 40) == 0)
      std::cerr << "[scale] focusDistance " << focusDistance
                << "  nearestSurface " << nearestSurface
                << "  nearest is " << (nearestIsField ? "field" : "planet")
                << "  zNear " << RenderedObject::sZNear << "\n";
  }
}

void Renderer::DrawUI(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds, const SceneCallbacks& cb) {
  // Exploration has no panels, no dock, no gizmo and no picking — returning
  // here is what makes clicking a planet do nothing: the pick code never runs.
  if (exploring()) { ImGui::GetStyle().Alpha = 1.0f; DrawPanelsLeaving(); DrawExplorationUI(physicsObjects, clouds, cb); return; }
  // Scene scale (near/far, focusDistance, forward zoom target) was already
  // computed before the objects drew this frame (main loop) — the UI panels
  // below read those members. Not recomputed here: in a universe this scan is
  // over thousands of chunks, so running it once per frame matters.

  // ── Fullscreen DockSpace ──
  ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(viewport->WorkPos);
  ImGui::SetNextWindowSize(viewport->WorkSize);
  ImGui::SetNextWindowViewport(viewport->ID);
  ImGuiWindowFlags dockFlags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar
    | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
    | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus
    | ImGuiWindowFlags_NoBackground;
  const bool floating = PanelsFloat();
  if (floating) dockFlags |= ImGuiWindowFlags_NoInputs;      // nothing is docked in it: the mouse goes through to the scene
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::Begin("##DockSpaceHost", nullptr, dockFlags);
  ImGui::PopStyleVar(3);

  // ── Legacy-units warning (loaded a pre-v2 project file) ──
  if (showLegacyUnitsWarning) {
    ImGui::OpenPopup("Outdated Project File");
    showLegacyUnitsWarning = false;
  }
  if (ImGui::BeginPopupModal("Outdated Project File", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                       "This project predates the real-unit system.");
    ImGui::TextDisabled("Its masses, distances and velocities use old made-up\n"
                        "units (AU / solar masses / years expected) and will\n"
                        "behave incorrectly. Re-create the scene and save it\n"
                        "again to upgrade it.");
    ImGui::Spacing();
    if (ImGui::Button("OK", ImVec2(Em(120), 0)))
      ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }

  ImGuiID dockspace_id = ImGui::GetID("MainDockSpace");

  if (floating) LayoutFloatingPanels(dockspace_id);
  else {
  // Rebuild layout when editor viewport mode is toggled
  if (editorViewport != prevEditorViewport) {
    prevEditorViewport  = editorViewport;
    dockLayoutInitialized = false;
    // The tab that was open under the scene stays open.
    for (const char* n : {"CLI", "Text Editor"})
      if (const ImGuiWindow* w = ImGui::FindWindowByName(n); w && w->DockIsActive && w->DockTabIsVisible) bottomTabNext = n;
  }

  ImGuiDockNodeFlags dsFlags = editorViewport
    ? ImGuiDockNodeFlags_None
    : ImGuiDockNodeFlags_PassthruCentralNode;
  ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), dsFlags);

  // ── Build programmatic layout on first frame (or after mode toggle/reset) ──
  if (!dockLayoutInitialized) {
    dockLayoutInitialized = true;
    focusInspectorNext    = true;
    if (!bottomTabNext) bottomTabNext = "Timeline";

    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace_id, viewport->WorkSize);

    ImGuiID dock_main = dockspace_id;

    ImGuiID dock_top;
    ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Up, 0.055f, &dock_top, &dock_main);

    ImGuiID dock_left;
    ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Left, 0.17f, &dock_left, &dock_main);

    ImGuiID dock_right;
    ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, 0.24f, &dock_right, &dock_main);

    // Centre: timeline strip under the viewport
    ImGuiID dock_center_bottom;
    ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Down, 0.33f, &dock_center_bottom, &dock_main);

    // Left column: Scene / Cinematic View (spawning is a popout: "Spawn New")
    ImGuiID dock_left_bottom;
    ImGui::DockBuilderSplitNode(dock_left, ImGuiDir_Down, 0.31f, &dock_left_bottom, &dock_left);

    ImGui::DockBuilderDockWindow("Controls",           dock_top);
    ImGui::DockBuilderDockWindow("Scene",              dock_left);
    ImGui::DockBuilderDockWindow("Cinematic View",     dock_left_bottom);
    // Inspector + Rendering Settings share one node as tabs
    ImGui::DockBuilderDockWindow("Inspector",          dock_right);
    ImGui::DockBuilderDockWindow("Rendering",          dock_right);
    ImGui::DockBuilderDockWindow("Camera",             dock_right);
    // Bottom strip, full width: the timeline, with the text editor and the CLI
    // as tabs beside it. Nothing but the scene goes in the centre, so with
    // Viewport off the scene shows there, under the UI.
    ImGui::DockBuilderDockWindow("Timeline",           dock_center_bottom);
    ImGui::DockBuilderDockWindow("Text Editor",        dock_center_bottom);
    ImGui::DockBuilderDockWindow("CLI",                dock_center_bottom);
    if (editorViewport)
      ImGui::DockBuilderDockWindow("Viewport", dock_main);

    ImGui::DockBuilderFinish(dockspace_id);
  }
  }

  ImGui::End(); // DockSpaceHost

  // ── Draw all panels ──
  DrawControlsPanel(cb);
  DrawTimeline(physicsObjects, clouds, cb);
  DrawSpawnPanel(cb);
  DrawSceneHierarchy(physicsObjects, clouds, cb);
  DrawInspector(physicsObjects, clouds, cb);
  DrawRenderingSettings(cb);
  DrawCameraPanel();
  DrawProjectPanel(cb);
  DrawUniversePanel();
  DrawSettingsPanel();
  DrawTextEditor();
  DrawCliPanel();
  // After a layout (re)build, select the default tab in each shared dock:
  // Timeline at the bottom, Inspector on the right
  if (bottomTabNext && !floating) { ImGui::SetWindowFocus(bottomTabNext); bottomTabNext = nullptr; }
  if (focusInspectorNext) {
    if (editorViewport && !floating) ImGui::SetWindowFocus("Viewport");
    ImGui::SetWindowFocus("Inspector");
    focusInspectorNext = false;
  }
  if (floating) RestorePanelTabs();
  DrawPipWindow();
  if (floating) DrawFoldedPanels();
  if (floating && selectedIdx != -1) DrawHideButton();
  if (ghostDragActive) DrawGhostObject();
  DrawQuitDialog(cb);

  // ── Editor viewport window ──────────────────────────────────────────────────
  if (editorViewport) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    BeginPanel(kPanViewport, "Viewport",
               ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
               (floating ? ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus : 0));
    ImGui::PopStyleVar();

    ImVec2 avail = ImGui::GetContentRegionAvail();
    int newW = (int)avail.x;
    int newH = (int)avail.y;

    if (newW > 0 && newH > 0) {
      vpWidth  = newW;
      vpHeight = newH;

      // Fill the content area with a click-absorbing button (no scroll/drag interference)
      ImVec2 cursor = ImGui::GetCursorScreenPos();
      ImGui::InvisibleButton("##vp_img", avail,
                             ImGuiButtonFlags_MouseButtonLeft |
                             ImGuiButtonFlags_MouseButtonRight);
      viewportHovered = ImGui::IsItemHovered();

      if (vpColorTex && vpFboW > 0 && vpFboH > 0) {
        // Center the FBO image (which maintains the screen aspect) within the available area
        float offX = (avail.x - (float)vpFboW) * 0.5f;
        float offY = (avail.y - (float)vpFboH) * 0.5f;
        ImVec2 imgMin(cursor.x + offX, cursor.y + offY);
        ImVec2 imgMax(imgMin.x + (float)vpFboW, imgMin.y + (float)vpFboH);
        // Save for WorldToScreen / gizmo overlay
        sceneImageOffX = imgMin.x;
        sceneImageOffY = imgMin.y;
        ImGui::GetWindowDrawList()->AddImage(
          (ImTextureID)(intptr_t)vpColorTex,
          imgMin, imgMax,
          ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f));
      }
    }
    ImGui::End();
  }

  // ── "Image saved" dialog (same style as quit dialog) ──
  if (showImgSavedDialog) {
    ImGuiIO& io = ImGui::GetIO();
    ImVec2 centre(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
    ImGui::SetNextWindowPos(centre, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(Em(340), Em(140)), ImGuiCond_Always);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize
                           | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar
                           | ImGuiWindowFlags_NoDocking;
    ImGui::Begin("Image Saved##isd", nullptr, flags);

    ImGui::TextWrapped("Saved: %s", imgSavedPath);
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    float bw = 95.f;
    float windowW = ImGui::GetWindowSize().x;
    ImGui::SetCursorPosX((windowW - bw) * 0.5f);
    if (ImGui::Button("OK", ImVec2(bw, 30))) {
      showImgSavedDialog = false;
    }

    ImGui::End();
  }

  // ── Recording summary modal ──
  if (bench.showSummary) {
    ImGuiIO& io = ImGui::GetIO();
    ImVec2 centre(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
    ImGui::SetNextWindowPos(centre, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(Em(360), 0), ImGuiCond_Always);

    ImGuiWindowFlags mflags = ImGuiWindowFlags_NoMove   | ImGuiWindowFlags_NoResize
                            | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking
                            | ImGuiWindowFlags_AlwaysAutoResize;
    ImGui::Begin("Recording Complete##benchsummary", nullptr, mflags);

    const char* methodLabel[] = { "Simple", "Geodesic", "Geodesic Acyclic" };
    const char* mLabel = (bench.sumMethod >= 0 && bench.sumMethod <= 2)
                          ? methodLabel[bench.sumMethod] : "?";

    ImGui::TextDisabled("File");        ImGui::SameLine(Em(110)); ImGui::TextWrapped("%s", bench.sumFile);
    ImGui::TextDisabled("Resolution");  ImGui::SameLine(Em(110)); ImGui::Text("%dx%d", bench.sumWidth, bench.sumHeight);
    ImGui::TextDisabled("Method");      ImGui::SameLine(Em(110)); ImGui::Text("%s", mLabel);
    ImGui::TextDisabled("Objects (RT)");ImGui::SameLine(Em(110)); ImGui::Text("%d", bench.sumObjects);
    ImGui::Separator();
    ImGui::TextDisabled("Frames");      ImGui::SameLine(Em(110));
    ImGui::Text("%d  (%.1fs @ %d fps)", bench.sumFrames,
                bench.sumFrames / (double)(recordFps > 0 ? recordFps : 30), recordFps);
    ImGui::TextDisabled("Wall time");   ImGui::SameLine(Em(110)); ImGui::Text("%.1fs", bench.sumWallSecs);
    ImGui::TextDisabled("Avg dispatch");ImGui::SameLine(Em(110)); ImGui::Text("%.1f ms/frame", bench.sumAvgDispatchMs);
    ImGui::TextDisabled("Avg fps");     ImGui::SameLine(Em(110)); ImGui::Text("%.2f", bench.sumAvgFps);
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    float bw2 = 95.f;
    ImGui::SetCursorPosX((ImGui::GetWindowSize().x - bw2) * 0.5f);
    if (ImGui::Button("OK##benchok", ImVec2(bw2, 28)))
      bench.showSummary = false;

    ImGui::End();
  }

  // Gizmo + click-to-select only make sense over the rasterized view —
  // the raytraced view uses its own projection (and bends light).
  ImDrawList* sceneDl = SceneDrawList();
  if (editorViewport) sceneDl->PushClipRect(ImVec2(sceneImageOffX, sceneImageOffY), ImVec2(sceneImageOffX + (float)sceneRenderW, sceneImageOffY + (float)sceneRenderH));
  if (!cinematicFullscreen) DrawCameraFrustums();
  DrawGizmoAndPick(physicsObjects, clouds);
  if (editorViewport) sceneDl->PopClipRect();

  // Deferred quick-menu delete: run after every panel has drawn, so nothing is
  // iterating the list we are about to modify.
  if (universeRegenPending) {
    universeRegenPending = false;
    if (universeRegenerate) universeRegenerate(universeForm);
    selectedIdx = -1; ghostSelActive = false; hoverIdx = -1; ctxMenuIdx = -1; lastCloudIdx = -99; ++uniListStamp;
    quickDeletePending = false;
  }
  if (quickDeletePending) {
    quickDeletePending = false;
    int target = quickDeleteIdx;
    if (target >= 0) {
      if (cb.deleteObject) cb.deleteObject(target);
    } else if (target <= -2 && target > -kCameraSelBase) {
      if (cb.deleteCloud) cb.deleteCloud(-target - 2);
      lastCloudIdx = -99;
    }
    selectedIdx    = -1;
    quickDeleteIdx = -1;
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// WorldToScreen / gizmo helpers
// ─────────────────────────────────────────────────────────────────────────────

// Point-to-line-segment distance in 2D (screen space).
static float pointToSegDist(ImVec2 p, ImVec2 a, ImVec2 b) {
  float dx = b.x - a.x, dy = b.y - a.y;
  float len2 = dx*dx + dy*dy;
  if (len2 < 1.0f) {
    float ex = p.x - a.x, ey = p.y - a.y;
    return std::sqrt(ex*ex + ey*ey);
  }
  float t = ((p.x - a.x)*dx + (p.y - a.y)*dy) / len2;
  if (t < 0.0f) t = 0.0f; else if (t > 1.0f) t = 1.0f;
  float cx = a.x + t*dx, cy = a.y + t*dy;
  float ex = p.x - cx, ey = p.y - cy;
  return std::sqrt(ex*ex + ey*ey);
}

// Draw a coloured line with a filled arrowhead at the tip.
static void drawGizmoArrow(ImDrawList* dl, ImVec2 base, ImVec2 tip, ImU32 col, float lineW) {
  dl->AddLine(base, tip, col, lineW);
  float dx = tip.x - base.x, dy = tip.y - base.y;
  float len = std::sqrt(dx*dx + dy*dy);
  if (len < 2.0f) return;
  dx /= len; dy /= len;
  float px = -dy, py = dx;
  const float hL = 10.0f, hW = 5.0f;
  ImVec2 p0 = tip;
  ImVec2 p1 = {tip.x - hL*dx + hW*px, tip.y - hL*dy + hW*py};
  ImVec2 p2 = {tip.x - hL*dx - hW*px, tip.y - hL*dy - hW*py};
  dl->AddTriangleFilled(p0, p1, p2, col);
}

// Project a world-space point to absolute screen coordinates.
// Returns false if the point is behind the camera.
// Project a position ALREADY expressed relative to the camera. Overlay
// geometry (gizmo arrows, rotate rings) must be built in this frame: an
// offset added to an ABSOLUTE world position quantises to that position's
// ULP — 0.5 AU at 2.6e15 AU — while a gizmo 8 AU from the camera has offsets
// of ~0.4 AU, so every ring point collapsed onto the same grid and the gizmo
// rendered as a staircase. In the camera-relative frame the offsets are
// large compared to the ULP, so the geometry is exact.
bool Renderer::RelToScreen(dvec3 rel, float& sx, float& sy) {
  if (sceneRenderW <= 0 || sceneRenderH <= 0) return false;

  float px = (float)rel.x;
  float py = (float)rel.y;
  float pz = (float)rel.z;

  // Apply view rotation: each row of camMatrix dotted with p gives camera-space coords.
  float vx = camMatrix[0]*px + camMatrix[1]*py + camMatrix[2]*pz;
  float vy = camMatrix[3]*px + camMatrix[4]*py + camMatrix[5]*pz;
  float vz = camMatrix[6]*px + camMatrix[7]*py + camMatrix[8]*pz;

  float clipW = -vz;
  if (clipW <= 1e-10f) return false;   // just "in front of camera" (true-scale planets get very close)

  float fovy   = zoom * (float)M_PI / 180.0f;
  float f      = 1.0f / std::tan(fovy * 0.5f);
  float aspect = (float)sceneRenderW / (float)sceneRenderH;

  float ndcX = (f / aspect) * vx / clipW;
  float ndcY = f * vy / clipW;

  sx = (ndcX + 1.0f) * 0.5f * (float)sceneRenderW + sceneImageOffX;
  sy = (1.0f - ndcY) * 0.5f * (float)sceneRenderH + sceneImageOffY;
  return true;
}

bool Renderer::WorldToScreen(dvec3 pos, float& sx, float& sy) {
  return RelToScreen(CameraRelative(pos), sx, sy);
}

static void FrameDot(ImDrawList* dl, ImVec2 c, float r);
static void FrameDotInline();
extern const char* const kFrameTip;

// What the camera goes along with, marked in the scene: a bright green dot
// where it is, or over it once it is a disc of some size, with its name.
void Renderer::DrawFrameMarker(std::vector<PhysicsObject>& physicsObjects,
                               std::vector<std::unique_ptr<CloudObject>>& clouds) {
  dvec3 rel; double rad = 0.0; std::string name; bool named = false;
  if (exploreLockObj >= 0 && exploreLockObj < (int)physicsObjects.size()) {
    const PhysicsObject& o = physicsObjects[(size_t)exploreLockObj];
    if (o.inertSlot()) return;
    rel = CameraRelative(o.data.position, o.localOffset);
    rad = (double)o.renderRadius() * activeSizeExag();
    name = o.name;
    named = highlightMode == 0 && selectedIdx == exploreLockObj;     // its highlight names it
  } else if (const int ci = FrameCloud(); ci >= 0 && ci < (int)clouds.size() && clouds[(size_t)ci]) {
    rel = CameraRelative(clouds[(size_t)ci]->position);
    name = clouds[(size_t)ci]->name.empty() ? "Cloud " + std::to_string(ci) : clouds[(size_t)ci]->name;
  } else return;
  float x, y;
  if (!RelToScreen(rel, x, y)) return;
  ImDrawList* dl = SceneDrawList();
  dl->PushClipRect(ImVec2(sceneImageOffX, sceneImageOffY), ImVec2(sceneImageOffX + (float)sceneRenderW, sceneImageOffY + (float)sceneRenderH));
  const double d = std::sqrt(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z);
  const double px = rad > 0.0 && d > rad ? std::asin(rad / d) * sceneRenderH * 0.5 / std::tan(zoom * M_PI / 360.0) : rad > 0.0 ? 1e9 : 0.0;
  const float r = Em(5.0f), th = ImGui::GetTextLineHeight();
  const bool  disc = px > 10.0;
  if (!disc) FrameDot(dl, ImVec2(x, y), r);
  if (!named) {
    const ImVec2 ts = ImGui::CalcTextSize(name.c_str());
    ImVec2 tp(x + r + Em(6), y - ts.y * 0.5f);
    if (disc) {
      tp = ImVec2(x - ts.x * 0.5f + r, std::max(y - (float)std::min(px, 1e6) - th - Em(6), sceneImageOffY + Em(40)));
      FrameDot(dl, ImVec2(tp.x - r - Em(4), tp.y + th * 0.5f), r * 0.8f);
    }
    dl->AddText(ImVec2(tp.x + 1, tp.y + 1), IM_COL32(0, 0, 0, 200), name.c_str());
    dl->AddText(tp, IM_COL32(215, 255, 220, 235), name.c_str());
  }
  dl->PopClipRect();
}

// Where what is drawn ON the scene goes (gizmo, outlines, names): over the
// picture and under every panel. With the Viewport panel open the picture is in
// that panel, and so is this.
ImDrawList* Renderer::SceneDrawList() const {
  if (editorViewport)
    if (const ImGuiWindow* w = ImGui::FindWindowByName("Viewport"); w && w->Active && !w->Hidden) return w->DrawList;
  return ImGui::GetBackgroundDrawList();
}

// Draw the translate gizmo for the selected object and handle click-to-select.
void Renderer::DrawGizmoAndPick(std::vector<PhysicsObject>& physicsObjects,
                                std::vector<std::unique_ptr<CloudObject>>& clouds) {
  if (sceneRenderW <= 0 || sceneRenderH <= 0) return;

  ImGuiIO&   io = ImGui::GetIO();
  ImDrawList* dl = SceneDrawList();

  // Release drag when mouse button is up
  if (gizmoDragging && !ImGui::IsMouseDown(0))
    gizmoDragging = false;

  bool gizmoConsumedClick = false;

  // Resolve the gizmo target: a physics object (selectedIdx>=0) OR a cloud
  // (selectedIdx<=-2). Both expose a centre position and a rotation to edit.
  dvec3  pos{};
  vec3*  rotPtr = nullptr;
  bool   haveTarget = false;
  PhysicsObject* selObj = nullptr;
  CloudObject*   selCloud = nullptr;
  SceneCamera*   selCam = nullptr;
  if (selectedIdx >= 0 && selectedIdx < (int)physicsObjects.size()) {
    selObj = &physicsObjects[selectedIdx];
    pos = selObj->truePosition();
    rotPtr = &selObj->rotationDeg;
    haveTarget = true;
  } else if (selectedIdx <= -kCameraSelBase) {
    int ci = SelectedCameraIndex();
    if (ci >= 0 && ci < (int)sceneCameras.size()) {
      selCam = &sceneCameras[ci];
      pos = selCam->position;
      rotPtr = &selCam->rotationDeg;
      haveTarget = true;
    }
  } else if (selectedIdx <= -2) {
    int ci = -(selectedIdx + 2);
    if (ci >= 0 && ci < (int)clouds.size()) {
      selCloud = clouds[ci].get();
      pos = dvec3(selCloud->position);
      rotPtr = &selCloud->rotationDeg;
      haveTarget = true;
    }
  }
  // Write a new centre position back to whichever target is selected
  auto writePos = [&](const dvec3& p) {
    pos = p;
    if (selObj) {
      // Shift the frame ORIGIN so truePosition() becomes p; the local offset —
      // a planet's position in its system — is preserved, not flattened away.
      selObj->data.position = dvec3{p.x - selObj->localOffset.x,
                                    p.y - selObj->localOffset.y,
                                    p.z - selObj->localOffset.z};
      selObj->renderedObject.coordinates = selObj->data.position;
    }
    else if (selCloud) { selCloud->position = p; }
    else if (selCam) { selCam->position = p; }
  };

  if (haveTarget && (highlightMode != 2 || gizmoDragging)) {
    // Compute view-space depth for this object (needed for sizing and drag scale)
    // ALL gizmo geometry is built here, in the camera-relative frame: adding
    // small offsets to an absolute world position quantises them away at
    // universe scale (that is the "chunky gizmo" on small/near objects).
    const dvec3 posRel = CameraRelative(pos);
    float px_ = (float)posRel.x;
    float py_ = (float)posRel.y;
    float pz_ = (float)posRel.z;
    float vz_ = camMatrix[6]*px_ + camMatrix[7]*py_ + camMatrix[8]*pz_;
    float clipW = -vz_;

    // Any positive depth: the old 0.01 floor hid the gizmo when you got close
    // to a true-scale (tiny) planet — exactly when you want fine control.
    if (clipW > 1e-10f) {
      float fovy = zoom * (float)M_PI / 180.0f;
      float f    = 1.0f / std::tan(fovy * 0.5f);

      // Arrow world-space length: targets ~70 screen pixels regardless of distance
      float arrowLen  = 70.0f * 2.0f * clipW / (f * (float)sceneRenderH);

      // Project base and all three tips
      float bx, by, txX, tyX, txY, tyY, txZ, tyZ;
      bool baseOk = RelToScreen(posRel, bx, by);
      bool okX    = RelToScreen({posRel.x + arrowLen, posRel.y,            posRel.z           }, txX, tyX);
      bool okY    = RelToScreen({posRel.x,            posRel.y + arrowLen, posRel.z           }, txY, tyY);
      bool okZ    = RelToScreen({posRel.x,            posRel.y,            posRel.z + arrowLen}, txZ, tyZ);

      if (baseOk && (showMoveGizmo || showRotateGizmo)) {
        ImVec2 mp = io.MousePos;

        // Build rotate rings (world circles of radius arrowLen, projected) as
        // RUNS that break where a point fails to project. Skipping clipped
        // points but keeping one polyline connected the survivors with
        // straight chords — up close (camera inside the ring radius) half a
        // ring clips and the rest drew as hard 90-degree corners.
        std::vector<std::vector<ImVec2>> rings[3];
        if (showRotateGizmo) {
          constexpr int kSeg = 48;
          for (int a = 0; a < 3; ++a) {
            std::vector<ImVec2> run;
            for (int i = 0; i <= kSeg; ++i) {
              float t = (float)i / kSeg * 2.0f * (float)M_PI;
              float c = std::cos(t) * arrowLen, s = std::sin(t) * arrowLen;
              dvec3 wp = (a == 0) ? dvec3{posRel.x, posRel.y + c, posRel.z + s}
                       : (a == 1) ? dvec3{posRel.x + c, posRel.y, posRel.z + s}
                                  : dvec3{posRel.x + c, posRel.y + s, posRel.z};
              float sx, sy;
              if (RelToScreen(wp, sx, sy)) {
                run.push_back({sx, sy});
              } else if (run.size() > 1) {
                rings[a].push_back(std::move(run));
                run.clear();
              } else {
                run.clear();
              }
            }
            if (run.size() > 1) rings[a].push_back(std::move(run));
          }
        }

        // ── Hover: the ball (size) before the arrows (move) before the rings
        // (rotate), the order they are drawn in; the nearest only among equals ──
        // kind 0 = move (axis 0-2 arrows, 3 = centre free), kind 1 = rotate rings
        int   hovKind = -1, hovAxis = -1;
        if (gizmoDragging) { hovKind = gizmoDragKind; hovAxis = gizmoDragAxis; }
        else if (editorViewport ? viewportHovered : !io.WantCaptureMouse) {      // not through a panel
          float best = 9.0f;
          if (showMoveGizmo) {
            float dC = std::sqrt((mp.x-bx)*(mp.x-bx) + (mp.y-by)*(mp.y-by));
            float dX = okX ? pointToSegDist(mp, {bx,by}, {txX,tyX}) : 1e9f;
            float dY = okY ? pointToSegDist(mp, {bx,by}, {txY,tyY}) : 1e9f;
            float dZ = okZ ? pointToSegDist(mp, {bx,by}, {txZ,tyZ}) : 1e9f;
            if (dX < best) { best = dX; hovKind = 0; hovAxis = 0; }
            if (dY < best) { best = dY; hovKind = 0; hovAxis = 1; }
            if (dZ < best) { best = dZ; hovKind = 0; hovAxis = 2; }
            if (dC < 13.0f && !selCam) { hovKind = 0; hovAxis = 3; }
          }
          if (showRotateGizmo && hovKind < 0) {
            for (int a = 0; a < 3; ++a)
              for (const auto& run : rings[a])
                for (size_t i = 1; i < run.size(); ++i) {
                  float d = pointToSegDist(mp, run[i-1], run[i]);
                  if (d < best) { best = d; hovKind = 1; hovAxis = a; }
                }
          }
        }

        // ── Start drag on click ──
        if (!gizmoDragging && hovKind >= 0 && ImGui::IsMouseClicked(0)) {
          gizmoDragging      = true;
          gizmoDragKind      = hovKind;
          gizmoDragAxis      = hovAxis;
          gizmoSizeBy        = 1.0f;
          gizmoConsumedClick = true;
          ImGui::ClearActiveID();  // drop any half-finished inspector edit
        }

        // ── Apply drag ──
        if (gizmoDragging && gizmoDragKind == 0) {
          if (gizmoDragAxis >= 0 && gizmoDragAxis <= 2) {
            // Axis-constrained move. Reference the arrow TIP (arrowLen away,
            // always ~70px on-screen) so movement scales with distance and the
            // toward-camera axis never jumps.
            static const vec3 kAxes[3] = {{1,0,0},{0,1,0},{0,0,1}};
            vec3  ax = kAxes[gizmoDragAxis];
            float tipSx, tipSy;
            if (RelToScreen({posRel.x+ax.x*arrowLen, posRel.y+ax.y*arrowLen, posRel.z+ax.z*arrowLen},
                            tipSx, tipSy)) {
              float sdx = tipSx - bx, sdy = tipSy - by;
              float slen = std::sqrt(sdx*sdx + sdy*sdy);
              if (slen > 0.5f) {
                float usdx  = sdx / slen, usdy = sdy / slen;
                float t     = io.MouseDelta.x * usdx + io.MouseDelta.y * usdy;
                float worldPerPx = arrowLen / slen;
                writePos({ pos.x + (double)(ax.x * t * worldPerPx),
                           pos.y + (double)(ax.y * t * worldPerPx),
                           pos.z + (double)(ax.z * t * worldPerPx) });
              }
            }
          } else if (gizmoDragAxis == 3) {
            // Size: right or up grows, left or down shrinks, the same share
            // a pixel whatever the size is.
            float k = std::exp((io.MouseDelta.x - io.MouseDelta.y) * 0.01f);
            if (selObj) {
              const bool hole = selObj->shaderType == ObjectType::BlackHole;
              const float was = hole ? selObj->schwarzschildRadius : selObj->visualRadius;
              const float top = selObj->shaderType == ObjectType::Nebula ? 1e9f : 10.0f;
              const float now = std::clamp(was * k, std::min(was, 1e-9f), std::max(was, top));
              if (now != was && was > 0.0f) {
                gizmoSizeBy *= now / was;
                selObj->visualRadius = now;
                if (hole) selObj->schwarzschildRadius = now;
                RenderedObject& ro = selObj->renderedObject;
                if (ro.isFreeMesh()) ro.SetFreeMeshRadius(now * activeSizeExag());
                else                 ro.GenerateMeshSphere(now * activeSizeExag(), 32, 32);
                rtDirty = true;
              }
            } else if (selCloud) {
              dvec3 c; double was = 0.0;
              selCloud->boundsEstimate(c, was);
              if (was > 0.0) k = (float)(std::clamp(was * (double)k, std::min(was, 0.2), std::max(was, 1e12)) / was);
              if (was > 0.0 && k != 1.0f) {
                gizmoSizeBy *= k;
                selCloud->Resize(k);
                cloudForm.scale = selCloud->scale;
                for (FarCache& f : farCache) f.dirty = true;
                for (auto& cards : galaxyCards)               // its kept picture, until it is drawn again
                  if (auto it = cards.find(&selCloud->renderedObject); it != cards.end())
                    for (GalaxyCard::Face& f : it->second.face) { f.hx *= k; f.hy *= k; }
                rtDirty = true;
              }
            }
          }
          // Re-project so the handles track the object during a move
          const dvec3 pr = CameraRelative(pos);
          RelToScreen(pr, bx, by);
          if (okX) RelToScreen({pr.x + arrowLen, pr.y, pr.z}, txX, tyX);
          if (okY) RelToScreen({pr.x, pr.y + arrowLen, pr.z}, txY, tyY);
          if (okZ) RelToScreen({pr.x, pr.y, pr.z + arrowLen}, txZ, tyZ);
        } else if (gizmoDragging && gizmoDragKind == 1 &&
                   gizmoDragAxis >= 0 && gizmoDragAxis <= 2) {
          // Rotate: screen-angular mouse motion about the object centre
          ImVec2 prev = { mp.x - io.MouseDelta.x, mp.y - io.MouseDelta.y };
          float a0 = std::atan2(prev.y - by, prev.x - bx);
          float a1 = std::atan2(mp.y   - by, mp.x   - bx);
          float da = a1 - a0;
          while (da >  (float)M_PI) da -= 2.0f*(float)M_PI;
          while (da < -(float)M_PI) da += 2.0f*(float)M_PI;
          float deg = da * 180.0f / (float)M_PI;
          float* comp = (gizmoDragAxis == 0) ? &rotPtr->x
                      : (gizmoDragAxis == 1) ? &rotPtr->y
                                             : &rotPtr->z;
          *comp = std::fmod(*comp + deg, 360.0f);
        }

        // ── Draw rotate rings (under the arrows) ──
        if (showRotateGizmo) {
          const ImU32 dim[3] = { IM_COL32(180,50,50,180), IM_COL32(50,160,50,180), IM_COL32(70,110,200,180) };
          const ImU32 hot[3] = { IM_COL32(255,130,130,255), IM_COL32(130,255,130,255), IM_COL32(130,160,255,255) };
          for (int a = 0; a < 3; ++a) {
            ImU32 col = (hovKind==1 && hovAxis==a) ? hot[a] : dim[a];
            for (const auto& run : rings[a]) {
              if (run.size() < 2) continue;
              dl->AddPolyline(run.data(), (int)run.size(), col, 0, 2.2f);
            }
          }
        }

        // ── Draw move arrows + centre handle (on top) ──
        if (showMoveGizmo) {
          const float kLineW = 2.5f;
          ImU32 colX = (hovKind==0 && hovAxis==0) ? IM_COL32(255,130,130,255) : IM_COL32(210, 40, 40,255);
          ImU32 colY = (hovKind==0 && hovAxis==1) ? IM_COL32(130,255,130,255) : IM_COL32( 40,190, 40,255);
          ImU32 colZ = (hovKind==0 && hovAxis==2) ? IM_COL32(130,160,255,255) : IM_COL32( 60,110,220,255);
          if (okX) drawGizmoArrow(dl, {bx,by}, {txX,tyX}, colX, kLineW);
          if (okY) drawGizmoArrow(dl, {bx,by}, {txY,tyY}, colY, kLineW);
          if (okZ) drawGizmoArrow(dl, {bx,by}, {txZ,tyZ}, colZ, kLineW);
          if (!selCam) {
            const bool hot = hovKind==0 && hovAxis == 3;
            float cr = hot ? 10.0f : 8.0f;
            dl->AddCircleFilled({bx,by}, cr, IM_COL32(220,220,220,210));
            dl->AddCircle({bx,by}, cr, IM_COL32(150,150,150,255), 16, 1.5f);
            if (hot) {
              const double r = selObj ? (double)selObj->visualRadius
                             : (selCloud->renderedObject.isGalaxy && selCloud->renderedObject.galaxyDesc.radius > 0.0f)
                               ? (double)selCloud->renderedObject.galaxyDesc.radius : [&]{ dvec3 c; double b = 0.0; selCloud->boundsEstimate(c, b); return b; }();
              char t[96];
              if (gizmoDragging) std::snprintf(t, sizeof(t), "%.3gx  radius %s", gizmoSizeBy, units::FormatDistanceAU(r).c_str());
              else               std::snprintf(t, sizeof(t), "Drag to resize  radius %s", units::FormatDistanceAU(r).c_str());
              dl->AddText({bx + 15.0f, by + 13.0f}, IM_COL32(0,0,0,200), t);
              dl->AddText({bx + 14.0f, by + 12.0f}, IM_COL32(235,235,235,255), t);
            }
          }
        }
      }
    }
  }

  // ── Highlights: outline + name/distance overlays ──────────────────────────
  if (highlightMode == 0 &&
             selectedIdx >= 0 && selectedIdx < (int)physicsObjects.size()) {
    DrawObjectHighlight(physicsObjects[selectedIdx], IsFrame(selectedIdx));
  }
  DrawFrameMarker(physicsObjects, clouds);
  // Selected cloud: shape-hugging hull outline (CPU drawlist, no GPU cost).
  if (highlightMode == 0 && selectedIdx <= -2 && selectedIdx > -kCameraSelBase) {
    int ci = -(selectedIdx + 2);
    if (ci >= 0 && ci < (int)clouds.size())
      DrawCloudHighlight(*clouds[ci]);
  }

  // ── Hover quick-menu ──────────────────────────────────────────────────────
  // Triggered by hovering rows in the hierarchy ("Scene") list — the rows set
  // hoverIdx / hoverRowY. The menu sits at a FIXED X beside the panel; its Y
  // follows the hovered row. A grace latch keeps it alive for the trip over.
  bool menuHovered = false;
  {
    static bool menuWasHovered = false;
    double nowT = ImGui::GetTime();
    if (menuWasHovered) hoverLastSeen = nowT;            // parked on the menu -> keep alive
    if (hoverIdx != -1 && nowT - hoverLastSeen > 1.0) hoverIdx = -1;
    menuWasHovered = false;

    // A right click on something in the viewport pins the same menu at the
    // cursor; it stays until a left click anywhere outside it.
    const bool pinned  = ctxMenuIdx != -1;
    const int  menuIdx = pinned ? ctxMenuIdx : hoverIdx;
    bool showMenu = pinned || ((hoverIdx != -1) && (nowT - hoverStartTime > 0.15));
    if (showMenu) {
      PhysicsObject* hObj   = (menuIdx >= 0 && menuIdx < (int)physicsObjects.size())
                              ? &physicsObjects[menuIdx] : nullptr;
      CloudObject*   hCloud = nullptr;
      int hci = -(menuIdx + 2);
      if (menuIdx <= -2 && menuIdx > -kCameraSelBase && hci >= 0 && hci < (int)clouds.size())
        hCloud = clouds[hci].get();

      if (!hObj && !hCloud) ctxMenuIdx = -1;
      if (hObj || hCloud) {
        // Viewport feedback: ring the object this row refers to (find-my-thing).
        if (hObj) {
          float sx, sy;
          if (RelToScreen(CameraRelative(hObj->data.position, hObj->localOffset), sx, sy)) {
            float effR = hObj->renderRadius() * activeSizeExag();
            if (hObj->shaderType == ObjectType::BlackHole)
              effR = std::max(effR, hObj->schwarzschildRadius * 2.6f);
            float projR = 8.0f, esx, esy;
            const dvec3 hr = CameraRelative(hObj->data.position, hObj->localOffset);
            if (RelToScreen({hr.x + camMatrix[0]*effR,
                             hr.y + camMatrix[1]*effR,
                             hr.z + camMatrix[2]*effR}, esx, esy)) {
              float ddx = esx - sx, ddy = esy - sy;
              projR = std::max(std::sqrt(ddx*ddx + ddy*ddy), 8.0f);
            }
            static std::vector<ImVec2> hull; float hx, hy, hrad;
            if (PiecesOutline(*hObj, hull, hx, hy, hrad, 4.0f)) {}     // a planet in pieces has no ring
            else
              dl->AddCircle({sx, sy}, projR + 4.0f, IM_COL32(255, 220, 120, 150), 32, 1.2f);
          }
        } else if (hCloud) {
          DrawCloudHighlight(*hCloud);
        }

        // Fixed X beside the hierarchy panel; Y tracks the hovered row.
        float ax = scenePanelPos[0] + scenePanelSize[0] + 8.0f;
        float ay = hoverRowY - 4.0f;
        if (scenePanelSize[0] <= 0.0f) { ax = 12.0f; ay = 80.0f; }
        if (pinned) { ax = ctxMenuPos[0]; ay = ctxMenuPos[1]; }
        if (pinned && ctxMenuFresh) { ImGui::SetNextWindowFocus(); ctxMenuFresh = false; }
        ImGui::SetNextWindowPos({ax, ay}, ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.88f);
        ImGuiWindowFlags mf = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize |
                              ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                              ImGuiWindowFlags_NoFocusOnAppearing;
        if (ImGui::Begin("##hoverQuickMenu", nullptr, mf)) {
          const std::string title = hObj ? hObj->name : !hCloud->name.empty() ? hCloud->name : "Cloud " + std::to_string(hci);
          const float mw = MenuW(title.c_str(), IsFrame(menuIdx) ? Em(16.0f) : 0.0f);
          if (IsFrame(menuIdx)) FrameDotInline();
          MenuTitle(title.c_str());
          ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, Em(4.0f)));

          if (MenuRow("Locate", mw)) {
            selectedIdx = menuIdx;
            highlightMode = 0;
            focusInspectorNext = true;
            ctxMenuIdx = -1;
            if (hObj) {
              float effR = hObj->renderRadius() * activeSizeExag();
              if (hObj->shaderType == ObjectType::BlackHole)
                effR = std::max(effR, hObj->schwarzschildRadius * 2.6f);
              LocateCameraOn(hObj->data.position, hObj->localOffset, effR);
            } else {
              dvec3 cen; double rad = 1.0;
              hCloud->boundsEstimate(cen, rad);
              LocateCamera(cen, (float)rad);
            }
          }
          // Reverse of Locate: move the OBJECT to the camera instead.
          if (MenuRow("Bring to me", mw)) {
            BringToCamera(hObj, hCloud);
            selectedIdx = menuIdx;
            highlightMode = 0;
            focusInspectorNext = true;
            ctxMenuIdx = -1;
          }
          if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Move it in front of the camera, framed by its size");
          bool* phys = hObj ? &hObj->simulatePhysics : &hCloud->simulatePhysics;
          const bool catalogueSf = hCloud && hCloud->renderedObject.isStarfield &&
                                   !hCloud->renderedObject.isGalaxy &&
                                   hCloud->renderedObject.simulatableParticleCount() == 0;
          ImGui::BeginDisabled(catalogueSf);
          if (MenuRow("Physics", mw, *phys)) *phys = !*phys;
          ImGui::EndDisabled();
          const bool asFrame = IsFrame(menuIdx);
          if (MenuRow("Reference frame", mw, asFrame)) SetReferenceFrame(physicsObjects, clouds, menuIdx, !asFrame);
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kFrameTip);
          if (MenuRow("Inspector", mw)) {
            selectedIdx = menuIdx;
            highlightMode = 0;
            focusInspectorNext = true;
            ctxMenuIdx = -1;
          }
          ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.55f, 0.10f, 0.10f, 1.00f)));
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.75f, 0.20f, 0.20f, 1.00f)));
          ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.90f, 0.15f, 0.15f, 1.00f)));
          if (MenuRow("Delete", mw)) {
            quickDeleteIdx     = menuIdx;
            quickDeletePending = true;
            ctxMenuIdx = -1;
          }
          ImGui::PopStyleColor(3);
          ImGui::PopStyleVar();
          menuWasHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
        }
        ImGui::End();
        menuHovered = menuWasHovered;
        if (pinned && !menuHovered && ImGui::IsMouseClicked(0)) { ctxMenuIdx = -1; ctxMenuClosedByClick = true; }
      }
    }
  }

  // ── Click-to-select ──────────────────────────────────────────────────────────
  // Fire only when: not spawning a ghost object, gizmo didn't consume the click,
  // not currently dragging, and the click landed on the 3D scene. In editor-
  // viewport mode the scene is an ImGui window (WantCaptureMouse is true over
  // it), so use the viewport-hover flag instead of !WantCaptureMouse there.
  bool sceneClickable = (editorViewport ? viewportHovered : !io.WantCaptureMouse) && !menuHovered;
  // The left click that put a pinned menu away does nothing else.
  const bool closingClick = ctxMenuClosedByClick;
  ctxMenuClosedByClick = false;
  const bool rightPick = ImGui::IsMouseClicked(1);
  if (!ghostDragActive && !gizmoConsumedClick && !gizmoDragging && !closingClick &&
      sceneClickable && (ImGui::IsMouseClicked(0) || rightPick)) {
    float mx = io.MousePos.x, my = io.MousePos.y;
    int   bestIdx  = -1;
    float bestDist = 30.0f * 30.0f;  // 30 px pick radius
    for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      if (physicsObjects[i].inertSlot()) continue;   // a free content slot is not pickable
      float sx, sy;
      if (RelToScreen(CameraRelative(physicsObjects[i].data.position,
                                     physicsObjects[i].localOffset), sx, sy)) {
        float dx = mx - sx, dy = my - sy;
        float d2 = dx*dx + dy*dy;
        if (d2 < bestDist) { bestDist = d2; bestIdx = i; }
      }
    }
    // No planet under the cursor → try the clouds: exact point-in-hull test on
    // each cloud's projected silhouette (planets keep priority — they're small
    // targets, clouds are huge). Smallest containing hull wins so a compact
    // cloud in front of a giant one stays selectable.
    int   bestCloud = -1;
    float bestArea  = 3.4e38f;
    if (bestIdx < 0) {
      for (int ci = 0; ci < (int)clouds.size(); ++ci) {
        std::vector<ImVec2> hull = CloudScreenHull(*clouds[ci]);
        if (hull.size() < 3) continue;
        bool inside = false;
        float area = 0.0f;
        for (size_t a = 0, b = hull.size() - 1; a < hull.size(); b = a++) {
          if ((hull[a].y > my) != (hull[b].y > my) &&
              mx < (hull[b].x - hull[a].x) * (my - hull[a].y) / (hull[b].y - hull[a].y) + hull[a].x)
            inside = !inside;
          area += hull[b].x * hull[a].y - hull[a].x * hull[b].y;
        }
        area = std::abs(area) * 0.5f;
        if (inside && area < bestArea) { bestArea = area; bestCloud = ci; }
      }
    }
    // Hit → select; empty space → deselect (inspector falls back to blank,
    // leaving only Rendering Settings with content in the right dock)
    if (rightPick) {
      ctxMenuIdx = bestIdx >= 0 ? bestIdx : bestCloud >= 0 ? -(bestCloud + 2) : -1;
      ctxMenuPos[0] = mx + 10.0f; ctxMenuPos[1] = my + 6.0f;
      ctxMenuFresh = true;
    }
    if      (bestIdx   >= 0) { selectedIdx = bestIdx;           highlightMode = 0; focusInspectorNext = true; }
    else if (bestCloud >= 0) { selectedIdx = -(bestCloud + 2);  highlightMode = 0; focusInspectorNext = true; }
    if (bestIdx >= 0 || bestCloud >= 0) gSceneScrollFrame = ImGui::GetFrameCount();
    else                     { selectedIdx = -1;                highlightMode = 0; ghostSelActive = false; universeSelected = false; }
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawControlsPanel  (docked top bar — compact single row)
// ─────────────────────────────────────────────────────────────────────────────
// What the fullscreen slot is actually showing. The status bar used to print
// "RT main" for any fullscreen cinematic slot, including when that slot was
// rendering the rasterizer.
const char* Renderer::MainSlotLabel() const {
  if (!cinematicFullscreen)   return "Viewport main";
  if (!cinematicViewEnabled)  return "Cinematic off";
  return cinematicRaster ? "Performant main" : "Realistic main";
}

// The step slider's landmarks: where on the axis each simulated thing in the
// scene starts to MOVE (its dynamical time / autoStepsPerOrbit), plus a few
// generic reference points, drawn above the slider while it is hovered (and
// while the mouse then stays in the strip). Click a mark to set the pending step (nothing is applied — the
// usual Save gate still stands). Foreground draw list: the panel is one row
// and the strip hangs below it.
void Renderer::DrawStepLandmarks(float x0, float y0, float x1, float y1, bool sliderHovered) {
  const ImVec2 sMin(x0, y0), sMax(x1, y1);
  struct Mark { std::string label; double stepYears; bool scene; };
  std::vector<Mark> marks;
  const double N = (double)std::max(autoStepsPerOrbit, 10);
  for (const auto& l : dynLandmarks) marks.push_back({ l.label, l.T / N, true });
  // Generic references (typical dynamical times / N).
  marks.push_back({ "moons",     27.3 / 365.25 / N, false });
  marks.push_back({ "planets",   1.0 / N,           false });
  marks.push_back({ "outer planets", 30.0 / N,      false });
  marks.push_back({ "star clusters", 1.0e6 / N,     false });
  marks.push_back({ "galaxies",  2.4e8 / N,         false });

  const float stripH = 46.0f;
  // Above the slider, so it never covers the timeline's ruler; and it opens
  // only from the slider itself, staying while the mouse moves up into it.
  const ImVec2 stripMin(sMin.x - 4.0f, sMin.y - stripH);
  const ImVec2 stripMax(sMax.x + 4.0f, sMin.y);
  const ImVec2 mp = ImGui::GetMousePos();
  static bool stripOpen = false;
  const bool stripHovered = stripOpen && mp.x >= stripMin.x && mp.x <= stripMax.x && mp.y >= stripMin.y && mp.y <= stripMax.y;
  stripOpen = sliderHovered || stripHovered;
  if (!stripOpen) return;

  const double lo = std::log10((double)kSimSpeedMin), hi = std::log10((double)kSimSpeedMax);
  auto xOf = [&](double stepYears) {
    const double s = std::clamp(stepYears / units::kDtYears, (double)kSimSpeedMin, (double)kSimSpeedMax);
    return sMin.x + (float)((std::log10(s) - lo) / (hi - lo)) * (sMax.x - sMin.x);
  };
  ImDrawList* fg = ImGui::GetForegroundDrawList();
  fg->AddRectFilled(stripMin, stripMax, IM_COL32(18, 20, 28, 235), 3.0f);
  fg->AddRect(stripMin, stripMax, IM_COL32(60, 60, 72, 200), 3.0f);

  // Scene marks first so they win the label space; generic ones fill gaps.
  std::stable_sort(marks.begin(), marks.end(), [](const Mark& a, const Mark& b) { return a.scene > b.scene; });
  std::vector<float> usedX;
  int hovered = -1;
  for (int i = 0; i < (int)marks.size(); i++) {
    const float x = xOf(marks[i].stepYears);
    const ImU32 col = marks[i].scene ? IM_COL32(255, 205, 90, 240) : IM_COL32(150, 170, 210, 200);
    fg->AddLine(ImVec2(x, stripMax.y - 7.0f), ImVec2(x, stripMax.y), col, marks[i].scene ? 2.0f : 1.0f);
    bool room = true;
    for (float ux : usedX) if (std::fabs(ux - x) < 46.0f) { room = false; break; }
    if (room) {
      const ImVec2 ts = ImGui::CalcTextSize(marks[i].label.c_str());
      float tx = std::clamp(x - ts.x * 0.5f, stripMin.x + 2.0f, stripMax.x - ts.x - 2.0f);
      fg->AddText(ImVec2(tx, stripMax.y - 9.0f - ts.y), col, marks[i].label.c_str());
      usedX.push_back(x);
    }
    if (stripHovered && std::fabs(mp.x - x) < 8.0f && (hovered < 0 || std::fabs(mp.x - xOf(marks[hovered].stepYears)) > std::fabs(mp.x - x)))
      hovered = i;
  }
  // Readout line: the current step and how the fastest body fares under it.
  {
    const double dt = units::kDtYears * (double)pendingSimSpeed;
    char line[160];
    if (dynFastestT > 0.0)
      std::snprintf(line, sizeof(line), "step %s   fastest body: %.0f steps/orbit%s",
                    units::FormatTimeYears(dt).c_str(), dynFastestT / dt,
                    dynFastestT / dt < dyn::kResolvedSteps ? " (carried analytically)" : "");
    else
      std::snprintf(line, sizeof(line), "step %s", units::FormatTimeYears(dt).c_str());
    fg->AddText(ImVec2(stripMin.x + 6.0f, stripMin.y + 3.0f), IM_COL32(190, 190, 200, 230), line);
  }
  if (hovered >= 0) {
    const Mark& m = marks[hovered];
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::BeginTooltip();
    ImGui::Text("%s: step %s  (%d steps per orbit)", m.label.c_str(),
                units::FormatTimeYears(m.stepYears).c_str(), (int)N);
    ImGui::TextDisabled(m.scene ? "From this scene. Click to set the step (not applied until Save)."
                                : "Typical value. Click to set the step (not applied until Save).");
    ImGui::EndTooltip();
    if (ImGui::IsMouseClicked(0))
      pendingSimSpeed = (float)std::clamp(m.stepYears / units::kDtYears, (double)kSimSpeedMin, (double)kSimSpeedMax);
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// Exploration mode
// ─────────────────────────────────────────────────────────────────────────────
// `fresh`: a world just loaded. It starts paused, and the first body to play
// from sets the pace. From the editor, play goes on exactly as it was there.
void Renderer::EnterExploration(bool fresh) {
  exploreKeepPace = !fresh;
  if (fresh) {
    paused = true; playingForward = true;
    exploreLockObj = explorePlayCloud = explorePromotedCloud = -1;
    exploreGalaxyView = false;
  }
  if (exploring()) return;
  creativeView = { editorViewport, cinematicFullscreen, cinematicViewEnabled, cinematicRaster };
  // Fullscreen cinematic raster, drawn straight to the window: no docked
  // Viewport, the cinematic slot as the main pass, the view on, Performant.
  editorViewport       = false;
  cinematicFullscreen  = true;
  cinematicViewEnabled = true;
  cinematicRaster      = true;
  // Nothing may be left selected, hovered or mid-drag, or it would reappear
  // highlighted (or still dragging) on the way back.
  selectedIdx     = -1;
  hoverIdx        = -1;
  ctxMenuIdx      = -1;
  ghostDragActive = false;
  rightLookActive = false;
  exploreMenuOpen = false;
  atlasShownAt    = ImGui::GetTime();
  appMode = AppMode::Exploration;
}

void Renderer::LeaveExploration() {
  if (!exploring()) return;
  editorViewport       = creativeView.editorViewport;
  cinematicFullscreen  = creativeView.cinematicFullscreen;
  cinematicViewEnabled = creativeView.cinematicViewEnabled;
  cinematicRaster      = creativeView.cinematicRaster;
  rightLookActive = false;
  CloseExploreSearch();
  CloseExploreMenu();
  // Play goes on in the editor. A galaxy that exploration is playing becomes an
  // ordinary simulated one; paused, it goes back to its cheap form.
  if (!paused) explorePromotedCloud = -1;
  appMode = AppMode::Creative;      // what the camera goes along with stays as it is
  SyncFlightCapture();
}

// Panels opened from the menu close with it: with the cursor captured again
// nothing in them could be clicked.
void Renderer::CloseExploreMenu() {
  exploreMenuOpen   = false;
  showProjectPanel  = false;
  showSettingsPanel = false;
}

// Captures or frees the cursor to match exploreFlying(). Losing window focus
// while flying opens the menu, so alt-tab never leaves the cursor locked.
void Renderer::SyncFlightCapture() {
  static const bool harnessFlight = std::getenv("LAND_DESCEND") != nullptr || std::getenv("LAND_HOVER") != nullptr;   // a headless run has no focus to lose
  if (exploreFlying() && !harnessFlight && !glfwGetWindowAttrib(window, GLFW_FOCUSED)) exploreMenuOpen = true;
  const bool want = exploreFlying();
  if (want == flightCaptured) return;
  flightCaptured = want;
  ImGuiIO& io = ImGui::GetIO();
  if (want) {
    // Under sway the pointer locks but its picture can stay on screen: the
    // "no cursor" request that comes with the lock does not always take. So
    // swap in an empty cursor image first, while cursor changes still work the
    // ordinary way; whatever is left showing after the lock is then invisible.
    static GLFWcursor* blankCursor = nullptr;
    if (!blankCursor) {
      static unsigned char px[16 * 16 * 4] = {0};
      GLFWimage img{16, 16, px};
      blankCursor = glfwCreateCursor(&img, 0, 0);
    }
    if (blankCursor) glfwSetCursor(window, blankCursor);
    glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
    if (glfwRawMouseMotionSupported()) glfwSetInputMode(window, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);
    glfwGetCursorPos(window, &flightLastX, &flightLastY);
    io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
  } else {
    if (glfwRawMouseMotionSupported()) glfwSetInputMode(window, GLFW_RAW_MOUSE_MOTION, GLFW_FALSE);
    glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
    glfwSetCursor(window, nullptr);            // back to the ordinary arrow
    int w = 0, h = 0;
    glfwGetWindowSize(window, &w, &h);
    glfwSetCursorPos(window, w * 0.5, h * 0.5);
    io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
  }
}

// The whole exploration UI: one bar across the top with the way back. The quit
// dialog still has to draw, because Esc and Q still open it.
void Renderer::DrawExplorationUI(std::vector<PhysicsObject>& physicsObjects,
                                 std::vector<std::unique_ptr<CloudObject>>& clouds,
                                 const SceneCallbacks& cb) {
  if (exploreFont) ImGui::PushFont(exploreFont, 15.0f);
  const PlayheadState ph = StepPlayhead(physicsObjects, clouds);
  StepLaunchAnim();
  StepSceneWarmup();
  if (launchMenu || exploreMenuOpen) {   // nothing but the menu: no atlas, labels, hints or date
    if (!launchMenu) {                   // paused, not the opening screen: the world carries on behind it
      StepExplorePlay(physicsObjects, clouds);
      StepExploreTravel(physicsObjects, clouds);
    }
    if (!(warmHideMenu && sceneWarming)) DrawLaunchMenu(cb);
    DrawSettingsPanel();
    DrawQuitDialog(cb);
    if (exploreFont) ImGui::PopFont();
    return;
  }
  // No bar: the view runs edge to edge. What the bar's buttons did is on three
  // keys, named in one quiet line at the top (Project and Settings live in the
  // Esc menu; the atlas is on M). The line steps aside whenever a menu is up.
  // M puts all of it away with the atlas: these lines fade with it.
  if (exploreFlying() && atlasFade > 0.001f) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    ImFont* font = ImGui::GetFont();
    const int aShadow = (int)(130.0f * atlasFade), aText = (int)(150.0f * atlasFade);
    const float sz = ImGui::GetFontSize() * 1.08f, gap = Em(56.0f);
    const char* items[3] = { "Search [k]", "Editor [e]", "Menu [esc]" };
    float widths[3], total = 0.0f;
    for (int i = 0; i < 3; ++i) { widths[i] = font->CalcTextSizeA(sz, FLT_MAX, 0.0f, items[i]).x; total += widths[i]; }
    total += gap * 2.0f;
    float x = std::floor(vp->WorkPos.x + (vp->WorkSize.x - total) * 0.5f);
    const float y = std::floor(vp->WorkPos.y + Em(12.0f));
    for (int i = 0; i < 3; ++i) {
      dl->AddText(font, sz, ImVec2(x + 1.0f, y + 1.0f), IM_COL32(0, 0, 0, aShadow), items[i]);
      dl->AddText(font, sz, ImVec2(x, y), IM_COL32(220, 228, 240, aText), items[i]);
      x += widths[i] + gap;
    }

    // The date, bottom centre, in the same quiet type: today's date when the
    // app started, moved on by however much simulated time has been played.
    // Year-month-day while the year is one a calendar can show; past that
    // (a step sized for a galaxy covers millions of years) just the year.
    {
      static const long long epochDays = (long long)(std::time(nullptr) / 86400);   // days since 1970-01-01
      const double totalDays = (double)epochDays + simClockYears * 365.2425;
      char date[64];
      if (std::fabs(totalDays) < 3.0e6) {              // within about +-8000 years: a real calendar date
        // Civil date from a day count (Howard Hinnant's algorithm).
        long long z = (long long)std::floor(totalDays) + 719468;
        const long long era = (z >= 0 ? z : z - 146096) / 146097;
        const unsigned doe = (unsigned)(z - era * 146097);
        const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        long long yy = (long long)yoe + era * 400;
        const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        const unsigned mp  = (5 * doy + 2) / 153;
        const unsigned dd  = doy - (153 * mp + 2) / 5 + 1;
        const unsigned mm  = mp < 10 ? mp + 3 : mp - 9;
        if (mm <= 2) ++yy;
        std::snprintf(date, sizeof(date), "%lld-%02u-%02u", yy, mm, dd);
      } else {
        std::snprintf(date, sizeof(date), "Year %.4g", 1970.0 + totalDays / 365.2425);
      }
      char line[96];
      std::snprintf(line, sizeof(line), paused ? "%s" : playingForward ? "%s   [playing]" : "%s   [playing backward]", date);
      const ImVec2 ts = font->CalcTextSizeA(sz, FLT_MAX, 0.0f, line);
      // Centred on the date itself, so it does not shift when [playing] appears.
      const float dw = font->CalcTextSizeA(sz, FLT_MAX, 0.0f, date).x;
      const ImVec2 tp(std::floor(vp->WorkPos.x + (vp->WorkSize.x - dw) * 0.5f),
                      std::floor(vp->WorkPos.y + vp->WorkSize.y - Em(30.0f)));
      (void)ts;
      dl->AddText(font, sz, ImVec2(tp.x + 1.0f, tp.y + 1.0f), IM_COL32(0, 0, 0, aShadow), line);
      dl->AddText(font, sz, tp, IM_COL32(220, 228, 240, aText), line);
    }
  }

  // Floating here: there is no dockspace in exploration, and a window docked in
  // Creative would never show without one (see the ### titles in each panel).
  DrawExploreSearch(physicsObjects, clouds);   // before the maps: it sets their focus
  {
    const float goal = atlasVisible ? 1.0f : 0.0f;
    atlasFade += (goal - atlasFade) * (1.0f - std::exp(-ImGui::GetIO().DeltaTime * 10.0f));
    if (std::fabs(goal - atlasFade) < 0.002f) atlasFade = goal;
  }
  DrawExplorationLabels(physicsObjects, clouds);
  DrawLandingHud();
  StepExplorePlay(physicsObjects, clouds);     // before travel: a trip may not start while playing
  StepExploreTravel(physicsObjects, clouds);   // after the labels: they say what is highlighted
  StepExploreDrift(physicsObjects, clouds);    // after travel: a trip just begun stops it
  DrawExplorationMap(physicsObjects, clouds);
  DrawExplorePlayPanel(physicsObjects, clouds, ph.maxBuf, ph.minDomain);
  DrawSettingsPanel();
  DrawQuitDialog(cb);
  if (exploreFont) ImGui::PopFont();
}

static void SceneChevron(ImDrawList* dl, ImVec2 c, bool open, ImU32 col);

void Renderer::DrawControlsPanel(const SceneCallbacks& /*cb*/) {
  ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar;
  if (PanelsFloat()) flags |= ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollWithMouse;
  BeginPanel(kPanControls, "Controls", flags);
  if (PanelsFloat()) {                       // what to take hold of it by, having no title
    const float h = ImGui::GetFrameHeight(), r = Em(1.3f), d = Em(5.0f);
    const ImVec2 c(ImGui::GetCursorScreenPos().x + Em(4.0f), ImGui::GetCursorScreenPos().y + h * 0.5f);
    for (int i = 0; i < 6; ++i)
      ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(c.x + (i & 1 ? d : 0.0f), c.y + (float)(i / 2 - 1) * d), r, ImGui::GetColorU32(ImGuiCol_TextDisabled));
    ImGui::Dummy(ImVec2(Em(11.0f), h));
    ImGui::SameLine();
  }

  // Docked as the top strip, the strip is exactly as tall as its content:
  // sized from the row, not from a share of the window, so a theme or font
  // with a different row height can never leave it scrolling or padded.
  {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    ImGuiDockNode* node = w->DockNode;
    ImGuiDockNode* parent = node ? node->ParentNode : nullptr;
    if (parent && parent->SplitAxis == ImGuiAxis_Y && parent->ChildNodes[0] == node && w->ContentSize.y > 0.0f) {
      const ImGuiStyle& st = ImGui::GetStyle();
      const float tabH = (node->IsHiddenTabBar() || node->IsNoTabBar()) ? 0.0f : ImGui::GetFrameHeight();
      const float want = std::ceil(tabH + w->ContentSize.y + st.WindowPadding.y * 2.0f + st.WindowBorderSize);
      if (std::fabs(node->Size.y - want) > 0.5f) {
        node->Size.y = want;
        node->WantLockSizeOnce = true;
      }
    }
  }

  // Every button fits its text with the same padding; a toggle reserves the
  // width of its wider label so the row never shifts when it flips.
  auto toggleW = [](const char* a, const char* b) {
    return std::max(ImGui::CalcTextSize(a, nullptr, true).x, ImGui::CalcTextSize(b, nullptr, true).x)
           + ImGui::GetStyle().FramePadding.x * 2.0f;
  };

  auto divider = [] { ImGui::SameLine(); ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical); ImGui::SameLine(); };

  // Quit
  ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.55f, 0.10f, 0.10f, 1.00f)));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.75f, 0.20f, 0.20f, 1.00f)));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.90f, 0.15f, 0.15f, 1.00f)));
  if (ImGui::Button("Quit")) showQuitDialog = true;
  ImGui::PopStyleColor(3);
  ImGui::SameLine();
  if (ImGui::Button("Project")) showProjectPanel = !showProjectPanel;
  ImGui::SameLine();
  if (ImGui::Button("Settings")) showSettingsPanel = !showSettingsPanel;
  ImGui::SameLine();

  // View: what the main view shows
  {
    static bool wasOpen = false, closing = false;
    const ImVec2 pad = ImGui::GetStyle().FramePadding;
    const bool hit = ImGui::Button("View##menu", ImVec2(ImGui::CalcTextSize("View").x + pad.x * 2.0f + Em(16.0f), 0.0f));
    const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
    ImGui::RenderFrame(r0, r1, ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_ButtonActive : wasOpen || ImGui::IsItemHovered() ? ImGuiCol_ButtonHovered : ImGuiCol_Button),
                       true, ImGui::GetStyle().FrameRounding);
    ImGui::GetWindowDrawList()->AddText(ImVec2(r0.x + pad.x, r0.y + pad.y), ImGui::GetColorU32(ImGuiCol_Text), "View");
    SceneChevron(ImGui::GetWindowDrawList(), ImVec2(std::floor(r1.x - pad.x - Em(4.0f)), std::floor((r0.y + r1.y) * 0.5f)), true, ImGui::GetColorU32(ImGuiCol_Text));
    if (ImGui::IsItemActivated()) closing = wasOpen;         // the press put the open menu away: the release must not bring it back
    if (hit && !closing) ImGui::OpenPopup("##viewmenu");
    const ImGuiWindow* bar = ImGui::GetCurrentWindow();
    ImGui::SetNextWindowPos(ImVec2(r0.x, (PanelsFloat() ? bar->Pos.y + bar->Size.y : r1.y) + Em(4.0f)));
    wasOpen = ImGui::BeginPopup("##viewmenu");
    if (wasOpen) {
      const float mw = Em(160.0f);
      bool done = false;
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, Em(4.0f)));
      if (MenuRow("Flip", mw)) { cinematicFullscreen = !cinematicFullscreen; done = true; }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("F");
      if (MenuRow("Viewport", mw, editorViewport)) { editorViewport = !editorViewport; done = true; }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("V");
      if (MenuRow("Reset Layout", mw)) {                     // back to the default arrangement
        dockLayoutInitialized = false;
        for (FloatPanel& f : floatPanels) f = FloatPanel{};
        for (int t = 0; t < kTabCount; ++t) tabPanel[t] = kTabs[t].home;
        SaveAppSettings();
        done = true;
      }
      ImGui::PopStyleVar();
      if (done) ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
    }
  }
  divider();

  if (ImGui::Button("Exploration")) EnterExploration();
  divider();

  if (history) {
    auto step = [&](const char* label, const char* verb, const char* keys, bool can, const std::string& what) {
      ImGui::BeginDisabled(!can);
      const bool hit = ImGui::Button(label);
      ImGui::EndDisabled();
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (can) ImGui::SetTooltip("%s: %s\n%s", verb, what.c_str(), keys);
        else     ImGui::SetTooltip("Nothing to %s\n%s", label, keys);
      }
      return hit;
    };
    if (ImGui::Button("History")) history->TogglePanel();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Every step so far, as a tree: click one to go to it.");
    ImGui::SameLine();
    if (step("Undo", "Undo", "Ctrl+Z", history->CanUndo(), history->UndoLabel())) history->Undo();
    ImGui::SameLine();
    if (step("Redo", "Redo", "Ctrl+Shift+Z or Ctrl+Y", history->CanRedo(), history->RedoLabel())) history->Redo();
    divider();
  }

  // ── Simulation group ──
  if (paused) {
    ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.80f, 0.40f, 0.00f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.95f, 0.55f, 0.10f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.65f, 0.30f, 0.00f, 1.00f)));
    if (ImGui::Button("Play", ImVec2(toggleW("Play", "Pause"), 0))) paused = false;
    ImGui::PopStyleColor(3);
  } else {
    if (ImGui::Button("Pause", ImVec2(toggleW("Play", "Pause"), 0))) paused = true;
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("P");
  ImGui::SameLine();

  // Record
  if (recording) {
    ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.85f, 0.10f, 0.10f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(1.00f, 0.20f, 0.20f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.70f, 0.05f, 0.05f, 1.00f)));
    if (ImGui::Button("Stop", ImVec2(toggleW("Rec", "Stop"), 0))) recordToggleRequested = true;
    ImGui::PopStyleColor(3);
  } else {
    ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.45f, 0.10f, 0.10f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.65f, 0.20f, 0.20f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.80f, 0.15f, 0.15f, 1.00f)));
    if (ImGui::Button("Rec", ImVec2(toggleW("Rec", "Stop"), 0))) recordToggleRequested = true;
    ImGui::PopStyleColor(3);
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("R");
  ImGui::SameLine();

  if (playingForward) {
    if (ImGui::Button("Rev", ImVec2(toggleW("Rev", "Fwd"), 0))) playingForward = false;
  } else {
    if (ImGui::Button("Fwd", ImVec2(toggleW("Rev", "Fwd"), 0))) playingForward = true;
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("L");

  if (recording) {
    ImGui::SameLine();
    double elapsedSecs = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - bench.recWallStart).count();
    int em = (int)(elapsedSecs / 60);
    int es = (int)elapsedSecs % 60;
    ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f),
        "REC %d | %d:%02d | %.0fms/f", recordedFrames, em, es, bench.recLastFrameMs);
  }

  EndPanel(kPanControls);
}

// ─────────────────────────────────────────────────────────────────────────────
// Simulation row, at the top of the Timeline: a dim row label, then fields
// that say what they are inside them ("Step 4.4 h", "Playback 1.00x").
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DrawSimulationRow(const SceneCallbacks& cb) {
  const float labelCol = Em(84);
  auto rowLabel = [&](const char* t) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", t);
    ImGui::SameLine(labelCol);
  };
  auto gap = [] { ImGui::SameLine(0.0f, Em(18)); };

  // ── Simulation: time step (data resolution), playback (frames per tick), merge ──
  rowLabel("Simulation");
  {
    // As wide as the row allows: what follows it needs ~430 px.
    const float avail = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(std::clamp(avail - Em(430.0f), Em(160.0f), Em(520.0f)));
    // Log slider over eleven orders of magnitude, labelled in real time units.
    const std::string lbl = "Step  " + units::FormatTimeYears(units::kDtYears * (double)pendingSimSpeed);
    ui::SliderFill("##simstep", &pendingSimSpeed, kSimSpeedMin, kSimSpeedMax,
                       lbl.c_str(), ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_NoRoundToFormat);
    const ImVec2 sMin = ImGui::GetItemRectMin(), sMax = ImGui::GetItemRectMax();
    // No tooltip here: it sat on top of the landmark ruler. The ruler carries
    // the step readout and the fastest-body line instead.
    DrawStepLandmarks(sMin.x, sMin.y, sMax.x, sMax.y, ImGui::IsItemHovered());
  }
  ImGui::SameLine();
  {
    const bool canAuto = dynAutoT > 0.0;
    if (!canAuto) ImGui::BeginDisabled();
    if (ImGui::Button("Auto##step")) {
      const double dt = dynAutoT / std::max(autoStepsPerOrbit, 10);
      pendingSimSpeed = (float)std::clamp(dt / units::kDtYears, (double)kSimSpeedMin, (double)kSimSpeedMax);
    }
    if (!canAuto) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::BeginTooltip();
      if (canAuto) ImGui::Text("Step = %s / %d   (%s: orbit %s)",
                               dynAutoLabel, autoStepsPerOrbit, dynAutoLabel,
                               units::FormatTimeYears(dynAutoT).c_str());
      else ImGui::Text("Nothing simulated to fit the step to.");
      ImGui::TextDisabled("Target: the selected object or cloud; else the largest\n"
                          "simulated cloud; else the fastest body.");
      ImGui::EndTooltip();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Em(120));
    ImGui::DragInt("##stepsorbit", &autoStepsPerOrbit, 5.0f, 50, 100000, "%d steps / orbit");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Steps per orbit the Auto step aims for.");
  }
  if (std::abs(pendingSimSpeed - simSpeed) > 1e-4f * simSpeed) {
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, SemBtn(ImVec4(0.70f, 0.45f, 0.05f, 1.00f)));
    if (ImGui::Button("Save##simspeed"))
      ImGui::OpenPopup("Apply Time Step?");
    ImGui::PopStyleColor();
  }
  if (ImGui::BeginPopupModal("Apply Time Step?", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("Your simulation data will be deleted.");
    ImGui::TextDisabled("All recorded frames are cleared and the timeline\n"
                        "restarts at frame 0 from the current state.");
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Button, SemBtn(ImVec4(0.55f, 0.10f, 0.10f, 1.00f)));
    if (ImGui::Button("Delete & Save", ImVec2(Em(120), 0))) {
      simSpeed = pendingSimSpeed;
      if (cb.clearSimulation) cb.clearSimulation();
      ImGui::CloseCurrentPopup();
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(Em(120), 0))) {
      pendingSimSpeed = simSpeed;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  gap();
  ImGui::SetNextItemWidth(Em(120));
  if (ui::SliderFill("##playspeed", &playbackSpeed, minPlaybackSpeed(), 12.8f, "Playback  %.2fx",
                         ImGuiSliderFlags_Logarithmic))
    playbackSpeed = std::max(playbackSpeed, minPlaybackSpeed());
  if (ImGui::IsItemHovered()) {
    const double fpt  = kBaseFramesPerTick * playbackSpeed;
    const double rate = fpt * units::kDtYears * (double)simSpeed * 60.0;
    ImGui::SetTooltip("%.1f frames per tick  =  about %s of world time per second",
                      fpt, units::FormatTimeYears(rate).c_str());
  }
  ImGui::SameLine();
  // Galaxy merge boost: how hard galaxies pull on EACH OTHER (own halo unscaled).
  ImGui::SetNextItemWidth(Em(110));
  ui::SliderFill("##halomerge", &haloMergeStrength, 1.0f, 1000.0f, "Merge  %.0fx",
                     ImGuiSliderFlags_Logarithmic);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Boost how hard galaxies pull on EACH OTHER (1 = physical).\n"
                      "Higher = distant galaxies fall together and merge much faster.\n"
                      "A galaxy's own halo is never scaled, so its shape is unchanged.\n"
                      "Applies live; both galaxies must be simulating (non-LOD).");

  ImGui::Spacing();
}

// ─────────────────────────────────────────────────────────────────────────────
// Camera — a tab beside Inspector and Rendering: where the free camera is, how
// it is turned, and its field of view. Label on the left, value on the right.
// ─────────────────────────────────────────────────────────────────────────────
// A panel that is new to a saved layout would open floating; the first time it
// appears it joins the Inspector's tab group instead.
void Renderer::DockBesideInspector() {
  PanelTabClass();
  if (PanelsFloat()) return;                                 // LayoutFloatingPanels says where it goes
  ImGuiWindow* insp = ImGui::FindWindowByName("Inspector");
  if (insp && insp->DockId != 0) ImGui::SetNextWindowDockID(insp->DockId, ImGuiCond_FirstUseEver);
}

void Renderer::DrawCameraPanel() {
  const PropSpacing spacing;
  DockBesideInspector();
  TabBegin("Camera", nullptr, ImGuiWindowFlags_NoCollapse);
  auto row = [](const char* label) { PropLabel(label); };

  PropTitle("Position");
  double camAbs[3] = { cameraTranslate[0] - gCamAnchor[0],
                       cameraTranslate[1] - gCamAnchor[1],
                       cameraTranslate[2] - gCamAnchor[2] };
  static const char* kAxis[3]   = { "X", "Y", "Z" };
  static const char* kAxisId[3] = { "##cX", "##cY", "##cZ" };
  for (int i = 0; i < 3; ++i) {
    row(kAxis[i]);
    if (ImGui::DragScalar(kAxisId[i], ImGuiDataType_Double, &camAbs[i], 0.02f, nullptr, nullptr, "%.4g"))
      cameraTranslate[i] = camAbs[i] + gCamAnchor[i];
  }

  PropTitle("Rotation");
  float prevYaw = rotation, prevPit = pitch, prevRol = roll;
  row("Yaw");   ui::DragFloat("##yaw",  &rotation, 0.01f, -6.28f, 6.28f, "%.1f");
  row("Pitch"); ui::DragFloat("##pit",  &pitch,    0.01f, -1.55f, 1.55f, "%.1f");
  row("Roll");  ui::DragFloat("##roll", &roll,     0.01f, -6.28f, 6.28f, "%.1f");
  if (rotation != prevYaw || pitch != prevPit || roll != prevRol)
    syncMatrixFromEuler();

  PropTitle("Lens");
  row("FOV");   ui::DragFloat("##fov", &zoom, 0.5f, 0.002f, 120.f, "%.3f");

  PropEnd();
  if (ImGui::Button("Reset camera##cam", ImVec2(-FLT_MIN, 0))) resetCamera();
  EndPanel(kPanRight);
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawSettingsPanel — app settings (tabs; persisted in settings.json)
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DrawSettingsPanel() {
  if (!showSettingsPanel) return;
  const PropSpacing spacing;

  ImGui::SetNextWindowSize(ImVec2(Em(420), Em(320)), ImGuiCond_FirstUseEver);
  // Own id in exploration, same reason as DrawProjectPanel.
  if (!ImGui::Begin(exploring() ? "Settings###SettingsExplore" : "Settings", &showSettingsPanel)) { ImGui::End(); return; }

  if (ImGui::BeginTabBar("##settingsTabs")) {
    if (ImGui::BeginTabItem("Interface")) {
      PropCard();
      PropLabel("Theme");
      static const char* kThemes[] = { "Space wander (ImGui)", "Unix (Dark)",
                                       "Mercury smooth (Gray)", "Luna (Light)" };
      int cur = 0;
      for (int i = 0; i < (int)IM_ARRAYSIZE(kThemes); ++i)
        if (std::strcmp(appTheme, kThemes[i]) == 0) cur = i;
      if (ui::Combo("##theme", &cur, kThemes, IM_ARRAYSIZE(kThemes))) {
        std::strncpy(appTheme, kThemes[cur], sizeof(appTheme) - 1);
        appTheme[sizeof(appTheme) - 1] = '\0';
        ApplyTheme(appTheme);
      }
      PropEnd();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Display")) {
      PropCard();
      PropLabel("Exploration resolution");
      static const int   kHeights[] = { 480, 720, 1080, 1440, 0 };
      static const char* kNames[]   = { "480p", "720p", "1080p", "1440p", "Window size" };
      int cur = 1;
      for (int i = 0; i < (int)IM_ARRAYSIZE(kHeights); ++i)
        if (exploreResolutionH == kHeights[i]) cur = i;
      if (ui::Combo("##exploreres", &cur, kNames, IM_ARRAYSIZE(kNames)))
        exploreResolutionH = kHeights[cur];
      PropNote("How sharp exploration is drawn. It never draws more than\n"
                          "the window can show, so a small window stays cheap.\n"
                          "Creative uses Rendering -> Raster Resolution.");
      PropEnd();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Editor")) {
      PropCard();
      if (ui::Checkbox("Vim Mode", &vimMode)) {
        if (vimMode) vimEd.ResetState();
      }
      PropNote("Modal editing in the Text Editor:\n"
                          "NORMAL / INSERT / VISUAL, motions, operators,\n"
                          "counts, undo. No \":\" commands yet.");
      PropEnd();
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }

  PropDivider();
  if (ImGui::Button("Save", ImVec2(Em(120), 0)))
    SaveAppSettings();
  ImGui::SameLine();
  ImGui::TextDisabled("writes settings.json");

  ImGui::End();
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawTextEditor — plain in-memory text editor (docked behind the viewport)
// ─────────────────────────────────────────────────────────────────────────────
// std::string-backed InputText: grows the buffer on demand (imgui_stdlib style)
static int TextEditorResizeCb(ImGuiInputTextCallbackData* data) {
  if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
    std::string* s = (std::string*)data->UserData;
    s->resize((size_t)data->BufTextLen);
    data->Buf = s->data();
  }
  return 0;
}

void Renderer::DrawTextEditor() {
  // Default to "not captured" every frame — set true only below when the
  // editor is actually the visible, focused tab. This must be cleared BEFORE
  // the early-return so a background Text Editor tab (whose Begin() returns
  // false) never leaves the flag stale and blocks camera movement.
  textEditorCaptured = false;

  ImGui::SetNextWindowSize(ImVec2(Em(700), Em(500)), ImGuiCond_FirstUseEver);
  PanelTabClass();
  if (!TabBegin("Text Editor", nullptr, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    return;
  }

  ImGuiStyle& style = ImGui::GetStyle();
  ImVec2 avail = ImGui::GetContentRegionAvail();
  float lineH  = ImGui::GetTextLineHeight();

  // Vim status line reserves one row at the bottom
  float statusH = vimMode ? (lineH + style.ItemSpacing.y * 2.0f) : 0.0f;
  float editH   = avail.y - statusH;

  // Line count + gutter width (grows with the number of digits)
  int lineCount = 1 + (int)std::count(textEditorBuf.begin(), textEditorBuf.end(), '\n');
  int digits = 1;
  for (int n = lineCount; n >= 10; n /= 10) ++digits;
  float charW   = ImGui::CalcTextSize("0").x;
  float gutterW = charW * (float)digits + 14.0f;

  ImGuiID editorId = ImGui::GetID("##texteditbuf");
  ImGuiInputTextState* st = ImGui::GetInputTextState(editorId);

  // The editor owns the keyboard whenever its window is focused — this alone
  // suspends the global key controls (WASD/P/R/F...), independent of whether
  // the InputText widget happens to be "active" this frame. Without this the
  // read-only NORMAL-mode field would let typed keys leak to camera controls.
  bool winFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  textEditorCaptured = winFocused;

  // Release the input the instant the window loses focus: otherwise an active
  // multiline field keeps io.WantTextInput true forever and the global key
  // controls (WASD/P/R…) never resume when you click away.
  if (!winFocused && st && ImGui::GetActiveID() == editorId) {
    ImGui::ClearActiveID();
    st = nullptr;
  }

  // ── Vim key processing (before the widget so we see the input first) ──
  bool vimNormalish = vimMode && vimEd.mode != VimEditor::Mode::Insert;
  int  vimCursor = -1, vimSelB = -1, vimSelE = -1;
  bool vimChanged = false;
  if (vimMode && st && winFocused) {
    ImGuiIO& io = ImGui::GetIO();
    // Steal ESC from the widget: mode switch instead of deactivation.
    // Ctrl+[ is the standard vim synonym — reliable even when a window-manager
    // Escape remap (e.g. CapsLock→Esc) is invisible to GLFW's physical-key map.
    ImGuiID vimOwner = ImGui::GetID("##vimkeys");
    ImGui::SetKeyOwner(ImGuiKey_Escape, vimOwner, ImGuiInputFlags_LockThisFrame);
    bool esc = ImGui::IsKeyPressed(ImGuiKey_Escape, ImGuiInputFlags_None, vimOwner);
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_LeftBracket)) esc = true;

    // In NORMAL/VISUAL the field is read-only, but block the editing keys
    // anyway so nothing slips through, and so ImGui doesn't treat them as
    // navigation while we own the keyboard.
    if (vimNormalish) {
      const ImGuiKey block[] = { ImGuiKey_Enter, ImGuiKey_KeypadEnter,
                                 ImGuiKey_Backspace, ImGuiKey_Delete, ImGuiKey_Tab };
      for (ImGuiKey k : block)
        ImGui::SetKeyOwner(k, vimOwner, ImGuiInputFlags_LockThisFrame);
    }

    VimEditor::Mode modeBefore = vimEd.mode;
    int stCur = st->GetCursorPos();
    if (vimEd.mode == VimEditor::Mode::Insert) {
      // Own Enter so we insert the newline ourselves — the docked read-only-
      // toggled multiline widget doesn't reliably self-insert it otherwise.
      ImGui::SetKeyOwner(ImGuiKey_Enter, vimOwner, ImGuiInputFlags_LockThisFrame);
      ImGui::SetKeyOwner(ImGuiKey_KeypadEnter, vimOwner, ImGuiInputFlags_LockThisFrame);
      bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter, ImGuiInputFlags_None, vimOwner) ||
                   ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, ImGuiInputFlags_None, vimOwner);
      if (esc) {
        int cursor = stCur;
        vimEd.ExitInsert(textEditorBuf, cursor);
        vimCursor = cursor;
        vimNormalish = true;
      } else if (enter) {
        int cursor = std::clamp(stCur, 0, (int)textEditorBuf.size());
        textEditorBuf.insert((size_t)cursor, "\n");
        vimCursor = cursor + 1; vimChanged = true;
      } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_W)) {
        // Ctrl+W — delete the word before the cursor
        int cursor = stCur;
        if (vimEd.DeleteWordBefore(textEditorBuf, cursor)) {
          vimCursor = cursor; vimChanged = true;
        }
      } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_U)) {
        // Ctrl+U — delete from cursor to line start
        int cursor = stCur;
        if (vimEd.DeleteToLineStart(textEditorBuf, cursor)) {
          vimCursor = cursor; vimChanged = true;
        }
      }
    } else {
      // In VISUAL mode the widget cursor sits at the selection end for
      // rendering; the true vim cursor is cached (unless the user clicked)
      int cursor = (vimStbCursor >= 0 && stCur == vimStbCursor) ? vimRealCursor : stCur;
      if (esc) vimEd.CancelPending();
      // Consume typed characters as vim commands
      std::vector<unsigned int> chars;
      for (int i = 0; i < io.InputQueueCharacters.Size; ++i)
        chars.push_back((unsigned int)io.InputQueueCharacters[i]);
      io.InputQueueCharacters.resize(0);
      bool ctrlR = io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_R);
      vimChanged = vimEd.HandleNormalKeys(textEditorBuf, chars, ctrlR, cursor);
      vimCursor  = cursor;
      vimEd.GetSelection(textEditorBuf, cursor, vimSelB, vimSelE);
    }

    // Yank/delete filled the register → mirror to the system clipboard
    if (vimEd.clipboardPending) {
      ImGui::SetClipboardText(vimEd.clipboardText.c_str());
      vimEd.clipboardPending = false;
    }

    // Push cursor/selection into the widget state; reload if we edited the buffer
    if (vimCursor >= 0) {
      if (vimSelB >= 0) st->SetSelection(vimSelB, vimSelE);
      else              st->SetSelection(vimCursor, vimCursor);
      vimStbCursor  = (vimSelB >= 0) ? vimSelE : vimCursor;
      vimRealCursor = vimCursor;
      st->CursorFollow = true;
      st->CursorAnimReset();
      // Reload the widget's internal buffer when we edited the text OR when
      // entering INSERT mode: a read-only-activated widget never copied the
      // text internally, and editing that stale state crashes.
      bool enteredInsert = (modeBefore != VimEditor::Mode::Insert) &&
                           (vimEd.mode == VimEditor::Mode::Insert);
      if (vimChanged || enteredInsert) st->ReloadUserBufAndKeepSelection();
    }
  }

  // The editor is a child window internally — read its scroll so the gutter
  // tracks it exactly (window name: "<parent>/<id hex>", set by BeginChildEx)
  float scrollY = 0.0f;
  ImGuiWindow* editorChild = nullptr;
  {
    char childName[64];
    // InputTextMultiline names its internal child "<parent>/<label>_<id hex>"
    std::snprintf(childName, sizeof(childName), "Text Editor/##texteditbuf_%08X", editorId);
    editorChild = ImGui::FindWindowByName(childName);
    if (editorChild) scrollY = editorChild->Scroll.y;
  }

  // ── Line-number gutter ──
  ImGui::BeginChild("##texteditgutter", ImVec2(gutterW, editH), false,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
                    | ImGuiWindowFlags_NoInputs);
  {
    // Match the input text's inner frame padding, then only draw the
    // visible range (clipped against the current scroll)
    float top = style.FramePadding.y;
    int first = std::max(0, (int)((scrollY - top) / lineH));
    int last  = std::min(lineCount, first + (int)(editH / lineH) + 2);
    for (int i = first; i < last; ++i) {
      ImGui::SetCursorPos(ImVec2(4.0f, top + (float)i * lineH - scrollY));
      ImGui::TextDisabled("%*d", digits, i + 1);
    }
  }
  ImGui::EndChild();
  ImGui::SameLine(0.0f, 0.0f);

  // ── Editor ──
  ImGuiInputTextFlags edFlags = ImGuiInputTextFlags_CallbackResize |
                                ImGuiInputTextFlags_AllowTabInput;
  if (vimNormalish) edFlags |= ImGuiInputTextFlags_ReadOnly;
  ImGui::InputTextMultiline("##texteditbuf", textEditorBuf.data(),
                            textEditorBuf.capacity() + 1,
                            ImVec2(avail.x - gutterW, editH),
                            edFlags, TextEditorResizeCb, &textEditorBuf);

  // ── Vim block cursor overlay (NORMAL/VISUAL; the widget hides its caret) ──
  if (vimNormalish && st && editorChild) {
    int cur = (vimCursor >= 0) ? vimCursor : st->GetCursorPos();
    cur = std::clamp(cur, 0, (int)textEditorBuf.size());
    int lineStart = cur;
    while (lineStart > 0 && textEditorBuf[lineStart - 1] != '\n') --lineStart;
    int line = (int)std::count(textEditorBuf.begin(), textEditorBuf.begin() + lineStart, '\n');
    // ImGui draws the multiline text starting at the child's content origin
    // (DC.CursorStartPos), which already has the scroll offset baked in.
    // Measure the actual rendered width up to the cursor so the block lands
    // exactly on the glyph — works for proportional fonts, not just monospace.
    const char* base = textEditorBuf.data();
    float preW = ImGui::CalcTextSize(base + lineStart, base + cur).x;
    float cellW = charW;
    if (cur < (int)textEditorBuf.size() && textEditorBuf[cur] != '\n') {
      cellW = ImGui::CalcTextSize(base + cur, base + cur + 1).x;
      if (cellW <= 0.0f) cellW = charW;
    }
    ImVec2 origin = editorChild->DC.CursorStartPos;
    ImVec2 p0(origin.x + preW - st->Scroll.x, origin.y + (float)line * lineH);
    ImVec2 p1(p0.x + cellW, p0.y + lineH);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->PushClipRect(editorChild->ClipRect.Min, editorChild->ClipRect.Max, false);
    // Solid block cursor (terminal-style): fill covers the cell, then redraw
    // the character under it in the background colour so it stays readable.
    ImU32 blockCol = ImGui::GetColorU32(ImGuiCol_Text);
    dl->AddRectFilled(p0, p1, blockCol);
    if (cur < (int)textEditorBuf.size() && textEditorBuf[cur] != '\n') {
      char ch[2] = { textEditorBuf[cur], 0 };
      dl->AddText(p0, ImGui::GetColorU32(ImGuiCol_FrameBg), ch, ch + 1);
    }
    dl->PopClipRect();
  }

  // ── Vim status line ──
  if (vimMode) {
    ImGui::Spacing();
    ImGui::TextUnformatted(vimEd.ModeName());
    std::string pending = vimEd.PendingText();
    if (!pending.empty()) {
      ImGui::SameLine(0.0f, Em(24.0f));
      ImGui::TextDisabled("%s", pending.c_str());
    }
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 40.0f);
    ImGui::TextDisabled("vim");
  }

  ImGui::End();
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawCliPanel — command line placeholder (docked next to the timeline)
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DrawCliPanel() {
  PanelTabClass();
  TabBegin("CLI", nullptr, ImGuiWindowFlags_NoCollapse);

  // Scrollback log
  float inputRowH = ImGui::GetFrameHeightWithSpacing();
  ImGui::BeginChild("##clilog", ImVec2(0, -inputRowH), false);
  ImGui::TextDisabled("type \"help\" to see commands");
  for (const auto& line : cliLog)
    ImGui::TextUnformatted(line.c_str());
  if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
    ImGui::SetScrollHereY(1.0f);
  ImGui::EndChild();

  // Prompt
  ImGui::TextUnformatted("$");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-1);
  if (ImGui::InputText("##cliinput", cliInputBuf, sizeof(cliInputBuf),
                       ImGuiInputTextFlags_EnterReturnsTrue)) {
    if (cliInputBuf[0] != '\0')
      cliLog.push_back(std::string("$ ") + cliInputBuf);
    cliLog.push_back("not implemented yet");
    cliInputBuf[0] = '\0';
    ImGui::SetKeyboardFocusHere(-1);  // keep typing without re-clicking
  }

  ImGui::End();
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawRenderingSettings  (docked right-bottom — rendering method + RT quality)
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DrawRenderingSettings(const SceneCallbacks& cb) {
  const PropSpacing spacing;
  ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse;
  DockBesideInspector();
  TabBegin("Rendering", nullptr, flags);

  // 0..1 slider that maps to a real [lo,hi] range. dirty=true for compute-side
  // params (need a re-dispatch); false for post-process params (live every frame).
  auto norm01 = [&](const char* label, const char* id, float* v, float lo, float hi, bool dirty) {
    PropLabel(label);
    float n = (hi > lo) ? (*v - lo) / (hi - lo) : 0.0f;
    n = n < 0.0f ? 0.0f : (n > 1.0f ? 1.0f : n);
    if (ui::SliderFloat(id, &n, 0.0f, 1.0f, "%.2f")) {
      *v = lo + n * (hi - lo);
      if (dirty) rtDirty = true;
    }
  };

  // ── Camera & Movement ──────────────────────────────────────────────────────
  if (PropSection("Camera & Movement", ImGuiTreeNodeFlags_DefaultOpen)) {
    const float resetW = ImGui::CalcTextSize("Reset").x + ImGui::GetStyle().FramePadding.x * 2.0f + ImGui::GetStyle().ItemSpacing.x;
    PropLabel("Camera Speed");
    ImGui::SetNextItemWidth(-resetW);
    ui::SliderFloat("##camspeed", &cameraSpeedFactor, 0.05f, 10.0f, "%.2fx",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine();
    if (ImGui::Button("Reset##camspeed")) cameraSpeedFactor = 1.0f;
    PropLabel("Travel Speed");
    ImGui::SetNextItemWidth(-resetW);
    ui::SliderFloat("##travelsecs", &travelSeconds, 0.5f, 20.0f, "%.1f s",
                       ImGuiSliderFlags_Logarithmic);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How long a trip takes in exploration (t on the highlighted object).");
    ImGui::SameLine();
    if (ImGui::Button("Reset##travelsecs")) travelSeconds = 3.0f;
    if (focusDistance > 0.0f)
      PropNote("Adaptive: scaling with focus distance");
    else
      PropNote("Constant (nothing selected)");

    if (PropCheckbox("Exaggerated Sizes##exag", &exaggeratedSizes))
      sizesDirty = true;
    if (exaggeratedSizes) {
      PropLabel("Size Factor");
      if (ui::DragFloat("##exagf", &sizeExagFactor, 5.0f, 10.0f, 5000.0f, "%.0fx"))
        sizesDirty = true;
    }
    PropNote(exaggeratedSizes
      ? "Visual only - physics uses real sizes"
      : "True-scale sizes (planets are tiny)");

    if (PropCheckbox("Doppler Effect", &dopplerMode))
      rtDirty = true;
    PropNote("Colour + brightness shift from motion toward/away.");
    if (dopplerMode) {
      PropLabel("Velocity Exaggeration");
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("1x = physically real Doppler for AU/yr velocities.\nHigher exaggerates the effect artistically.");
      {
        // Stored value is the raw v->beta multiplier; the slider edits it as a
        // multiple of the PHYSICAL 1/c (63,241 AU/yr) so 1x sits mid-range and
        // the whole travel is usable instead of skyrocketing past the first tick.
        const float kPhys = 1.581e-5f;
        float exag = dopplerVelScale / kPhys;
        if (ui::SliderFloat("##dvel", &exag, 0.05f, 200.0f, "%.2fx", ImGuiSliderFlags_Logarithmic)) {
          dopplerVelScale = exag * kPhys;
          rtDirty = true;
        }
      }
      PropLabel("Brightness Str");
      if (ui::SliderFloat("##dbrightness", &dopplerBrightnessStr, 0.0f, 6.0f, "%.2f"))
        rtDirty = true;
      PropLabel("Color Str");
      if (ui::SliderFloat("##dcolor", &dopplerColorStr, 0.0f, 4.0f, "%.2f"))
        rtDirty = true;
    }
  }

  // ── Light & Exposure ───────────────────────────────────────────────────────
  if (PropSection("Light & Exposure", ImGuiTreeNodeFlags_DefaultOpen)) {
    PropNote("Exposure, glow + ACES tonemap (cinematic views).");
    norm01("Exposure",       "##rtexposure", &rtExposure,     0.0f, 4.0f,  false);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("The look of the sky and the star field, and the reference auto\n"
                        "exposure works from. The empty sky never gets brighter than this.");
    norm01("Glow",           "##bloomstr",   &bloomStrength,  0.0f, 1.5f,  false);
    norm01("Glow Threshold", "##bloomthr",   &bloomThreshold, 0.0f, 2.0f,  false);

    if (PropCheckbox("Auto Exposure##ae", &autoExposure) && autoExposure)
      ResetAutoExposureTransition();   // switched back on: jump to the right exposure, do not fade in
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Measures the light on the whole screen and eases toward it: a frame\n"
                        "of stars is lifted, a bright planet or the Sun darkens everything.\n"
                        "Off = one fixed exposure, with stars as they look in a star frame.");

    // Star-to-planet brightness ratio and the auto exposure dials, tuned by eye.
    if (PropSub("Advanced##lightadv")) {
    PropLabel("Star Field vs Planets");
    {
      const float gain = std::pow(2.0f, starFieldStops);
      char lbl[48];
      std::snprintf(lbl, sizeof(lbl), "%.1f stops", starFieldStops);
      ui::SliderFloat("##starfieldstops", &starFieldStops, -20.0f, 2.0f, lbl,
                         ImGuiSliderFlags_NoRoundToFormat);
      if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Now x%.4g.\n"
                        "Dims the star field (galaxy stars, haze, glowing gas) against planets.\n"
                        "Planets are untouched. Each stop halves: -10 is about 1/1000.\n"
                        "Found by eye: -6.85. Ctrl+click to type a value.", gain);
    }
    PropLabel("Star Depth");
    ui::SliderFloat("##stardepth", &starDepth, 0.0f, 2.0f, "%.2f");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How fast star points shrink with distance from you, for every galaxy\n"
                        "that has no Depth of its own. 0 = off.");
    PropLabel("Point Objects vs Stars");
    {
      char lbl[48];
      std::snprintf(lbl, sizeof(lbl), "%+.1f stops", pointObjectStops);
      ui::SliderFloat("##pointobjstops", &pointObjectStops, -8.0f, 8.0f, lbl,
                         ImGuiSliderFlags_NoRoundToFormat);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How bright a far planet or star that is only a dot comes out, against\n"
                        "the star field. 0 = exactly star brightness; a little above 0 = barely\n"
                        "brighter than the stars. Resolved planets are unaffected.");
    PropLabel("Hot Matter");
    {
      char lbl[48];
      std::snprintf(lbl, sizeof(lbl), "%+.1f stops", hotMatterStops);
      ui::SliderFloat("##hotmatterstops", &hotMatterStops, -12.0f, 4.0f, lbl, ImGuiSliderFlags_NoRoundToFormat);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How bright glowing matter is when planets come apart. 0 = as in life:\n"
                        "molten rock outshines sunlit ground ten to tens of thousands of times\n"
                        "over, by its heat. Below 0 is dimmer than that.");
    PropLabel("Hot Matter Range");
    {
      float pct = hotMatterRange * 100.0f;
      if (ui::SliderFloat("##hotmatterrange", &pct, 15.0f, 100.0f, pct >= 99.95f ? "true" : "%.0f %%", ImGuiSliderFlags_NoRoundToFormat))
        hotMatterRange = std::clamp(pct / 100.0f, 0.15f, 1.0f);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Brings the brightest glowing matter down toward the rest, so a collision\n"
                        "or an impact can be seen into. 100%% = as in life. Lower squeezes all that\n"
                        "is brighter than sunlit ground: at 50%%, white-hot rock 10 000 times\n"
                        "brighter shows as 100 times; dim red rock is left as it is. The light it\n"
                        "casts on other things comes down with it.");
    PropLabel("Distant Galaxies");
    {
      char lbl[48];
      std::snprintf(lbl, sizeof(lbl), "%+.1f stops", farGalaxyStops);
      ui::SliderFloat("##fargalstops", &farGalaxyStops, -4.0f, 10.0f, lbl, ImGuiSliderFlags_NoRoundToFormat);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Extra light for a universe's galaxies while they are too small to\n"
                        "resolve. Fades out as a galaxy grows on screen, so one you fly up to\n"
                        "is unchanged. Each stop doubles. 0 = as before.");
    PropLabel("Hold Look With Distance");
    if (ui::SliderFloat("##lighthold", &lightHold, 0.0f, 1.0f, "%.2f")) ++galaxyCardEpoch;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("A galaxy seen from further off keeps the look it has close, only\n"
                        "smaller: its glow and star points shrink with it. At 0 their light\n"
                        "stays the same while the galaxy shrinks, so it turns into a white\n"
                        "sheet from a few diameters off. Galaxies only a few pixels across\n"
                        "are not changed. Where it holds, Nearby Galaxies does nothing.");
    PropLabel("Nearby Galaxies");
    {
      char lbl[48];
      std::snprintf(lbl, sizeof(lbl), "%+.1f stops", nearGalaxyStops);
      ui::SliderFloat("##neargalstops", &nearGalaxyStops, -10.0f, 4.0f, lbl, ImGuiSliderFlags_NoRoundToFormat);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("A universe's galaxies from the size of a small disc until they come\n"
                        "to fill the view. A galaxy is brighter to the pixel the smaller it\n"
                        "is drawn; lower this so the neighbours do not outshine the galaxy\n"
                        "you are beside. Dots in the far field are untouched. 0 = as before.");
    PropLabel("Real Stars");
    {
      char lbl[48];
      std::snprintf(lbl, sizeof(lbl), "%+.1f stops", realStarStops);
      ui::SliderFloat("##realstarstops", &realStarStops, -4.0f, 10.0f, lbl, ImGuiSliderFlags_NoRoundToFormat);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How bright real stars look from where you are: brighter means larger\n"
                        "and stronger, so the near ones stand out from the background first.\n"
                        "Each stop doubles. 0 = as before.");
    PropLabel("Reflected Glare");
    {
      char lbl[48];
      if (reflGlareLimit > 0.0f) std::snprintf(lbl, sizeof(lbl), "%.1fx white", reflGlareLimit);
      else                       std::snprintf(lbl, sizeof(lbl), "Same as Glare Limit");
      ui::SliderFloat("##reflglare", &reflGlareLimit, 0.0f, 16.0f, lbl, ImGuiSliderFlags_NoRoundToFormat);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("The glare limit for planets and moons, which only reflect light.\n"
                        "Lower = a moon in a dark sky is a bright disc with a small glow,\n"
                        "not a second sun. Stars and far dots are not affected.");
    PropLabel("Star Streaks");
    {
      char lbl[48];
      if (starStreak > 0.0f) std::snprintf(lbl, sizeof(lbl), "%.3f s", starStreak);
      else                   std::snprintf(lbl, sizeof(lbl), "Off");
      ui::SliderFloat("##starstreak", &starStreak, 0.0f, 0.5f, lbl, ImGuiSliderFlags_NoRoundToFormat);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("In exploration, a galaxy's stars are drawn as the line they crossed\n"
                        "on screen in this long, so flying fast streaks the near ones past you.\n"
                        "Longer = longer streaks at the same speed. Planets, star objects, haze\n"
                        "and dust are not streaked.");
    PropLabel("Glare Limit");
    {
      char lbl[48];
      if (glareLimit > 0.0f) std::snprintf(lbl, sizeof(lbl), "%.1fx white", glareLimit);
      else                   std::snprintf(lbl, sizeof(lbl), "Off");
      ui::SliderFloat("##glarelimit", &glareLimit, 0.0f, 64.0f, lbl,
                         ImGuiSliderFlags_NoRoundToFormat);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How far over white a point may go before its spikes and glow stop\n"
                        "growing. Stops one star in a dark frame from throwing a cross across\n"
                        "the whole screen. Lower = smaller spikes on the very brightest things;\n"
                        "ordinary stars are not affected. 0 = off.");

    if (autoExposure) {
      PropHeading("Auto Exposure");
      PropLabel("Brightness Limit");
      ui::SliderFloat("##aelimit", &aeLimit, 0.005f, 2.0f, "%.3f", ImGuiSliderFlags_Logarithmic);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How bright the whole screen should come out on average.\n"
                          "Lower it if a planet on screen is still too bright.");
      PropLabel("Max Darkening");
      ui::SliderFloat("##aedarken", &aeMaxDarkenStops, -16.0f, 0.0f, "%.1f stops");
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The furthest a bright frame can pull the exposure down.\n"
                          "The Sun in frame may need a lot of room.");
      PropLabel("Highlight Limit");
      ui::SliderFloat("##aehilimit", &aeHiLimit, 0.05f, 20.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How bright the brightest object on screen may come out, even a\n"
                          "small one. Lower = a small bright planet or the Sun darkens the\n"
                          "whole frame more, as a camera exposing for it would.");
      PropLabel("Highlight Size");
      {
        float pct = aeHiSize * 100.0f;
        if (ui::SliderFloat("##aehisize", &pct, 0.5f, 20.0f, "%.1f%% of frame", ImGuiSliderFlags_Logarithmic))
          aeHiSize = pct / 100.0f;
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The smallest object that counts as a bright object, as a share of\n"
                          "the frame height. Anything smaller (stars, far dots) spreads out\n"
                          "and does not drive the exposure.");
      PropLabel("Highlight Strictness");
      ui::SliderFloat("##aehipower", &aeHiPower, 1.0f, 8.0f, "%.1f");
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How much a SMALL bright object counts. 1 = only the average light\n"
                          "matters; 8 = nearly just the brightest object, so a planet corner at\n"
                          "the edge darkens everything. Default 3.6.");
      PropLabel("Transition Speed");
      ui::SliderFloat("##aespeed", &aeSpeedStops, 0.25f, 40.0f, "%.2f stops/s", ImGuiSliderFlags_Logarithmic);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How fast the exposure moves toward what the frame needs, whatever\n"
                          "changed. Low = slow, eye-like adaptation; high = nearly instant.\n"
                          "Recordings ease in video time; Snap always takes the exact value.");
    }
    }
  }

  // ── Stars ──────────────────────────────────────────────────────────────────
  if (PropSection("Stars")) {
    PropNote("Haze, dynamic range, star size and colour mix belong to each\n"
                        "cloud now: select a cloud and see its settings.");
    PropHeading("Diffraction Spikes");
    norm01("Spike Onset","##spiketh", &spikeThreshold,       0.0f, 3.0f,  true);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How far over saturation a source must be before it gets diffraction\n"
                        "spikes, measured on the EXPOSED image. Spikes are a saturation\n"
                        "artefact: exposed for a planet only the planet and the Sun spike,\n"
                        "exposed for stars the bright stars do. 0 = every local maximum\n"
                        "spikes (the old look). Pair with Dynamic Range for a few crosses.");
    PropNote("Synthetic PSF - telescope star spikes on bright points.");
    norm01("Intensity",  "##spkstr",   &spikeStrength, 0.0f, 2.0f, false);
    ui::SliderInt("Spikes",     &spikeCount, 2, 8);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("6 = JWST, 4 = Hubble.");
    { float deg = spikeAngle * 57.29578f;
      if (ui::SliderFloat("Rotation", &deg, 0.0f, 180.0f, "%.0f°"))
        spikeAngle = deg * 0.01745329f; }
    norm01("Length",     "##spklen",   &spikeLength, 0.05f, 1.0f, false);
    norm01("Sharpness",  "##spkdecay", &spikeDecay,  0.3f,  4.0f, false);
    norm01("Secondary",  "##spksec",   &spikeSecondary, 0.0f, 1.0f, false);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Faint cross-spike pair (JWST strut spikes).");
    norm01("Chroma",     "##spkchroma", &spikeChroma, 0.0f, 1.0f, false);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Rainbow tint toward the spike tips.");
  }

  // ── Black Hole Lensing ─────────────────────────────────────────────────────
  if (PropSection("Black Hole Lensing")) {
    PropCheckbox("Enable lensing", &lensingEnabled);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Real-time gravitational lensing in the raster view.\n"
                        "Off = the black hole is an ordinary object.");
    ImGui::BeginDisabled(!lensingEnabled);
    ui::SliderFloat("Stretch", &lensMaxStretch, 1.0f, 12.0f, "%.1fx");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How far a magnified sprite may stretch into an arc, as a multiple of\n"
                        "its own size. Higher = longer arcs near the ring and more fill cost;\n"
                        "1 moves matter without stretching it.\n"
                        "It is spent by drawing a smaller piece of the source, so the profile\n"
                        "always runs out inside the sprite - never a hard-edged square.");
    ui::SliderFloat("Max arc size", &lensMaxSprite, 0.08f, 0.50f, "%.2f x height");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("The strongest SPEED dial. Caps how large a single magnified\n"
                        "sprite may be drawn; cost is dominated by a few very big ones\n"
                        "and their area grows as the square, so lowering this buys a lot.\n"
                        "Measured on a galaxy + hole: 0.35 -> 423 ms/frame, 0.15 -> 244.\n"
                        "Lower truncates the longest arcs; it never changes brightness.");
    ui::SliderFloat("Haze arc", &lensHazeArc, 0.05f, 1.0f, "%.2f x");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How far the HAZE may stretch, as a share of Max arc size.\n"
                        "A star core is a small crisp sprite: stretched it draws the thin\n"
                        "bright streak. The haze is a wide soft glow, and stretching it makes\n"
                        "a long soft smear - so at a high budget the smears overlap and fill\n"
                        "the DARK GAPS between the streaks. That is the grey murk round the\n"
                        "shadow: the streaks are unchanged, the space between them brightens.\n"
                        "Lower keeps the gaps open AND is cheaper, because the haze sprites\n"
                        "are the big ones. Measured: arc 0.5 costs 4.29 s at 1.0 and 3.20 s\n"
                        "at 0.12, which is what arc 0.08 costs - with much longer arcs.");
    ImGui::EndDisabled();
    PropNote("Every source is bent by its own position. There is no\n"
                        "foreground/background split, so nothing pops as you fly.");
  }

  // ── Dust & Gas Clouds ──────────────────────────────────────────────────────
  if (PropSection("Dust & Gas Clouds")) {
    PropNote("Dust amount, shape and colour, and gas amount, belong to each\n"
                        "cloud now: select a cloud and see its settings.");
    PropHeading("Dust Lighting");
    // These four are consumed ONLY by the RT/geodesic compute shaders — grep
    // uDustGlow in cloudFrag/cloudVert/tonemapFrag and you get nothing. In the
    // performant view they did nothing at all while still looking live, so
    // tuning them there was reading noise. Disabled rather than hidden, so it
    // is clear they exist and what turns them on.
    const bool dustLightLive = !cinematicRaster || rayTracerView;
    if (!dustLightLive) {
      ImGui::BeginDisabled();
      PropNote("Realistic view only - no effect in Performant.");
    } else {
      PropNote("Starlight scattering off the dust itself (realistic view).");
    }
    norm01("Glow",          "##dustglow",  &dustGlow,       0.0f,  4.0f,  true);
    PropNote("Dust scatters nearby starlight and glows softly (0 = dark lanes only).");
    norm01("Backlit Bias",  "##dustphase", &dustPhaseG,       0.0f, 0.7f, true);
    PropNote("0 = dust glows evenly from any angle; higher = only backlit dust glows.");
    norm01("Shape Contrast", "##dustskink", &dustSkinContrast, 0.0f, 10.0f, true);
    PropNote("How hard clumps shadow themselves - exposes each clump's 3D shape.");
    norm01("Skin Depth",     "##dustskind", &dustSkinDepth,    0.01f, 8.0f, true);
    PropNote("How deep the lit surface layer reaches into a clump.");
    if (!dustLightLive) ImGui::EndDisabled();
    norm01("Edge Light", "##edgelight", &edgeLightStrength, 0.0f, 5.0f, false);
    PropNote("Screen-space rim on dust edges facing bright stars (performant view).");
    ui::Checkbox("Lit As A Body##edgebody", &edgeBody);
    PropNote("Dust has a lit side that shades off into it, and clumps shadow\neach other. Off = a thin line along the lit edge only.");
    if (!edgeBody) ImGui::BeginDisabled();
    norm01("Light Reach",  "##edgereach",  &edgeReach,  0.25f, 4.0f, false);
    PropNote("How far toward the light dust in the way is looked for:\nhigher = a wider lit side and longer shadows.");
    norm01("Shadow Depth", "##edgeshadow", &edgeShadow, 0.5f, 10.0f, false);
    PropNote("How fast light dies inside dust: lower = it reaches deeper.");
    if (!edgeBody) ImGui::EndDisabled();

    PropHeading("Nebula Gas");
    PropNote("Glowing emission gas near hot young stars.");
    PropLabel("Detail");
    if (ui::SliderFloat("##nebuladetail", &nebulaDetail, 0.0f, 1.0f, "%.2f"))
      rtDirty = true;
    PropNote("Density + color variation per particle");
  }

  // ── Post Processing ────────────────────────────────────────────────────────
  if (PropSection("Post Processing")) {
    PropNote("What a real camera adds to the picture. 0 = off.");
    auto ppRow = [&](const char* label, const char* id, float* v, const char* tip) {
      PropLabel(label);
      if (ui::SliderFloat(id, v, 0.0f, 1.0f, "%.2f")) rtDirty = true;
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    };
    ppRow("Grain",           "##ppgrain", &ppGrain,
          "Sensor noise: a faint speckle that changes every frame,\nso black sky is never perfectly flat.");
    ppRow("Highlight Clip",  "##ppclip",  &ppClip,
          "The brightest light, like a galaxy's core, burns out to pure\nwhite as it does on a real sensor. Everything dimmer is left alone.");
    ppRow("Shadow Lift",     "##ppshadow", &ppShadow,
          "Dim light is brought up, as a long exposure does: dust lanes\nread as deep brown with the stars behind them faintly showing,\nand faint arms come forward. Bright light and black sky stay put.");
    ppRow("Colour",          "##ppcolour", &ppColour,
          "Colours are pushed away from grey, the weak ones most, so blue\narms, a gold core and pink knots read clearly. Colours that are\nalready vivid are left alone.");
    ppRow("Contrast",        "##ppcontrast", &ppContrast,
          "Dark tones a little darker and bright tones a little brighter,\nwith the middle held where it is.");
    ppRow("Point Softness",  "##pppsf",   &ppPointSoft,
          "Each point of light bleeds a little into the pixels beside it,\nas real optics do, so stars are soft dots and not single pixels.\nCosts a little: four more samples.");
    ppRow("Sensor Floor",    "##ppfloor", &ppFloor,
          "Black sky sits a little above zero, faintly blue, and the\ngrain is a touch stronger in red and blue, like a raw exposure.");
    ppRow("Sky Glow",        "##ppglow",  &ppSkyGlow,
          "A faint warm gradient, stronger toward the bottom of\nthe frame, like light pollution near a horizon.");
    ppRow("Vignette",        "##ppvig",   &ppVignette,
          "Darker corners, as a real lens gives.");
    ppRow("Edge Aberration", "##ppab",    &ppAberration,
          "Colour fringing that grows toward the edges of the frame.\nCosts a little: the picture is sampled three times.");
    ppRow("Edge Softness",   "##ppsoft",  &ppEdgeSoft,
          "Points smear outward toward the edges of the frame, as a\nreal lens does. Costs a little: four more samples.");
    ppRow("Deep Sky",        "##ppdeep",  &ppDeepSky,
          "What is behind everything in a real exposure: a great many very\nfaint stars and a faint uneven glow, fixed to the sky.\nPerformant view only.");
    ppRow("Spike Texture",   "##ppspt",   &ppSpikeTexture,
          "Diffraction spikes are uneven and broken along their length\ninstead of clean ruled lines.");
    ppRow("Spike Variation", "##ppspk",   &ppSpikeVary,
          "Diffraction spikes bend and shorten toward the edges of the\nframe, so no two stars carry exactly the same cross.");
  }

  // ── Background & Grid ──────────────────────────────────────────────────────
  if (PropSection("Background & Grid")) {
    PropHeading("Empty Sky");
    PropNote("Colour where nothing is drawn - both views.");
    PropLabel("Colour");
    if (ImGui::ColorEdit3("##bgcol", &backgroundColor.x, ImGuiColorEditFlags_Float))
      rtDirty = true;
    PropLabel("Brightness");
    if (ui::SliderFloat("##bglevel", &backgroundLevel, 0.0f, 2.0f, "%.3f"))
      rtDirty = true;

    PropHeading("Grid");
    bool changed = false;
    changed |= ui::Checkbox("Show Grid", &gridForm.visible);
    changed |= ui::Checkbox("Adaptive Scale", &gridForm.adaptive);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Cell size follows the camera's context distance\n"
                        "in powers of 10 (Cell Size = the base cell).");
    PropLabel("Cell Size (AU)");
    changed |= ui::SliderFloat("##gcell", &gridForm.cellSize, 0.1f, 10.f, "%.2f");
    PropLabel("Radius (cells)");
    changed |= ui::SliderInt("##gradius", &gridForm.radius, 2, 30);
    PropLabel("Lines");
    PropRight(PropChipWidth("X") + PropChipWidth("Y") + PropChipWidth("Z") + ImGui::GetStyle().ItemSpacing.x * 2.0f);
    changed |= PropChip("X##gx", &gridForm.showX); ImGui::SameLine();
    changed |= PropChip("Y##gy", &gridForm.showY); ImGui::SameLine();
    changed |= PropChip("Z##gz", &gridForm.showZ);
    if (changed && cb.applyGrid) cb.applyGrid(gridForm);
  }

  // ── Quality & Speed ────────────────────────────────────────────────────────
  if (PropSection("Quality & Speed")) {
    PropLabel("Rendering Method");
    const char* methodItems[] = { "Simple", "Geodesic", "Geodesic Acyclic" };
    ui::Combo("##rtmethod", &raytracerMethod, methodItems, 3);
    PropNote("Simple is fastest; geodesic bends light around black holes.");

    static const struct { const char* label; int w; int h; } rtLivePresets[] = {
      { "Native",  0,    0 },
      { "80p",    142,   80 }, { "144p",  256,  144 }, { "240p",  426,  240 },
      { "360p",   640,  360 }, { "480p",  854,  480 },
      { "720p",  1280,  720 }, { "1080p",1920, 1080 },
    };
    static const int numRtPresets = (int)(sizeof(rtLivePresets) / sizeof(rtLivePresets[0]));
    PropLabel("RT Resolution");
    if (ui::Combo("##rtres2", &rtLiveResPreset, [](void*, int idx) -> const char* {
      static const char* labels[] = { "Native", "80p", "144p", "240p", "360p", "480p", "720p", "1080p" };
      return labels[idx];
    }, nullptr, numRtPresets)) {
      rtLiveWidth  = rtLivePresets[rtLiveResPreset].w;
      rtLiveHeight = rtLivePresets[rtLiveResPreset].h;
    }

    static const struct { const char* label; int w; int h; } rasterPresets[] = {
      { "Viewport", 0, 0 },
      { "480p",   854,  480 }, { "720p",  1280,  720 }, { "1080p", 1920, 1080 },
      { "1440p", 2560, 1440 }, { "4K",    3840, 2160 },
    };
    static const int numRasterPresets = (int)(sizeof(rasterPresets) / sizeof(rasterPresets[0]));
    PropLabel("Raster Resolution");
    if (ui::Combo("##rasterres", &rasterLiveResPreset, [](void*, int idx) -> const char* {
      static const char* labels[] = { "Viewport", "480p", "720p", "1080p", "1440p", "4K" };
      return labels[idx];
    }, nullptr, numRasterPresets)) {
      rasterLiveWidth  = rasterPresets[rasterLiveResPreset].w;
      rasterLiveHeight = rasterPresets[rasterLiveResPreset].h;
    }
    PropNote("Resolution the Performant view renders and snaps at.\n"
                        "Viewport follows the window; a preset sets the height and\n"
                        "takes its width from the view's aspect.");

    PropLabel("Sprite Density");
    {
      // 0 = off, else a reference height. A LOWER reference makes every sprite
      // bigger at the same render height, so this is also a density dial, not
      // only a calibration — see the tooltip.
      // Named by what it DOES, densest first. Labelled by resolution alone it
      // read as a quality ladder — "4K" sounds like the best setting when it in
      // fact draws the SMALLEST sprites, because the scale is height/reference.
      static const char* rl[] = { "Off (absolute pixels)",
                                  "Densest  (240p ref)", "Denser  (360p ref)",
                                  "Dense  (480p ref)",   "Rich  (540p ref)",
                                  "Standard  (720p ref)",
                                  "Lighter  (900p ref)", "Light  (1080p ref)",
                                  "Sparse  (1440p ref)", "Sparsest  (4K ref)",
                                  "Custom" };
      static const float rv[] = { 0.0f,
                                  240.0f, 360.0f, 480.0f, 540.0f, 720.0f,
                                  900.0f, 1080.0f, 1440.0f, 2160.0f, -1.0f };
      const int nPre = 10;                       // entries before "Custom"
      // A project may carry a height that is not in this list (hand-edited, or
      // saved before an entry was added). Show it as Custom instead of silently
      // displaying the wrong preset — the stored value is what renders.
      int ri = nPre;
      for (int i = 0; i < nPre; ++i) if (std::abs(spriteRefHeight - rv[i]) < 0.5f) ri = i;
      if (ui::Combo("##spriteref", &ri, rl, (ri == nPre) ? nPre + 1 : nPre)
          && ri < nPre)
        spriteRefHeight = rv[ri];
      if (ri == nPre) {
        ImGui::SetNextItemWidth(-1);
        ui::DragFloat("##spriterefc", &spriteRefHeight, 4.0f, 120.0f, 4320.0f, "%.0f px");
      }
    }
    PropNote("How big sprites are drawn, as a fraction of the frame - so a scene\n"
                        "looks the same at any resolution. Denser = bigger sprites.");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Brightness here comes from sprites OVERLAPPING, so a size fixed in\n"
                        "absolute pixels means a taller render has smaller sprites relative\n"
                        "to the frame, and therefore less overlap: thinner dust lanes, weaker\n"
                        "haze, a darker and streakier image. Measured on a galaxy + hole,\n"
                        "720p vs 1440p: mean luminance 33.3 vs 13.6 - the SAME scene rendered\n"
                        "2.5x darker at double the height. Calibrated, the two match to 0.3%%.\n"
                        "Set this to the height a project's look was tuned at. Off restores\n"
                        "the old absolute-pixel behaviour exactly.\n"
                        "\n"
                        "The reference is a SIZE dial, and it runs backwards from how the\n"
                        "numbers read: scale is render height / reference, so a LOWER\n"
                        "reference draws BIGGER sprites - more overlap, thicker dust, a\n"
                        "milkier haze - and a higher one draws smaller, sparser, sharper\n"
                        "ones that also cost far less to fill. Measured at a 720p render:\n"
                        "480p ref = 1.5x sprites and 7.70 s / 30 frames; 4K ref = 0.33x and\n"
                        "4.36 s. Standard (720p) is what the bundled projects are tuned at.");

    PropLabel("Nebula Pass");
    {
      const char* nq[] = { "Full resolution", "1/2 resolution", "1/3 resolution", "1/4 resolution" };
      int qi = std::clamp(nebulaQuality, 1, 4) - 1;
      if (ui::Combo("##nebq", &qi, nq, 4)) nebulaQuality = qi + 1;
    }
    PropNote("Nebulae march at this fraction of the view and composite up.\n"
                        "Soft gas hides it; a planet in front gets a slightly soft edge.");

    PropLabel("Motion Detail");
    ui::SliderFloat("##softmotion", &softMotionMin, 0.3f, 1.0f, "%.2f");
    PropNote("While the camera moves, glow, gas and dust are drawn smaller\n"
                        "when a frame would otherwise take longer than the display's\n"
                        "refresh. This is the least they may be drawn at (1 = always\n"
                        "full size). Star points are not touched, and the moment the\n"
                        "camera is still everything is at full size again.");

    PropHeading("Moving Picture");
    ui::Checkbox("Set by hand##softmanual", &softManual);
    PropNote("On: the values below are used whenever the camera moves and\n"
                        "nothing changes them by itself (Motion Detail is not used).\n"
                        "Off: sizes and turns are chosen to hold the frame rate.");
    if (softManual) {
      if (ImGui::Button("Suggested##softsuggest")) {
        // (the defaults in renderer.h and SceneSettings: keep the three in step)
        softAlways = true; softFade = true; softDustFresh = false; softDustSize = 0.85f;
        softGlowSize = 0.7f; softGlowTurns = 4; softPuffMin = 3.0f; softEdgeMin = 0.75f;
      }
      PropNote("puts every value below back to the suggested one");
      ui::Checkbox("Fade Turns##softfade", &softFade);
      PropNote("A share of glow or dust drawn again comes in over the\n"
                          "turns while the one before it goes out, so it glides to\n"
                          "its place. Off: it replaces the old one at once.");
      ui::Checkbox("Same When Still##softalways", &softAlways);
      PropNote("The same sizes with the camera still, and nothing kept\n"
                          "from earlier frames: one picture, moving or not. Off: at\n"
                          "a stop the clouds go back to full size.");
      ui::Checkbox("Fresh Dust##softfresh", &softDustFresh);
      PropNote("Every dust puff is drawn every frame, at its own place.\n"
                          "Off: dust is spread over the turns like the glow (cheaper,\n"
                          "and kept dust can sit a little out of place).");
      PropLabel("Dust Size");
      ui::SliderFloat("##softdust", &softDustSize, 0.3f, 1.0f, "%.2f");
      PropNote("The dust picture's size while moving (1 = as when still).\n"
                          "The cost of dust goes as its square.");
      PropLabel("Smallest Puff");
      ui::SliderFloat("##softpuff", &softPuffMin, 0.0f, 8.0f, "%.1f px");
      PropNote("No puff is drawn narrower than this many pixels of the\n"
                          "moving dust picture: narrower ones flicker as they move.\n"
                          "Wider is calmer and softer. 0 = off.");
      PropLabel("Lane Edge");
      ui::SliderFloat("##softedge", &softEdgeMin, 0.0f, 2.0f, "%.2f px");
      PropNote("The least width of the step across a dust lane's edge.\n"
                          "0 = as crisp as when still (it can crawl).");
      PropLabel("Glow Size");
      ui::SliderFloat("##softglow", &softGlowSize, 0.3f, 1.0f, "%.2f");
      PropNote("The glow and gas pictures' size while moving.");
      PropLabel("Glow Turns");
      ui::SliderInt("##softturns", &softGlowTurns, 1, 6);
      PropNote("Frames the glow and gas are spread over (1 = all of them\n"
                          "every frame). With Fresh Dust off, the dust as well.");
    }

    PropHeading("Ground View");
    ui::Checkbox("Ground##lfground", &gLandFast.ground);
    ui::Checkbox("Trees##lftrees", &gLandFast.trees);
    ui::Checkbox("Shadows##lfshadows", &gLandFast.shadows);
    ui::Checkbox("Sky##lfsky", &gLandFast.sky);
    ui::Checkbox("Hidden Space##lfhidden", &gLandFast.hidden);
    ui::Checkbox("Water##lfwater", &gLandFast.water);
    ui::Checkbox("Cloud Light##lfcloudlight", &gLandFast.cloudLight);
    ui::Checkbox("Following Ground##lffollow", &gLandFast.follow);
    ui::SliderFloat("Relief From Orbit##lfrelief", &gLandFast.reliefFar, 1.0f, 12.0f, "%.1f x");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("How much steeper than true the ground's relief is lit when seen from far off. 1 = true slopes, which read as flat from orbit.");
    ui::SliderFloat("Ground Size##lfgsize", &gLandFast.groundSize, 0.5f, 1.0f, "%.2f");
    PropNote("Quicker ways of drawing a world you are on or low over,\n"
                        "one tick box each. Untick one to see the picture and the\n"
                        "speed without it. Not saved.");

    PropLabel("Max Bounces");
    ui::SliderInt("##bounce2", &rtMaxBounces, 0, 4, "%d");

    if (raytracerMethod >= 1) {
      PropLabel("Max Steps");
      ui::SliderInt("##maxsteps", &rtMaxSteps, 32, 1024, "%d");
    }

    ui::SliderFloat("Anti-alias", &cineSSAA, 1.0f, 2.0f, "%.2fx");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Supersampling for the Performant view - higher = less star\n"
                        "flicker while moving, but more GPU cost (cost grows with the square).");

    if (PropSub("Star Catalogue", ImGuiTreeNodeFlags_DefaultOpen)) {
      PropLabel("Star Budget");
      ui::SliderInt("##starbudget", &starBudget, 5000, 400000, "%d", ImGuiSliderFlags_Logarithmic);
      PropNote("Max catalogue stars drawn per frame; chunks off screen cost nothing.");
    }

    PropLabel("Star Points");
    if (ui::SliderInt("##rtpoints", &RenderedObject::rtCloudPointCap, 500, 100000, "%d",
                         ImGuiSliderFlags_Logarithmic))
      rtDirty = true;
    PropNote("How many stars render as individual points. Raise for stills.");

    PropLabel("Dust Points");
    if (ui::SliderInt("##dustdetail", &dustDetail, 200, 20000))
      rtDirty = true;
    PropNote("How many points the dust samples - independent of Star Points (fewer = more mottled).");

    PropLabel("RAM Budget");
    ui::SliderFloat("##ram2", &ramBudgetGB, 1.0f, 128.0f, "%.0f GB");
  }

  // ── Save & Record ──────────────────────────────────────────────────────────
  if (PropSection("Save & Record", ImGuiTreeNodeFlags_DefaultOpen)) {
    PropLabel("Screenshot Path");
    ui::InputText("##imgf2", imagePathBuf, sizeof(imagePathBuf));
    if (ImGui::Button("Snap", ImVec2(-FLT_MIN, 0))) {
      if (cinematicViewEnabled && cinematicRaster) rasterSnapRequested = true; // main loop renders + saves
      else CaptureImage();                                                     // RT snapshot
    }

    PropHeading("Video");
    PropLabel("Recording Path");
    if (recording) ImGui::BeginDisabled();
    ui::InputText("##recf2", recordPathBuf, sizeof(recordPathBuf));
    if (recording) ImGui::EndDisabled();

    PropLabel("Recording FPS");
    if (recording) ImGui::BeginDisabled();
    const char* fpsItems[] = { "24", "30", "60" };
    int fpsIdx = (recordFps == 24) ? 0 : (recordFps == 60) ? 2 : 1;
    if (ui::Combo("##fps2", &fpsIdx, fpsItems, 3))
      recordFps = (fpsIdx == 0) ? 24 : (fpsIdx == 2) ? 60 : 30;
    if (recording) ImGui::EndDisabled();

    PropLabel("Recording Resolution");
    static const struct { const char* label; int w; int h; } resPresets[] = {
      { "80p",    142,   80 }, { "144p",  256,  144 }, { "240p",  426,  240 },
      { "360p",   640,  360 }, { "480p",   854,  480 },
      { "720p",  1280,  720 }, { "1080p", 1920, 1080 },
      { "1440p", 2560, 1440 }, { "4K",    3840, 2160 },
      { "Custom",    0,    0 },
    };
    static const int numPresets = (int)(sizeof(resPresets) / sizeof(resPresets[0]));
    if (recording) ImGui::BeginDisabled();
    if (ui::Combo("##res2", &recordResPreset, [](void*, int idx) -> const char* {
      return resPresets[idx].label;
    }, nullptr, numPresets)) {
      if (recordResPreset < numPresets - 1) {
        recordWidth  = resPresets[recordResPreset].w;
        recordHeight = resPresets[recordResPreset].h;
      }
    }
    if (recording) ImGui::EndDisabled();

    if (recordResPreset == numPresets - 1) {
      if (recording) ImGui::BeginDisabled();
      ImGui::SetNextItemWidth(Em(60));
      if (ImGui::InputInt("##rw2", &recordWidth, 0, 0)) {
        if (recordWidth < 16) recordWidth = 16;
        if (recordWidth > 7680) recordWidth = 7680;
      }
      ImGui::SameLine(); ImGui::Text("x"); ImGui::SameLine();
      ImGui::SetNextItemWidth(Em(60));
      if (ImGui::InputInt("##rh2", &recordHeight, 0, 0)) {
        if (recordHeight < 16) recordHeight = 16;
        if (recordHeight > 4320) recordHeight = 4320;
      }
      if (recording) ImGui::EndDisabled();
    } else {
      PropNote("%dx%d", recordWidth, recordHeight);
    }
  }

  // ── Performance ────────────────────────────────────────────────────────────
  if (PropSection("Performance"))
    DrawBenchmarkPanel();

  EndPanel(kPanRight);
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawBenchmarkPanel — called from DrawRenderingSettings
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DrawBenchmarkPanel() {
  const char* methodLabel[] = { "Simple", "Geodesic", "Geodesic Acyclic" };
  const char* mLabel = (raytracerMethod >= 0 && raytracerMethod <= 2)
                        ? methodLabel[raytracerMethod] : "?";

  // ── Live stats ──
  ImGui::TextDisabled("Method");  ImGui::SameLine(Em(90)); ImGui::Text("%s", mLabel);
  ImGui::TextDisabled("Objects"); ImGui::SameLine(Em(90));
  ImGui::Text("%d RT", (int)rtLastObjectCount);

  if (cinematicViewEnabled && !cinematicRaster) {
    int lw = (rtLiveWidth  > 0) ? rtLiveWidth  : fbWidth;
    int lh = (rtLiveHeight > 0) ? rtLiveHeight : fbHeight;
    ImGui::TextDisabled("Live res"); ImGui::SameLine(Em(90));
    ImGui::Text("%dx%d", lw, lh);

    ImGui::TextDisabled("Dispatch"); ImGui::SameLine(Em(90));
    if (bench.dispatchMs > 0)
      ImGui::Text("%.1f ms", bench.dispatchMs);
    else
      ImGui::TextDisabled("--");

    ImGui::TextDisabled("Frame");    ImGui::SameLine(Em(90));
    ImGui::Text("%.1f ms", bench.frameMs);

    ImGui::TextDisabled("FPS");      ImGui::SameLine(Em(90));
    ImGui::Text("%.1f", bench.fps);
  } else if (cinematicViewEnabled && cinematicRaster) {
    int rw = 0, rh = 0;
    RasterRenderSize(sceneRenderW, sceneRenderH, rw, rh);
    ImGui::TextDisabled("Live res"); ImGui::SameLine(Em(90));
    ImGui::Text("%dx%d", rw, rh);

    ImGui::TextDisabled("Frame");    ImGui::SameLine(Em(90));
    ImGui::Text("%.1f ms", bench.frameMs);

    ImGui::TextDisabled("FPS");      ImGui::SameLine(Em(90));
    ImGui::Text("%.1f", bench.fps);
  } else {
    ImGui::TextDisabled("(raytracer off)");
  }

  // ── Recording live stats ──
  if (recording) {
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    double elapsedSecs = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - bench.recWallStart).count();
    double avgDisp = (recordedFrames > 0)
                      ? bench.recDispatchTotal / recordedFrames : 0.0;
    double recFps  = (elapsedSecs > 0.0) ? recordedFrames / elapsedSecs : 0.0;

    ImGui::TextDisabled("Rec res");  ImGui::SameLine(Em(90));
    ImGui::Text("%dx%d", recordWidth, recordHeight);

    ImGui::TextDisabled("Rec disp"); ImGui::SameLine(Em(90));
    if (bench.recLastFrameMs > 0)
      ImGui::Text("%.1f ms", bench.recLastFrameMs);
    else
      ImGui::TextDisabled("--");

    ImGui::TextDisabled("Frames");   ImGui::SameLine(Em(90));
    ImGui::Text("%d", recordedFrames);

    ImGui::TextDisabled("Elapsed");  ImGui::SameLine(Em(90));
    int em = (int)(elapsedSecs / 60);
    int es = (int)elapsedSecs % 60;
    ImGui::Text("%d:%02d", em, es);

    ImGui::TextDisabled("Avg disp"); ImGui::SameLine(Em(90));
    if (avgDisp > 0)
      ImGui::Text("%.1f ms", avgDisp);
    else
      ImGui::TextDisabled("--");

    ImGui::TextDisabled("Avg fps");  ImGui::SameLine(Em(90));
    ImGui::Text("%.2f", recFps);
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// The play state is ONE, whichever view is up: paused, the direction, the step,
// the playhead and the date. What differs is only what a change of step does:
// the editor rewinds to where the recording began (clearSimulation),
// exploration drops the recording and carries on from where things are.
// ─────────────────────────────────────────────────────────────────────────────

// The furthest frame of what plays (not of what waits: UpdatePlayHolds).
unsigned int Renderer::SimFrame(const std::vector<PhysicsObject>& physicsObjects,
                                const std::vector<std::unique_ptr<CloudObject>>& clouds) const {
  unsigned int f = 0;
  for (const auto& o : physicsObjects)
    if (o.simulatePhysics && !o.playHold && !o.inertSlot()) f = std::max(f, o.getTimeframe());
  for (const auto& c : clouds)
    if (c && c->simulatePhysics && !CloudHeld(c.get()) && c->renderedObject.simulatableParticleCount() > 0)
      f = std::max(f, c->getTimeframe());
  return f;
}

// Everything simulated to one recorded frame, and the date with it.
void Renderer::GoToFrame(std::vector<PhysicsObject>& physicsObjects,
                         std::vector<std::unique_ptr<CloudObject>>& clouds, unsigned int frame) {
  const double was = (double)SimFrame(physicsObjects, clouds);
  for (auto& o : physicsObjects) o.setTimeframeAndRestore(frame);
  for (auto& c : clouds) if (c) c->setTimeframeAndRestore(frame);
  simFrameSeen = SimFrame(physicsObjects, clouds);
  simClockYears += ((double)simFrameSeen - was) * simClockStep;
  CarryCameraOverJump(physicsObjects, clouds);
}

// Before everything is put back where the recording began: the date goes too.
void Renderer::NoteSimulationReset(const std::vector<PhysicsObject>& physicsObjects,
                                   const std::vector<std::unique_ptr<CloudObject>>& clouds) {
  simClockYears -= (double)SimFrame(physicsObjects, clouds) * simClockStep;
  simFrameSeen = 0;
}

// Drop the recorded frames and leave everything where it is.
void Renderer::ForgetRecording(std::vector<PhysicsObject>& physicsObjects,
                               std::vector<std::unique_ptr<CloudObject>>& clouds, bool keepStart) {
  if (SimFrame(physicsObjects, clouds) > 0) { timelinePlayhead = 0; continuousPlayhead = 0.0; }
  collision::CarryOn(physicsObjects);
  for (auto& o : physicsObjects) { if (keepStart) o.clearKeepingStart(); else o.startFromHere(); }
  for (auto& c : clouds) if (c) c->startFromHere();
  simFrameSeen = 0;
  frameSeenStep = 0; frameCloudDrift = dvec3{0.0, 0.0, 0.0};
}

// Moves the playhead with what was played this frame. Both views call it, once
// a frame, after everything has been stepped.
Renderer::PlayheadState Renderer::StepPlayhead(const std::vector<PhysicsObject>& physicsObjects,
                                               const std::vector<std::unique_ptr<CloudObject>>& clouds) {
  // Compute current / max frame. curFrame tracks the simulated bodies (all
  // advance in lockstep); anySimulated decides whether the playhead follows
  // the simulation or self-advances (keyframe-only / empty scenes).
  unsigned int maxBuf = 0, curFrame = 0;
  bool anySimulated = false;
  for (auto& obj : physicsObjects) {
    if (obj.getBufferSize() > maxBuf) maxBuf = obj.getBufferSize();
    if (obj.simulatePhysics) {
      anySimulated = true;
      if (obj.getTimeframe() > curFrame) curFrame = obj.getTimeframe();
    }
  }
  for (auto& c : clouds) {
    if (!c) continue;
    if (c->getBufferSize() > maxBuf) maxBuf = c->getBufferSize();
    // Only clouds that can actually STEP count: a physics-on cloud with no
    // simulatable particles never advances its timeframe, and letting it set
    // anySimulated pinned the playhead at 0 for the whole scene — cameras,
    // keyframes, everything.
    if (c->simulatePhysics && c->renderedObject.simulatableParticleCount() > 0) {
      anySimulated = true;
      if (c->getTimeframe() > curFrame) curFrame = c->getTimeframe();
    }
  }

  // ── Editable timeline domain (independent of simulated footage) ──
  // The ruler always exists so cameras can be keyframed before playing.
  // Its length never drops below the simulated buffer or any existing marker,
  // so scroll-zoom can't hide real data.
  unsigned int minDomain = 60;
  if (maxBuf > minDomain) minDomain = maxBuf;
  auto bumpKf = [&](unsigned int f) { if (f + 1 > minDomain) minDomain = f + 1; };
  for (auto& kf : cameraKeyframes) bumpKf(kf.frame);
  for (auto& cam : sceneCameras) for (auto& kf : cam.keyframes) bumpKf(kf.frame);
  for (auto& o : physicsObjects) if (!o.simulatePhysics) for (auto& kf : o.keyframes) bumpKf(kf.frame);
  for (auto& c : clouds) if (c && !c->simulatePhysics) for (auto& kf : c->keyframes) bumpKf(kf.frame);
  for (auto& kp : keypoints) bumpKf(kp.frame);
  if (recStartFrame >= 0) bumpKf((unsigned int)recStartFrame);
  if (recStopFrame  >= 0) bumpKf((unsigned int)recStopFrame);

  // The ruler shows timelineFrames frames starting at timelineStart. Zoom sets
  // the first, the bar under the lanes the second, so zooming in no longer
  // hides what is further along. Until you zoom inside the footage the ruler
  // keeps showing all of it, as it always did.
  if (timelineFit && timelineFrames < minDomain) timelineFrames = minDomain;
  if (timelineFrames < 10) timelineFrames = 10;
  if (timelineFrames >= minDomain) { timelineStart = 0; timelineFit = true; }
  else if (timelineStart > minDomain - timelineFrames) timelineStart = minDomain - timelineFrames;
  unsigned int domain = std::max(minDomain, timelineFrames);      // the whole timeline

  // While playing the playhead follows the simulation when physics exists;
  // with no physics it advances on its own so keyframed cameras still animate.
  // While paused it is owned here and edited by the slider / lane clicks.
  const unsigned int playheadAtEntry = timelinePlayhead;
  const double maxFrame = (double)(domain > 0 ? domain - 1 : 0);
  if (!paused) {
    if (anySimulated) {
      timelinePlayhead = curFrame;
      continuousPlayhead = (double)curFrame;                 // sim owns it → resync
    } else if (playingForward) {
      // Advance the CONTINUOUS playhead by the exact (un-floored) rate; the
      // integer playhead follows it. The camera samples the continuous one, so
      // it moves smoothly instead of hopping whole frames.
      continuousPlayhead += (double)framesPerTickExact;
      if (continuousPlayhead > maxFrame) continuousPlayhead = maxFrame;
      timelinePlayhead = (unsigned int)(continuousPlayhead + 1e-9);
    } else {
      continuousPlayhead -= (double)framesPerTickExact;
      if (continuousPlayhead < 0.0) continuousPlayhead = 0.0;
      timelinePlayhead = (unsigned int)(continuousPlayhead + 1e-9);
    }
  }
  if (timelinePlayhead > domain - 1) timelinePlayhead = domain - 1;
  if (continuousPlayhead > maxFrame) continuousPlayhead = maxFrame;

  simAny = anySimulated;
  if (anySimulated) {
    const unsigned int now = SimFrame(physicsObjects, clouds);
    if (!paused && !playingForward) {
      // Back at the first frame there is nothing earlier: the date stops with
      // it, and play stops there, ready to go forward.
      const int moved = (simFrameSeen > now) ? (int)(simFrameSeen - now) : 0;
      if (framesThisTick > moved) simClockYears += (double)(framesThisTick - moved) * simClockStep;
      if (now == 0 && !recording) { paused = true; playingForward = true; }
    }
    simFrameSeen = now;
  }
  playheadMoved = (timelinePlayhead != playheadAtEntry);
  return { maxBuf, minDomain, domain, playheadAtEntry };
}

// The timeline in exploration: shown while time plays, only to look at. The
// ruler, the recorded part, the playhead, and a row for each lane the editor
// has (names and keys, no buttons). Drawn straight on the screen, so it never
// takes a click.
void Renderer::DrawExplorePlayPanel(const std::vector<PhysicsObject>& physicsObjects,
                                    const std::vector<std::unique_ptr<CloudObject>>& clouds,
                                    unsigned int maxBuf, unsigned int minDomain) {
  static float  fade = 0.0f;
  static double span = 300.0;
  const float dt = ImGui::GetIO().DeltaTime;
  const float goal = (!paused && exploreFlying()) ? 1.0f : 0.0f;
  fade += (goal - fade) * (1.0f - std::exp(-dt * 9.0f));
  if (std::fabs(goal - fade) < 0.004f) fade = goal;
  // The ruler doubles when the footage outgrows it, gliding to the new length.
  double wantSpan = 300.0;
  while (wantSpan < (double)minDomain) wantSpan *= 2.0;
  span = fade <= 0.0f ? wantSpan : span * std::pow(wantSpan / span, 1.0 - std::exp(-(double)dt * 5.0));
  const float A = fade * atlasFade;                 // M hides this with everything else over the view
  explorePanelTop = 0.0f;
  if (A <= 0.004f) return;

  struct Lane { const char* name; const std::vector<CameraKeyframe>* keys; };
  std::vector<std::string> cloudNames;
  cloudNames.reserve(clouds.size());                // the lanes point into it
  std::vector<Lane> lanes;
  lanes.push_back({"Freecam", &cameraKeyframes});
  for (const SceneCamera& c : sceneCameras) lanes.push_back({c.name.c_str(), &c.keyframes});
  for (const PhysicsObject& o : physicsObjects) {
    if (o.simulatePhysics || (o.isUniverseSlot() && (o.inertSlot() || o.keyframes.empty()))) continue;
    lanes.push_back({o.name.c_str(), &o.keyframes});
  }
  for (int ci = 0; ci < (int)clouds.size(); ++ci) {
    const CloudObject* c = clouds[(size_t)ci].get();
    if (!c || c->simulatePhysics || (c->uniRecord >= 0 && c->keyframes.empty())) continue;
    cloudNames.push_back(c->name.empty() ? "Cloud " + std::to_string(ci) : c->name);
    lanes.push_back({cloudNames.back().c_str(), &c->keyframes});
  }
  // A handful at most, the ones with keys first.
  const size_t kMost = 6;
  size_t more = 0;
  if (lanes.size() > kMost) {
    std::stable_partition(lanes.begin() + 1, lanes.end(), [](const Lane& l) { return !l.keys->empty(); });
    more = lanes.size() - (kMost - 1);
    lanes.resize(kMost - 1);
  }

  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImDrawList* dl = ImGui::GetBackgroundDrawList();
  ImFont* font = ImGui::GetFont();
  const float fs = ImGui::GetFontSize() * 0.92f, small = fs * 0.88f;
  const float padX = Em(18.0f), padY = Em(12.0f), rulerH = Em(20.0f), rowH = Em(20.0f), round = Em(18.0f);
  auto col = [&](int r, int g, int b, float a) { return IM_COL32(r, g, b, (int)(std::clamp(a * A, 0.0f, 1.0f) * 255.0f)); };
  auto width = [&](const char* t) { return font->CalcTextSizeA(fs, FLT_MAX, 0.0f, t).x; };

  float nameW = Em(60.0f);
  for (const Lane& l : lanes) nameW = std::max(nameW, width(l.name));
  nameW = std::min(nameW, Em(150.0f)) + Em(14.0f);

  const float w = std::floor(std::min(vp->WorkSize.x * 0.56f, Em(760.0f)));
  const float h = std::floor(padY * 2.0f + rulerH + Em(8.0f) + rowH * (float)(lanes.size() + (more ? 1 : 0)));
  const ImVec2 p0(std::floor(vp->WorkPos.x + (vp->WorkSize.x - w) * 0.5f),
                  std::floor(vp->WorkPos.y + vp->WorkSize.y - Em(42.0f) - h + (1.0f - fade) * Em(10.0f)));
  const ImVec2 p1(p0.x + w, p0.y + h);
  explorePanelTop = p0.y;

  for (int i = 4; i >= 1; --i) {                    // a soft shadow
    const float g = Em(2.5f) * (float)i;
    dl->AddRectFilled(ImVec2(p0.x - g, p0.y - g + Em(3.0f)), ImVec2(p1.x + g, p1.y + g + Em(3.0f)), col(0, 0, 0, 0.05f), round + g);
  }
  dl->AddRectFilled(p0, p1, col(22, 24, 31, 0.72f), round);
  dl->AddRect(p0, p1, col(255, 255, 255, 0.12f), round, 0, 1.0f);

  const float x0 = p0.x + padX + nameW, x1 = p1.x - padX, rw = x1 - x0;
  const float ry = p0.y + padY, lanesY = ry + rulerH + Em(8.0f);
  const float lanesEnd = lanesY + rowH * (float)lanes.size();
  auto X = [&](double f) { return x0 + (float)(f / (span - 1.0)) * rw; };

  // Labelled ticks at a round number of frames about 90 px apart.
  const double raw = std::max((double)Em(90.0f) * span / (double)rw, 1.0);
  const double p10 = std::pow(10.0, std::floor(std::log10(raw))), m = raw / p10;
  const double major = (m <= 1.0 ? 1.0 : m <= 2.0 ? 2.0 : m <= 5.0 ? 5.0 : 10.0) * p10;
  const double minor = major >= 5.0 ? major / 5.0 : major;
  for (long long i = 0; (double)i * minor <= span - 1.0; ++i) {
    const double f = (double)i * minor;
    const bool big = std::fabs(std::fmod(f + major * 0.5, major) - major * 0.5) < minor * 0.5;
    const float x = std::floor(X(f)) + 0.5f;
    dl->AddLine(ImVec2(x, ry + rulerH - (big ? Em(9.0f) : Em(4.0f))), ImVec2(x, ry + rulerH), col(200, 206, 220, big ? 0.55f : 0.28f), 1.0f);
    if (!big) continue;
    dl->AddLine(ImVec2(x, lanesY), ImVec2(x, lanesEnd), col(255, 255, 255, 0.06f), 1.0f);
    char t[24]; std::snprintf(t, sizeof(t), "%lld", (long long)std::llround(f));
    if (x + Em(4.0f) + font->CalcTextSizeA(small, FLT_MAX, 0.0f, t).x < x1)
      dl->AddText(font, small, ImVec2(x + Em(4.0f), ry - Em(1.0f)), col(170, 177, 192, 0.85f), t);
  }
  // How much has been recorded.
  const float sy = ry + rulerH + Em(1.0f), sh = Em(3.0f);
  dl->AddRectFilled(ImVec2(x0, sy), ImVec2(x1, sy + sh), col(255, 255, 255, 0.10f), sh * 0.5f);
  if (maxBuf > 1) dl->AddRectFilled(ImVec2(x0, sy), ImVec2(std::clamp(X((double)maxBuf - 1.0), x0 + sh, x1), sy + sh), col(90, 170, 120, 0.95f), sh * 0.5f);

  for (size_t i = 0; i < lanes.size(); ++i) {
    const float y = lanesY + rowH * (float)i, mid = y + rowH * 0.5f;
    dl->AddRectFilled(ImVec2(x0, y + 1.0f), ImVec2(x1, y + rowH - 1.0f), col(255, 255, 255, 0.045f), Em(5.0f));
    dl->PushClipRect(ImVec2(p0.x, y), ImVec2(x0 - Em(8.0f), y + rowH), true);
    dl->AddText(font, fs, ImVec2(p0.x + padX, std::floor(mid - fs * 0.5f)), col(214, 219, 230, 0.92f), lanes[i].name);
    dl->PopClipRect();
    for (const CameraKeyframe& k : *lanes[i].keys) {
      const float x = X((double)k.frame), r = Em(5.0f);
      if (x > x1 + 1.0f) continue;
      dl->AddQuadFilled(ImVec2(x, mid - r), ImVec2(x + r, mid), ImVec2(x, mid + r), ImVec2(x - r, mid), col(255, 205, 90, 0.95f));
    }
  }
  if (more) {
    char t[32]; std::snprintf(t, sizeof(t), "and %zu more", more);
    dl->AddText(font, small, ImVec2(p0.x + padX, std::floor(lanesEnd + (rowH - small) * 0.5f)), col(150, 157, 172, 0.8f), t);
  }

  const float px = std::floor(std::clamp(X(continuousPlayhead), x0, x1)) + 0.5f, hw = Em(5.0f);
  const ImU32 red = col(235, 85, 75, 1.0f);
  dl->AddLine(ImVec2(px, ry + Em(4.0f)), ImVec2(px, lanesEnd), red, 1.5f);
  dl->AddRectFilled(ImVec2(px - hw, ry), ImVec2(px + hw, ry + Em(8.0f)), red, 2.0f);
  dl->AddTriangleFilled(ImVec2(px - hw, ry + Em(8.0f)), ImVec2(px + hw, ry + Em(8.0f)), ImVec2(px, ry + Em(13.0f)), red);
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawTimeline  (docked bottom-left — timeline slider + stats)
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DrawTimeline(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds,
                            const SceneCallbacks& cb) {
  ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
  PanelTabClass();
  const bool shown = TabBegin("Timeline", nullptr, flags);


  const PlayheadState ph = StepPlayhead(physicsObjects, clouds);
  const unsigned int maxBuf = ph.maxBuf, minDomain = ph.minDomain, domain = ph.domain, playheadAtEntry = ph.entry;
  float denom = (float)(timelineFrames - 1);                       // frames across the ruler
  auto rulerT = [&](double frame) { return (float)((frame - (double)timelineStart) / (double)denom); };
  // Playing off the edge of the ruler turns the page.
  if (!paused && (timelinePlayhead < timelineStart || timelinePlayhead > timelineStart + timelineFrames - 1))
    timelineStart = std::min(timelinePlayhead, domain - timelineFrames);

  // Behind another tab: time goes on, but nothing is drawn and no click is taken.
  ImGuiWindow* tlWindow = ImGui::GetCurrentWindow();
  if (!shown) {
    ImGui::End();
    return;
  }

  // Keypoint markers
  // Stats line, with where the playhead is
  {
    char where[96];
    if (maxBuf > 0)
      std::snprintf(where, sizeof(where), "frame %u / %u  (sim %u, t = %s)", timelinePlayhead, domain - 1, maxBuf - 1,
                    units::FormatTimeYears((double)timelinePlayhead * units::kDtYears * (double)simSpeed).c_str());
    else
      std::snprintf(where, sizeof(where), "frame %u / %u  (no sim yet)", timelinePlayhead, domain - 1);
    ImGui::TextDisabled("FPS: %.0f  |  Objects: %zu  |  %s  |  %s  |  %s",
      ImGui::GetIO().Framerate, physicsObjects.size(),
      paused ? "PAUSED" : (playingForward ? "FWD" : "REV"), MainSlotLabel(), where);
  }
  DrawSimulationRow(cb);

  // Names down the left, the ruler and every lane to the right of them.
  const float tlNameW = Em(210);
  ImVec2 sliderPos = ImGui::GetCursorScreenPos();
  sliderPos.x += tlNameW;
  float sliderW = std::max(ImGui::GetContentRegionAvail().x - tlNameW - ImGui::GetStyle().ScrollbarSize - 2.0f, 50.0f);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float tlRulerH = ImGui::GetFrameHeight() + 2.0f;
  const ImU32 tlPlayCol = IM_COL32(235, 85, 75, 255);

  // Tick spacing: labelled ticks at a round number of frames about 90 px
  // apart, with unlabelled ones between.
  unsigned long long tlMajor = 1, tlMinor = 0;
  {
    const double raw = std::max(90.0 * (double)denom / (double)sliderW, 1.0);
    const double p10 = std::pow(10.0, std::floor(std::log10(raw)));
    const double m = raw / p10;
    tlMajor = (unsigned long long)std::llround((m <= 1.0 ? 1.0 : m <= 2.0 ? 2.0 : m <= 5.0 ? 5.0 : 10.0) * p10);
    if (tlMajor < 1) tlMajor = 1;
    tlMinor = (tlMajor % 5 == 0) ? tlMajor / 5 : (tlMajor % 2 == 0 ? tlMajor / 2 : 0);
  }
  // Ruler
  {
    const ImVec2 r0 = sliderPos, r1(sliderPos.x + sliderW, sliderPos.y + tlRulerH);
    dl->AddRectFilled(r0, r1, themeModern ? ImGui::GetColorU32(ImGuiCol_FrameBg) : IM_COL32(30, 30, 40, 200));
    const unsigned long long stepT = tlMinor ? tlMinor : tlMajor;
    const unsigned long long last = (unsigned long long)timelineStart + timelineFrames - 1;
    dl->PushClipRect(r0, r1, true);
    for (unsigned long long f = ((unsigned long long)timelineStart + stepT - 1) / stepT * stepT; f <= last; f += stepT) {
      const float x = std::floor(sliderPos.x + rulerT((double)f) * sliderW) + 0.5f;
      const bool major = (f % tlMajor) == 0;
      dl->AddLine(ImVec2(x, major ? r0.y + tlRulerH * 0.45f : r1.y - 5.0f), ImVec2(x, r1.y),
                  major ? IM_COL32(150, 155, 170, 200) : IM_COL32(110, 115, 130, 130));
      if (major) {
        char lb[24]; std::snprintf(lb, sizeof(lb), "%llu", f);
        dl->AddText(ImVec2(x + 4.0f, r0.y + 1.0f), ImGui::GetColorU32(ImGuiCol_TextDisabled), lb);
      }
    }
    dl->PopClipRect();
  }

  for (auto& kp : keypoints) {
    float t = rulerT(kp.frame);
    if (t < 0.0f || t > 1.0f) continue;
    float xPos = sliderPos.x + t * sliderW;
    dl->AddTriangleFilled(
      ImVec2(xPos - 4, sliderPos.y - 2),
      ImVec2(xPos + 4, sliderPos.y - 2),
      ImVec2(xPos,     sliderPos.y + 6),
      IM_COL32(255, 220, 50, 220));
    if (std::abs(ImGui::GetMousePos().x - xPos) < 8 &&
        std::abs(ImGui::GetMousePos().y - (sliderPos.y + 2)) < 10) {
      ImGui::BeginTooltip();
      ImGui::Text("%s (frame %u)", kp.label.c_str(), kp.frame);
      ImGui::EndTooltip();
      if (ImGui::IsMouseClicked(0)) {
        paused = true;
        timelinePlayhead = kp.frame;
        continuousPlayhead = (double)kp.frame;              // keypoint jump → resync
        GoToFrame(physicsObjects, clouds, kp.frame);
      }
    }
  }

  // Slider
  int frameInt = (int)timelinePlayhead;
  ImGui::SetCursorScreenPos(sliderPos);
  ImGui::InvisibleButton("##tl", ImVec2(sliderW, tlRulerH));
  const bool rulerHovered = ImGui::IsItemHovered();
  if (ImGui::IsItemActive()) {
    const float mt = std::clamp((ImGui::GetMousePos().x - sliderPos.x) / sliderW, 0.0f, 1.0f);
    frameInt = (int)std::min<unsigned int>(timelineStart + (unsigned int)(mt * denom + 0.5f), domain - 1);
  }
  if (frameInt != (int)timelinePlayhead) {
    paused = true;
    timelinePlayhead = (unsigned int)frameInt;
    continuousPlayhead = (double)frameInt;                  // scrub → resync camera playhead
    GoToFrame(physicsObjects, clouds, (unsigned int)frameInt);
  }

  // Did the playhead move this frame (play-advance or scrub)? Non-simulated
  // bodies and keyframed cameras interpolate only when it did.
  playheadMoved = (timelinePlayhead != playheadAtEntry);

  // Simulated-footage indicator: shaded strip under the slider showing how
  // much real recorded footage exists (0 .. maxBuf-1) against the full ruler.
  {
    ImVec2 sMin = ImGui::GetItemRectMin();
    ImVec2 sMax = ImGui::GetItemRectMax();
    float stripY = sMax.y + 1.0f;
    dl->AddRectFilled(ImVec2(sMin.x, stripY), ImVec2(sMax.x, stripY + 3.0f),
                      themeModern ? ImGui::GetColorU32(ImGuiCol_FrameBgActive) : IM_COL32(48, 52, 62, 200));
    if (maxBuf > 0) {
      float tEnd = std::clamp(rulerT(maxBuf - 1), 0.0f, 1.0f);
      dl->AddRectFilled(ImVec2(sMin.x, stripY),
                        ImVec2(sMin.x + tEnd * (sMax.x - sMin.x), stripY + 3.0f),
                        IM_COL32(90, 170, 120, 230));
    }
  }

  ImGui::Dummy(ImVec2(0.0f, 3.0f));                      // room for the footage strip

  // Right-click the ruler → add keypoint
  if (rulerHovered && ImGui::IsMouseClicked(1)) {
    ImGui::OpenPopup("AddKeypoint");
    keypointLabelBuf[0] = '\0';
  }
  if (ImGui::BeginPopup("AddKeypoint")) {
    ImGui::Text("Add keypoint at frame %d", frameInt);
    ImGui::SetNextItemWidth(Em(150));
    ImGui::InputText("Label##kp", keypointLabelBuf, sizeof(keypointLabelBuf));
    if (ImGui::Button("Add")) {
      std::string lbl = keypointLabelBuf[0] ? keypointLabelBuf : ("Key " + std::to_string(frameInt));
      keypoints.push_back(Keypoint{(unsigned int)frameInt, lbl});
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }

  // Everything below the ruler scrolls up and down in its own area, with a bar
  // on the right; the ruler above and the scroll and zoom row below stay put.
  const float tlBottomRowH = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
  ImGui::BeginChild("##tllanes", ImVec2(0.0f, std::max(ImGui::GetContentRegionAvail().y - tlBottomRowH, ImGui::GetFrameHeight() * 2.0f)));
  dl = ImGui::GetWindowDrawList();
  const bool lanesHovered = ImGui::IsWindowHovered();
  const float tlLanesTop = ImGui::GetCursorScreenPos().y;
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 2.0f));
  int tlRow = 0;

  // One lane's band: flat, alternating, with the ruler's labelled ticks
  // carried down through it.
  auto laneBand = [&](const ImVec2& laneP, float laneH, bool selected) {
    const ImU32 base = themeModern ? ImGui::GetColorU32(ImGuiCol_FrameBg) : IM_COL32(30, 30, 40, 170);
    dl->AddRectFilled(laneP, ImVec2(laneP.x + sliderW, laneP.y + laneH), base);
    if (tlRow++ & 1) dl->AddRectFilled(laneP, ImVec2(laneP.x + sliderW, laneP.y + laneH), IM_COL32(255, 255, 255, 7));
    const unsigned long long last = (unsigned long long)timelineStart + timelineFrames - 1;
    for (unsigned long long f = ((unsigned long long)timelineStart + tlMajor - 1) / tlMajor * tlMajor; f <= last; f += tlMajor) {
      const float x = std::floor(laneP.x + rulerT((double)f) * sliderW) + 0.5f;
      dl->AddLine(ImVec2(x, laneP.y), ImVec2(x, laneP.y + laneH), IM_COL32(255, 255, 255, 16));
    }
    if (selected) dl->AddRect(laneP, ImVec2(laneP.x + sliderW, laneP.y + laneH), IM_COL32(150, 130, 70, 200));
  };
  auto laneName = [&](const ImVec2& rowP, float laneH, const char* name, bool selected) {
    dl->PushClipRect(rowP, ImVec2(sliderPos.x - 6.0f, rowP.y + laneH), true);
    dl->AddText(ImVec2(rowP.x + 4.0f, rowP.y + (laneH - ImGui::GetFontSize()) * 0.5f),
                selected ? IM_COL32(255, 219, 128, 255) : IM_COL32(158, 163, 178, 255), name);
    dl->PopClipRect();
  };
  // Small buttons at the right of the name column, on the row about to be drawn.
  auto nameButtons = [&](std::initializer_list<const char*> labels, std::initializer_list<const char*> tips) -> int {
    const ImGuiStyle& st = ImGui::GetStyle();
    const ImVec2 cur = ImGui::GetCursorScreenPos();
    float total = 0.0f;
    for (const char* l : labels) total += ImGui::CalcTextSize(l, nullptr, true).x + st.FramePadding.x * 2.0f + 4.0f;
    float x = sliderPos.x - 2.0f - total;
    int hit = -1, i = 0;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(st.FramePadding.x, 1.0f));
    const float by = cur.y + (ImGui::GetFrameHeight() + st.FramePadding.y * 2.0f - 2.0f - ImGui::GetFrameHeight()) * 0.5f;
    for (const char* l : labels) {
      ImGui::SetCursorScreenPos(ImVec2(x, by));
      if (ImGui::Button(l)) hit = i;
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", *(tips.begin() + i));
      x += ImGui::GetItemRectSize().x + 4.0f;
      ++i;
    }
    ImGui::PopStyleVar();
    ImGui::SetCursorScreenPos(cur);
    return hit;
  };


  // ── Timeline keyframe lanes — one per camera, all identical in style ──
  // A single helper draws every lane (freecam + spawned cameras) the same way,
  // so new timeline-driven objects can be added later with zero visual drift.
  // onJump restores that lane's owner to the clicked keyframe; returns the
  // keyframe index to delete (right-click), or -1.
  auto drawKeyframeLane = [&](const char* name, int laneId,
                              std::vector<CameraKeyframe>& kfs,
                              bool selected,
                              const std::function<void(const CameraKeyframe&)>& onJump) -> int {
    const ImVec2 rowP = ImGui::GetCursorScreenPos();
    ImVec2 laneP(sliderPos.x, rowP.y);
    const float laneH = ImGui::GetFrameHeight();
    ImGui::SetCursorScreenPos(laneP);
    ImGui::Dummy(ImVec2(sliderW, laneH));
    if (!ImGui::IsItemVisible() && !(kfDragLane == laneId && kfDragIndex >= 0)) { ++tlRow; return -1; }   // scrolled out of sight
    laneName(rowP, laneH, name, selected);
    laneBand(laneP, laneH, selected);
    float yMid = laneP.y + laneH * 0.5f;
    int delK = -1;

    // Pixels of vertical travel for the full 0..1 smoothness range.
    constexpr float kSmoothPx   = 90.0f;
    constexpr float kAxisDeadPx = 4.0f;
    const bool laneDrag = (kfDragLane == laneId && kfDragIndex >= 0 && kfDragIndex < (int)kfs.size());

    // 1) Apply the live drag FIRST, so the curve and every diamond drawn below
    //    reflect this frame's mouse, not last frame's.
    if (laneDrag) {
      CameraKeyframe& ck = kfs[kfDragIndex];
      const ImVec2 m = ImGui::GetMousePos();
      const float dx = m.x - kfDragStartX, dy = m.y - kfDragStartY;
      // Lock the gesture to the axis that wins first past the dead zone.
      if (kfDragAxis == 0 && std::max(std::fabs(dx), std::fabs(dy)) > kAxisDeadPx)
        kfDragAxis = (std::fabs(dx) >= std::fabs(dy)) ? 1 : 2;
      if (kfDragAxis == 1) {
        // Retime from the mouse X position (the diamond snaps under the cursor).
        float mt = (m.x - laneP.x) / sliderW;
        mt = mt < 0.0f ? 0.0f : (mt > 1.0f ? 1.0f : mt);
        ck.frame = timelineStart + (unsigned int)(mt * denom + 0.5f);
        kfDragMoved = true;
      } else if (kfDragAxis == 2) {
        // Up = smoother. Relative to where the press started, so the value
        // never jumps on grab.
        ck.smooth = std::clamp(kfDragStartSmooth - dy / kSmoothPx, 0.0f, 1.0f);
        kfDragMoved = true;
      }
    }

    // 2) While a key on this lane is being dragged, the lane becomes a curve
    //    editor: the path's value against time, drawn THROUGH the diamonds so a
    //    sharp key reads as a kink and a smooth one as a bend. Value = position
    //    along the keys' principal axis (a camera path almost always moves);
    //    a lane whose keys share a position falls back to the angle with the
    //    widest swing. Only visible during the drag; goes on the foreground
    //    list so neighbouring lanes' text cannot cover it.
    const bool curveOn = laneDrag && kfDragMoved && kfs.size() >= 2;
    std::vector<float> keyY(kfs.size(), yMid);
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    if (curveOn) {
      // A camera's keys as they stand now, round what they belong to.
      KeyOrigin org;
      const std::vector<CameraKeyframe> ev = laneId < 1000
        ? ResolveKeyframes(kfs, physicsObjects, clouds, (double)kfs[(size_t)kfDragIndex].frame, laneId < 0 ? -1.0 : 1.0, org) : kfs;
      // Scalar chooser.
      double mean[3] = {0, 0, 0};
      for (auto& k : ev) for (int c = 0; c < 3; c++) mean[c] += k.pos[c];
      for (int c = 0; c < 3; c++) mean[c] /= (double)kfs.size();
      double cov[3][3] = {{0,0,0},{0,0,0},{0,0,0}};
      for (auto& k : ev) {
        const double d[3] = { k.pos[0]-mean[0], k.pos[1]-mean[1], k.pos[2]-mean[2] };
        for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) cov[r][c] += d[r]*d[c];
      }
      double axis[3] = {0.577, 0.577, 0.577};
      const double tr = cov[0][0] + cov[1][1] + cov[2][2];
      // Position variance must be SIGNIFICANT relative to the position magnitude.
      // At universe scale (2.6e15 AU) a "held" position differs between keys only
      // by the double ULP (~0.5 AU) — pure noise — and projecting the graph onto
      // that noisy axis made the curve jagged. Treat it as a shared position and
      // graph the angle/zoom that is actually changing instead.
      const double meanMagSq = mean[0]*mean[0] + mean[1]*mean[1] + mean[2]*mean[2];
      const bool usePos = tr > 1e-18 * (ev[(size_t)kfDragIndex].tie ? meanMagSq : std::max(1.0, meanMagSq));
      if (usePos) {
        for (int it = 0; it < 12; it++) {          // power iteration → principal axis
          double nx[3] = {0, 0, 0};
          for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) nx[r] += cov[r][c] * axis[c];
          const double l = std::sqrt(nx[0]*nx[0] + nx[1]*nx[1] + nx[2]*nx[2]);
          if (l <= 0.0) break;
          for (int c = 0; c < 3; c++) axis[c] = nx[c] / l;
        }
      }
      int angCh = 0;                                  // 0 rotation, 1 pitch, 2 roll, 3 zoom
      if (!usePos) {
        float lo[4] = {1e30f,1e30f,1e30f,1e30f}, hi[4] = {-1e30f,-1e30f,-1e30f,-1e30f};
        for (auto& k : ev) {
          const float v[4] = { k.rotation, k.pitch, k.roll, k.zoom };
          for (int c = 0; c < 4; c++) { lo[c] = std::min(lo[c], v[c]); hi[c] = std::max(hi[c], v[c]); }
        }
        float best = -1.0f;
        for (int c = 0; c < 4; c++) if (hi[c] - lo[c] > best) { best = hi[c] - lo[c]; angCh = c; }
      }
      auto scalar = [&](const KeyframePose& p) -> double {
        if (usePos) return (p.pos[0]-mean[0])*axis[0] + (p.pos[1]-mean[1])*axis[1] + (p.pos[2]-mean[2])*axis[2];
        const float v[4] = { p.rotation, p.pitch, p.roll, p.zoom };
        return (double)v[angCh];
      };

      // Sample across the lane's pixel width.
      const int N = std::clamp((int)(sliderW / 2.0f), 64, 512);
      std::vector<float> sx((size_t)N), sv((size_t)N);
      const double fFirst = (double)kfs.front().frame, fLast = (double)kfs.back().frame;
      double vmin = 1e300, vmax = -1e300;
      for (int i = 0; i < N; i++) {
        const double f = (double)timelineStart + (double)denom * (double)i / (double)(N - 1);   // ruler frame at this pixel
        KeyframePose p; EvalKeyframesAt(ev, f, p);
        sx[(size_t)i] = laneP.x + (float)i / (float)(N - 1) * sliderW;
        sv[(size_t)i] = (float)scalar(p);
        vmin = std::min(vmin, (double)sv[(size_t)i]); vmax = std::max(vmax, (double)sv[(size_t)i]);
      }
      const double span = std::max(vmax - vmin, 1e-12);
      const float R = 26.0f;                          // half-height of the curve band
      auto toY = [&](double v) { return (float)(yMid + R - (v - vmin) / span * 2.0 * R); };

      // Held ends (outside [first, last]) dim; the live part bright.
      for (int i = 0; i + 1 < N; i++) {
        const double f = (double)timelineStart + (double)denom * (double)i / (double)(N - 1);
        const bool held = f < fFirst || f > fLast;
        fg->AddLine(ImVec2(sx[(size_t)i], toY(sv[(size_t)i])), ImVec2(sx[(size_t)i+1], toY(sv[(size_t)i+1])),
                    held ? IM_COL32(230, 90, 80, 90) : IM_COL32(235, 85, 75, 240), held ? 1.0f : 2.0f);
      }
      for (size_t ki = 0; ki < kfs.size(); ki++) {
        KeyframePose p; EvalKeyframesAt(ev, (double)kfs[ki].frame, p);
        keyY[ki] = toY(scalar(p));
      }
    }
    ImDrawList* ldl = curveOn ? fg : dl;   // diamonds go on top of the curve

    // 3) Diamonds.
    for (int ki = 0; ki < (int)kfs.size(); ++ki) {
      CameraKeyframe& ck = kfs[ki];
      bool dragging = (kfDragLane == laneId && kfDragIndex == ki);

      float t = rulerT(ck.frame);
      if (!dragging && (t < 0.0f || t > 1.0f)) continue;           // off the ruler
      float x = laneP.x + t * sliderW;
      float y = keyY[(size_t)ki];
      ImU32 col = dragging ? IM_COL32(255, 235, 150, 255)
                : selected ? IM_COL32(255, 205, 90, 240)
                           : IM_COL32(150, 170, 210, 220);
      // The diamond reads its own smoothness: a rounded key carries a filled
      // dot, a sharp key is the plain diamond, with a blend between — so a
      // whole lane's feel can be read at a glance.
      const float sm = std::clamp(ck.smooth, 0.0f, 1.0f);
      ldl->AddQuadFilled({x, y-6}, {x+6, y}, {x, y+6}, {x-6, y}, col);
      if (sm > 0.0f)
        ldl->AddCircleFilled({x, y}, 2.0f + 3.0f * sm, IM_COL32(20, 22, 30, (int)(200 * sm)));

      bool hovered = lanesHovered && std::abs(ImGui::GetMousePos().x - x) < 8 &&
                     std::abs(ImGui::GetMousePos().y - yMid) < 8;

      if (dragging) {
        char lbl[48];
        if (kfDragAxis == 2) {
          ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
          std::snprintf(lbl, sizeof(lbl), "smooth %.2f", ck.smooth);
        } else {
          ImGui::SetMouseCursor(kfDragAxis == 1 ? ImGuiMouseCursor_ResizeEW
                                                : ImGuiMouseCursor_ResizeAll);
          std::snprintf(lbl, sizeof(lbl), "frame %u", ck.frame);
        }
        // Readout rides just above the dragged diamond, on the foreground list.
        const ImVec2 ts = ImGui::CalcTextSize(lbl);
        const ImVec2 tp(x - ts.x * 0.5f, y - 10.0f - ts.y);
        fg->AddRectFilled(ImVec2(tp.x - 4, tp.y - 2), ImVec2(tp.x + ts.x + 4, tp.y + ts.y + 2),
                          IM_COL32(18, 20, 28, 220), 3.0f);
        fg->AddText(tp, IM_COL32(240, 240, 245, 255), lbl);

        if (!ImGui::IsMouseDown(0)) {
          if (!kfDragMoved) {
            // Never moved: a click → jump to this keyframe.
            paused = true;
            timelinePlayhead = ck.frame; continuousPlayhead = (double)ck.frame;
            GoToFrame(physicsObjects, clouds, ck.frame);
            onJump(ck);
            playheadMoved = true;                 // everything with keys is posed for it on the next frame
          } else if (kfDragAxis == 1) {
            // Retimed: keep the lane sorted so interpolation stays well-ordered.
            std::sort(kfs.begin(), kfs.end(),
                      [](const CameraKeyframe& a, const CameraKeyframe& b) {
                        return a.frame < b.frame;
                      });
          }
          kfDragLane = -2; kfDragIndex = -1; kfDragMoved = false; kfDragAxis = 0;
        }
      } else if (hovered && kfDragLane == -2) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        ImGui::BeginTooltip();
        ImGui::Text("%s @ frame %u  ·  smooth %.2f", name, ck.frame, ck.smooth);
        if (ck.tie) ImGui::Text("%s %s", ck.grounded ? "goes along and turns with" : "goes along with", ck.tieName.empty() ? "its cloud" : ck.tieName.c_str());
        ImGui::TextDisabled("drag sideways: retime   drag up/down: smooth   click: jump   right-click: delete");
        ImGui::EndTooltip();
        if (ImGui::IsMouseClicked(0)) {
          kfDragLane = laneId; kfDragIndex = ki; kfDragMoved = false; kfDragAxis = 0;
          kfDragStartX = ImGui::GetMousePos().x; kfDragStartY = ImGui::GetMousePos().y;
          kfDragStartSmooth = ck.smooth;
        }
        if (ImGui::IsMouseClicked(1)) delK = ki;
      }
    }
    return delK;
  };

  // ── Recording lane ──
  {
    const bool anyRec = recStartFrame >= 0 || recStopFrame >= 0;
    const int b = anyRec
      ? nameButtons({"Start##tlr", "Stop##tlr", "Clear##tlr"}, {"Recording starts at the playhead [1]", "Recording stops at the playhead [2]", "Remove both marks"})
      : nameButtons({"Start##tlr", "Stop##tlr"}, {"Recording starts at the playhead [1]", "Recording stops at the playhead [2]"});
    if (b == 0) recStartRequested = true;
    if (b == 1) recStopRequested  = true;
    if (b == 2) { recStartFrame = -1; recStopFrame = -1; }

    const ImVec2 rowP = ImGui::GetCursorScreenPos();
    ImVec2 recPos(sliderPos.x, rowP.y);
    float recBarH = ImGui::GetFrameHeight();
    ImGui::SetCursorScreenPos(recPos);
    ImGui::Dummy(ImVec2(sliderW, recBarH));
    // Not a keyframe lane: a thin track of its own at the top, the take
    // marked on it as a yellow bar, with a record dot beside the name.
    const float recMid = recPos.y + recBarH * 0.5f;
    const ImU32 recCol = IM_COL32(255, 205, 90, 255);
    dl->AddCircleFilled(ImVec2(rowP.x + 9.0f, recMid), 3.5f, recCol);
    dl->AddText(ImVec2(rowP.x + 18.0f, rowP.y + (recBarH - ImGui::GetFontSize()) * 0.5f), IM_COL32(215, 195, 140, 255), "Recording");
    dl->AddRectFilled(ImVec2(recPos.x, recMid - 3.0f), ImVec2(recPos.x + sliderW, recMid + 3.0f), IM_COL32(255, 255, 255, 14), 3.0f);

    // Shaded region between start and stop
    if (recStartFrame >= 0 && recStopFrame >= 0 && recStartFrame < recStopFrame) {
      float tS = std::clamp(rulerT(recStartFrame), 0.0f, 1.0f);
      float tE = std::clamp(rulerT(recStopFrame),  0.0f, 1.0f);
      dl->AddRectFilled(
        ImVec2(recPos.x + tS * sliderW, recMid - 3.0f),
        ImVec2(recPos.x + tE * sliderW, recMid + 3.0f),
        IM_COL32(255, 205, 90, 220), 3.0f);
    }

    float yMid = recPos.y + recBarH * 0.5f;

    // Start marker (green triangle)
    if (recStartFrame >= 0 && rulerT(recStartFrame) >= 0.0f && rulerT(recStartFrame) <= 1.0f) {
      float t = rulerT(recStartFrame);
      float xPos = recPos.x + t * sliderW;
      dl->AddTriangleFilled(
        ImVec2(xPos - 5, yMid - 5),
        ImVec2(xPos + 5, yMid - 5),
        ImVec2(xPos,     yMid + 5),
        IM_COL32(50, 220, 50, 220));
      if (lanesHovered && std::abs(ImGui::GetMousePos().x - xPos) < 8 &&
          std::abs(ImGui::GetMousePos().y - yMid) < 8) {
        ImGui::BeginTooltip();
        ImGui::Text("Rec Start @ frame %d", recStartFrame);
        ImGui::EndTooltip();
        if (ImGui::IsMouseClicked(0)) {
          paused = true;
          GoToFrame(physicsObjects, clouds, (unsigned int)recStartFrame);
        }
        if (ImGui::IsMouseClicked(1)) recStartFrame = -1;
      }
    }

    // Stop marker (red triangle)
    if (recStopFrame >= 0 && rulerT(recStopFrame) >= 0.0f && rulerT(recStopFrame) <= 1.0f) {
      float t = rulerT(recStopFrame);
      float xPos = recPos.x + t * sliderW;
      dl->AddTriangleFilled(
        ImVec2(xPos - 5, yMid - 5),
        ImVec2(xPos + 5, yMid - 5),
        ImVec2(xPos,     yMid + 5),
        IM_COL32(220, 50, 50, 220));
      if (lanesHovered && std::abs(ImGui::GetMousePos().x - xPos) < 8 &&
          std::abs(ImGui::GetMousePos().y - yMid) < 8) {
        ImGui::BeginTooltip();
        ImGui::Text("Rec Stop @ frame %d", recStopFrame);
        ImGui::EndTooltip();
        if (ImGui::IsMouseClicked(0)) {
          paused = true;
          GoToFrame(physicsObjects, clouds, (unsigned int)recStopFrame);
        }
        if (ImGui::IsMouseClicked(1)) recStopFrame = -1;
      }
    }
    ImGui::Dummy(ImVec2(0.0f, 2.0f));                   // set apart from the keyframe lanes
  }

  // Freecam lane (highlighted when no camera object is selected — that's who C targets)
  {
    const int b = nameButtons({"Capture##tlc", "Clear##tlc"}, {"Capture a camera keyframe here [C]", "Clear the camera keyframes [Shift+C]"});
    if (b == 0) captureRequested = true;
    if (b == 1) clearCaptureRequested = true;
    int d = drawKeyframeLane("Freecam", -1, cameraKeyframes, SelectedCameraIndex() < 0,
      [&](const CameraKeyframe& key) {
        KeyOrigin org;
        const CameraKeyframe ck = ResolveKeyframes({key}, physicsObjects, clouds, (double)key.frame, -1.0, org)[0];
        cameraTranslate[0] = (gCamAnchor[0] - org.at.x) - org.off.x + ck.pos[0];
        cameraTranslate[1] = (gCamAnchor[1] - org.at.y) - org.off.y + ck.pos[1];
        cameraTranslate[2] = (gCamAnchor[2] - org.at.z) - org.off.z + ck.pos[2];
        exploreLockHasLast = false;               // it is there already: the jump in time does not carry it as well
        rotation = ck.rotation; pitch = ck.pitch; roll = ck.roll; zoom = ck.zoom;
        if (ck.mValid) SetCameraMatrix(ck.m);   // exact aim, no Euler round-trip
        else           syncMatrixFromEuler();
        invalidateZoomAnchor();   // jumped the camera → next scroll re-anchors
        selectedIdx = -1;
      });
    if (d >= 0) cameraKeyframes.erase(cameraKeyframes.begin() + d);
  }

  // Spawned-camera lanes
  for (int cami = 0; cami < (int)sceneCameras.size(); ++cami) {
    SceneCamera& cam = sceneCameras[cami];
    int d = drawKeyframeLane(cam.name.c_str(), cami, cam.keyframes, SelectedCameraIndex() == cami,
      [&, cami](const CameraKeyframe& key) {
        SceneCamera& c = sceneCameras[cami];
        KeyOrigin org;
        const CameraKeyframe ck = ResolveKeyframes({key}, physicsObjects, clouds, (double)key.frame, 1.0, org)[0];
        c.position    = org.at + (org.off + dvec3(ck.pos[0], ck.pos[1], ck.pos[2]));
        c.rotationDeg = { ck.pitch, ck.rotation, ck.roll };
        c.fov         = ck.zoom;
        selectedIdx = CameraSentinel(cami);
      });
    if (d >= 0) cam.keyframes.erase(cam.keyframes.begin() + d);
  }

  // Non-simulated physics-object lanes (lane id 1000+i to avoid camera ids)
  for (int oi = 0; oi < (int)physicsObjects.size(); ++oi) {
    PhysicsObject& o = physicsObjects[oi];
    if (o.simulatePhysics) continue;
    // Generated things all have physics off until promoted, thousands of them:
    // one gets a lane while it is selected or once it has a keyframe.
    if (o.isUniverseSlot() && (o.inertSlot() || (o.keyframes.empty() && selectedIdx != oi))) continue;
    int d = drawKeyframeLane(o.name.c_str(), 1000 + oi, o.keyframes, selectedIdx == oi,
      [&, oi](const CameraKeyframe& ck) {
        PhysicsObject& po = physicsObjects[oi];
        po.data.position = dvec3(ck.pos[0], ck.pos[1], ck.pos[2]);
        po.rotationDeg   = { ck.pitch, ck.rotation, ck.roll };
        po.renderedObject.coordinates = po.data.position;
        selectedIdx = oi;
      });
    if (d >= 0) o.keyframes.erase(o.keyframes.begin() + d);
  }

  // Non-simulated cloud lanes (lane id 2000+i)
  for (int ci = 0; ci < (int)clouds.size(); ++ci) {
    if (!clouds[ci] || clouds[ci]->simulatePhysics) continue;
    if (clouds[ci]->uniRecord >= 0 && clouds[ci]->keyframes.empty() && selectedIdx != -(2 + ci)) continue;
    char clabel[32];
    std::snprintf(clabel, sizeof(clabel), "Cloud %d", ci);
    int d = drawKeyframeLane(clabel, 2000 + ci, clouds[ci]->keyframes, selectedIdx == -(2 + ci),
      [&, ci](const CameraKeyframe& ck) {
        CloudObject* c = clouds[ci].get();
        c->position    = dvec3{ ck.pos[0], ck.pos[1], ck.pos[2] };
        c->rotationDeg = { ck.pitch, ck.rotation, ck.roll };
        selectedIdx = -(2 + ci);
      });
    if (d >= 0) clouds[ci]->keyframes.erase(clouds[ci]->keyframes.begin() + d);
  }

  ImGui::PopStyleVar();
  // What the window needs to show every row: up to the rows, the rows, and the row under them.
  const float tlWantH = (ImGui::GetWindowPos().y - tlWindow->Pos.y) + ImGui::GetCursorPosY() + Em(4.0f)
                      + tlBottomRowH + ImGui::GetStyle().ItemSpacing.y + ImGui::GetStyle().WindowPadding.y;
  // The playhead: one line down through every lane, and its handle on the ruler.
  const float tlPlayT = rulerT((double)timelinePlayhead);
  const float tlPlayX = std::floor(sliderPos.x + tlPlayT * sliderW) + 0.5f;
  const float tlLanesBottom = ImGui::GetWindowPos().y + ImGui::GetWindowSize().y;
  if (tlPlayT >= 0.0f && tlPlayT <= 1.0f)
    dl->AddLine(ImVec2(tlPlayX, std::max(tlLanesTop, ImGui::GetWindowPos().y)), ImVec2(tlPlayX, tlLanesBottom), tlPlayCol, 1.5f);
  ImGui::EndChild();
  dl = ImGui::GetWindowDrawList();
  if (tlPlayT >= 0.0f && tlPlayT <= 1.0f) {
    dl->AddLine(ImVec2(tlPlayX, sliderPos.y + 4.0f), ImVec2(tlPlayX, tlLanesBottom), tlPlayCol, 1.5f);
    dl->AddRectFilled(ImVec2(tlPlayX - 5.0f, sliderPos.y), ImVec2(tlPlayX + 5.0f, sliderPos.y + 8.0f), tlPlayCol, 2.0f);
    dl->AddTriangleFilled(ImVec2(tlPlayX - 5.0f, sliderPos.y + 8.0f), ImVec2(tlPlayX + 5.0f, sliderPos.y + 8.0f),
                          ImVec2(tlPlayX, sliderPos.y + 13.0f), tlPlayCol);
  }

  // ── Bottom row, as in a video editor: a bar to move along the timeline under
  // the ruler, then  -  [====o====]  +  to zoom. Right / + zooms in (fewer
  // frames on the ruler); log scale, so each step is the same proportion. The
  // buttons repeat while held.
  {
    const ImGuiStyle& st = ImGui::GetStyle();
    const double lo = 10.0;
    const double hi = std::max((double)minDomain * 2.0, 2000000.0);
    const float h = ImGui::GetFrameHeight();
    const float barW = Em(120);
    const float total = h + st.ItemInnerSpacing.x + barW + st.ItemInnerSpacing.x + h;
    const float zoomX = ImGui::GetWindowContentRegionMax().x - total;
    const float rowY = ImGui::GetCursorPosY();

    // Along the timeline. Full width of the ruler where the zoom control leaves room.
    {
      const ImVec2 wp = ImGui::GetWindowPos();
      const float x0 = sliderPos.x;
      const float x1 = std::min(sliderPos.x + sliderW, wp.x + zoomX - st.ItemSpacing.x);
      const float sh = st.ScrollbarSize;
      const float y0 = wp.y + rowY + (h - sh) * 0.5f;
      ImS64 sv = (ImS64)timelineStart;
      if (x1 > x0 + 20.0f &&
          ImGui::ScrollbarEx(ImRect(x0, y0, x1, y0 + sh), ImGui::GetID("##tlalong"), ImGuiAxis_X, &sv,
                             (ImS64)timelineFrames, (ImS64)domain, ImDrawFlags_RoundCornersAll)) {
        timelineStart = (unsigned int)std::clamp<ImS64>(sv, 0, (ImS64)(domain - std::min(domain, timelineFrames)));
      }
    }

    ImGui::SetCursorPos(ImVec2(zoomX, rowY));
    auto setFrames = [&](double f) {
      const unsigned int was = timelineFrames;
      const unsigned int now = (unsigned int)std::lround(std::clamp(f, lo, hi));
      // Zoom about the playhead when it is on the ruler, else about the middle.
      const bool onRuler = timelinePlayhead >= timelineStart && timelinePlayhead < timelineStart + was;
      const double anchor = onRuler ? (double)timelinePlayhead : (double)timelineStart + 0.5 * (double)was;
      const double frac = (anchor - (double)timelineStart) / (double)was;
      timelineFrames = now;
      timelineFit = now >= minDomain;
      timelineStart = timelineFit ? 0u
                    : (unsigned int)std::clamp(anchor - frac * (double)now, 0.0, (double)(minDomain - now));
    };
    ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
    if (ImGui::Button("-##tlzoomout", ImVec2(h, h))) setFrames(timelineFrames * 1.25);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zoom out");
    ImGui::SameLine(0.0f, st.ItemInnerSpacing.x);
    float t = (float)(std::log(hi / std::max((double)timelineFrames, lo)) / std::log(hi / lo));
    ImGui::SetNextItemWidth(barW);
    if (ui::SliderFill("##tlzoom", &t, 0.0f, 1.0f, ""))
      setFrames(hi * std::pow(lo / hi, (double)t));
    ImGui::SameLine(0.0f, st.ItemInnerSpacing.x);
    if (ImGui::Button("+##tlzoomin", ImVec2(h, h))) setFrames(timelineFrames * 0.8);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zoom in");
    ImGui::PopItemFlag();
  }

  ImGui::End();
  floatPanels[kPanBottom].wantH = std::ceil(tlWantH);
}

// ─────────────────────────────────────────────────────────────────────────────
// The editor's floating panels. Nothing is docked to the window's edges: the
// scene fills it, and each panel lies over it, as tall as what is in it, never
// taller than the place it has. Where you drag or size one is kept (measured
// from the nearest corner, settings.json) until Reset Layout.
// ─────────────────────────────────────────────────────────────────────────────

static const ImVec2 kOffScreen(-20000.0f, -20000.0f);          // a minimised panel goes on working, out of sight

// The circle of the minimise button; a plus in it on a minimised panel.
static void FoldGlyph(ImDrawList* dl, ImVec2 c, float r, bool hovered, bool plus) {
  c = ImVec2(std::floor(c.x) + 0.5f, std::floor(c.y) + 0.5f);
  dl->AddCircleFilled(c, r, ImGui::GetColorU32(ImGuiCol_Text, hovered ? 0.26f : 0.12f));
  const ImU32 col = ImGui::GetColorU32(ImGuiCol_Text, hovered ? 1.0f : 0.75f);
  const float a = std::floor(r * 0.5f);
  dl->AddRectFilled(ImVec2(c.x - a - 0.5f, c.y - 0.5f), ImVec2(c.x + a + 0.5f, c.y + 0.5f), col);
  if (plus) dl->AddRectFilled(ImVec2(c.x - 0.5f, c.y - a - 0.5f), ImVec2(c.x + 0.5f, c.y + a + 0.5f), col);
}

// The harness keeps the docked layout its captures were tuned in.
bool Renderer::PanelsFloat() const { return ImGui::GetIO().IniFilename != nullptr; }

bool Renderer::BeginPanel(int id, const char* name, int flags) {
  if (PanelsFloat()) {
    if (id != kPanControls && id != kPanViewport) PanelTabClass();
    else {
      const FloatPanel& f = floatPanels[id];
      const ImVec2 o = SlideOffset(f);
      const ImGuiWindow* w = ImGui::FindWindowByName(name);
      if (!w || std::fabs(w->Pos.x - f.x - o.x) > 0.5f || std::fabs(w->Pos.y - f.y - o.y) > 0.5f) ImGui::SetNextWindowPos(ImVec2(f.x + o.x, f.y + o.y));
      if (!w || std::fabs(w->SizeFull.x - f.sw) > 0.5f || std::fabs(w->SizeFull.y - f.sh) > 0.5f) ImGui::SetNextWindowSize(ImVec2(f.sw, f.sh));
      flags |= ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings;
    }
  }
  return id != kPanControls && id != kPanViewport ? TabBegin(name, nullptr, flags) : ImGui::Begin(name, nullptr, flags);
}

// Before the Begin of a window that is a tab: it always has a tab, alone in its
// panel too, so it can be pulled out of any panel and dropped into any other.
// Nothing else (a pop-up) can be dropped among them.
void Renderer::PanelTabClass() const {
  if (!PanelsFloat()) return;
  ImGuiWindowClass c;
  c.ClassId = 0x5ACE;
  c.DockingAlwaysTabBar = true;
  c.DockingAllowUnclassed = false;
  ImGui::SetNextWindowClass(&c);
}

bool Renderer::PanelOfTabFolded(const char* tab) const {
  if (!PanelsFloat()) return false;
  for (int t = 0; t < kTabCount; ++t) if (!std::strcmp(kTabs[t].name, tab)) return floatPanels[tabPanel[t]].fold > 0.0f;
  return false;
}

// Coming in and going out, a panel slides over the border it is nearest to.
ImVec2 Renderer::SlideOffset(const FloatPanel& f) const {
  const float k = 1.0f - floatFade, a = k * k * Em(46.0f);
  if (a <= 0.0f) return ImVec2(0.0f, 0.0f);
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float l = f.x - vp->WorkPos.x, t = f.y - vp->WorkPos.y, r = vp->WorkSize.x - l - f.sw, b = vp->WorkSize.y - t - f.sh;
  const float m = std::min(std::min(l, r), std::min(t, b)) + 1.0f;
  // At two borders, the one along its long side.
  if (f.sw >= f.sh ? (t <= m || b <= m) : !(l <= m || r <= m)) return ImVec2(0.0f, std::floor(t <= b ? -a : a));
  return ImVec2(std::floor(l <= r ? -a : a), 0.0f);
}

// The strip of a panel's tabs, drawn over ImGui's own (which go on taking the
// mouse): it runs from border to border, and the open tab has the colour of the
// panel and flows into it. One tab alone stands in the same strip.
static void DrawTabStrip(const ImGuiDockNode* n) {
  const ImGuiTabBar* tb = n->TabBar;
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  if (gTabPad.y <= 0.0f || !tb || tb->ScrollButtonEnabled || w->SkipItems) return;
  ImDrawList* dl = w->DrawList;
  const ImGuiStyle& st = ImGui::GetStyle();
  const float L = n->Pos.x + 1.0f, R = n->Pos.x + n->Size.x - 1.0f, T = n->Pos.y + 1.0f, B = n->Pos.y + TabStripH();
  const float rim = std::max(st.WindowRounding - 1.0f, 0.0f), r = Em(9.0f), half = st.ItemInnerSpacing.x * 0.5f;
  const float px = std::floor(ImGui::GetFontSize() * 15.0f / 14.0f);
  const bool  front = ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  dl->PushClipRect(n->Pos, ImVec2(n->Pos.x + n->Size.x, B + 1.0f), false);
  dl->AddRectFilled(ImVec2(L, T), ImVec2(R, B), ImGui::GetColorU32(ImGuiCol_FrameBg), rim, ImDrawFlags_RoundCornersTop);
  bool wasOpen = true;
  for (int i = 0; i < tb->Tabs.Size; ++i) {
    const ImGuiTabItem& t = tb->Tabs[i];
    if (!t.Window || t.Width <= 1.0f) continue;
    const bool first = i == 0, open = t.ID == tb->VisibleTabId;
    const float at = tb->BarRect.Min.x + t.Offset - tb->ScrollingAnim;
    const float x0 = first ? L : std::floor(at - half), x1 = std::floor(at + t.Width + half);
    const bool  hov = front && mouse.x >= x0 && mouse.x < x1 && mouse.y >= T && mouse.y < B;
    if (open) {
      const float a = first ? rim : r;
      if (first) dl->PathLineTo(ImVec2(x0, B));
      else       dl->PathArcTo(ImVec2(x0 - r, B - r), r, IM_PI * 0.5f, 0.0f);
      dl->PathArcTo(ImVec2(x0 + a, T + a), a, IM_PI, IM_PI * 1.5f);
      dl->PathArcTo(ImVec2(x1 - r, T + r), r, IM_PI * 1.5f, IM_PI * 2.0f);
      dl->PathArcTo(ImVec2(x1 + r, B - r), r, IM_PI, IM_PI * 0.5f);
      dl->PathFillConcave(ImGui::GetColorU32(ImGuiCol_WindowBg));
    } else {
      if (hov) dl->AddRectFilled(ImVec2(x0 + Em(4.0f), T + Em(4.0f)), ImVec2(x1 - Em(4.0f), B - Em(4.0f)), ImGui::GetColorU32(ImGuiCol_Text, 0.07f), Em(7.0f));
      if (!wasOpen) dl->AddRectFilled(ImVec2(x0, T + Em(10.0f)), ImVec2(x0 + 1.0f, B - Em(10.0f)), ImGui::GetColorU32(ImGuiCol_Text, 0.12f));
    }
    wasOpen = open;
    const char* name = t.Window->Name;
    const char* end = ImGui::FindRenderedTextEnd(name);
    const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(px, FLT_MAX, 0.0f, name, end);
    const ImVec4 clip(x0 + 2.0f, T, x1 - 2.0f, B);
    dl->AddText(ImGui::GetFont(), px, ImVec2(std::floor((x0 + x1 - ts.x) * 0.5f), std::floor((T + B - ts.y) * 0.5f)),
                ImGui::GetColorU32(open || hov ? ImGuiCol_Text : ImGuiCol_TextDisabled), name, end, 0.0f, &clip);
  }
  dl->PopClipRect();
}

// A minus in a little circle, at the right end of the current window's title.
void Renderer::MinimiseButton(int id) {
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  if (w->SkipItems || floatPanels[id].fold > 0.0f) return;
  const float h = TabStripH(), r = Em(7.0f);
  const ImVec2 c(w->Pos.x + w->Size.x - Em(10.0f) - r, w->Pos.y + h * 0.5f);
  const ImRect bb(c.x - r - Em(2.0f), w->Pos.y + 1.0f, c.x + r + Em(2.0f), w->Pos.y + h);
  const ImGuiLastItemData last = ImGui::GetCurrentContext()->LastItemData;
  ImGui::PushClipRect(w->Pos, ImVec2(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y), false);
  const ImGuiID bid = w->GetID("##minimise");
  bool hov = false, down = false;
  const bool hit = ImGui::ItemAdd(bb, bid) && ImGui::ButtonBehavior(bb, bid, &hov, &down);
  FoldGlyph(w->DrawList, c, r, hov, false);
  ImGui::PopClipRect();
  ImGui::GetCurrentContext()->LastItemData = last;
  if (hov) ImGui::SetTooltip("Minimise");
  if (hit) MinimisePanel(id);
}

// To the border it is nearest to, or into the corner when it is at two.
void Renderer::MinimisePanel(int id) {
  FloatPanel& f = floatPanels[id];
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const ImVec2 size = FoldTagSize(id);
  SnapTag(f, f.x - vp->WorkPos.x, f.y - vp->WorkPos.y, f.sw, f.sh, size.x, size.y);
  f.min = true;
  ImGui::DockBuilderSetNodePos(f.node, kOffScreen);
  SaveAppSettings();
}

// From the box (x, y, w, h), inside the window: where its name tag goes.
void Renderer::SnapTag(FloatPanel& f, float x, float y, float w, float h, float tw, float th) {
  const ImVec2 D = ImGui::GetMainViewport()->WorkSize;
  const float gap = Em(8.0f);
  const float l = x, t = y, r = D.x - x - w, b = D.y - y - h;
  const float near = std::min(std::min(l, r), std::min(t, b)) + gap * 0.5f;
  f.tagRight  = r < l;
  f.tagBottom = b < t && b <= near;                          // beside a side border it stays level with the title
  f.tagX = f.tagRight ? r : l;
  f.tagY = f.tagBottom ? b : t;
  if (std::min(l, r) <= near) f.tagX = gap;
  if (std::min(t, b) <= near) f.tagY = gap;
  f.tagX = std::clamp(f.tagX, gap, std::max(gap, D.x - gap - tw));
  f.tagY = std::clamp(f.tagY, gap, std::max(gap, D.y - gap - th));
}

const char* Renderer::PanelTitle(int id) const {
  return floatPanels[id].tab ? floatPanels[id].tab : "";
}

ImVec2 Renderer::FoldTagSize(int id) const {
  return ImVec2(std::ceil(Em(13.0f) + ImGui::CalcTextSize(PanelTitle(id)).x + Em(10.0f) + Em(14.0f) + Em(8.0f)), std::ceil(Em(28.0f)));
}

// The minimised panels, and those on their way there or back: a box with the
// panel's name in it that shrinks to a tag at the border, or grows from it.
// A click on the tag opens the panel; dragged, the tag goes to another border.
void Renderer::DrawFoldedPanels() {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const ImGuiStyle& st = ImGui::GetStyle();
  const float dt = std::min(ImGui::GetIO().DeltaTime, 0.05f);
  ImRect taken[kPanMax];
  int    nTaken = 0;
  for (int i = 0; i < kPanMax; ++i) {
    FloatPanel& f = floatPanels[i];
    if (!f.live) continue;
    f.fold = std::clamp(f.fold + (f.min ? dt : -dt) / 0.17f, 0.0f, 1.0f);
    if (f.fold > 0.0f) f.foldHold = 3;                       // the panel takes a frame or two to be back under it
    else if (f.foldHold-- <= 0) { f.foldHold = 0; continue; }
    const ImVec2 size = FoldTagSize(i);
    ImVec2 tag(vp->WorkPos.x + (f.tagRight  ? vp->WorkSize.x - f.tagX - size.x : f.tagX),
               vp->WorkPos.y + (f.tagBottom ? vp->WorkSize.y - f.tagY - size.y : f.tagY));
    // Two at one place: the later one goes further in along the border.
    const float gap = Em(8.0f);
    const bool flat = f.tagY <= gap + 1.0f;                  // on the top or the bottom border
    for (int n = 0; n < nTaken * nTaken; ++n) {
      const ImRect& o = taken[n % nTaken];
      if (!o.Overlaps(ImRect(tag, ImVec2(tag.x + size.x, tag.y + size.y)))) continue;
      if (flat) tag.x = f.tagRight  ? o.Min.x - gap - size.x : o.Max.x + gap;
      else      tag.y = f.tagBottom ? o.Min.y - gap - size.y : o.Max.y + gap;
    }
    if (f.min) taken[nTaken++] = ImRect(tag, ImVec2(tag.x + size.x, tag.y + size.y));
    if (f.tagDrag) { tag.x += f.tagDX; tag.y += f.tagDY; }

    const float k = f.fold * f.fold * (3.0f - 2.0f * f.fold);
    auto mix = [&](float a, float b) { return std::floor(a + (b - a) * k + 0.5f); };
    const ImVec2 p(mix(f.x, tag.x), mix(f.y, tag.y)), q(mix(f.sw, size.x), mix(f.sh, size.y));
    ImGui::SetNextWindowPos(p);
    ImGui::SetNextWindowSize(q);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, st.WindowRounding > 0.0f ? std::min(std::max(st.WindowRounding, size.y * 0.5f * k), q.y * 0.5f) : 0.0f);
    char id[24]; std::snprintf(id, sizeof(id), "##folded%d", i);
    ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                              ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::PopStyleVar(3);
    const bool pressed = ImGui::InvisibleButton("##tag", q);
    const bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cy = p.y + size.y * 0.5f, r = Em(7.0f);
    dl->AddText(ImVec2(p.x + Em(13.0f), std::floor(cy - ImGui::GetFontSize() * 0.5f)), ImGui::GetColorU32(ImGuiCol_Text), PanelTitle(i));
    FoldGlyph(dl, ImVec2(p.x + q.x - Em(8.0f) - r, cy), r, hov, true);
    ImGui::End();

    if (f.min && act && ImGui::IsMouseDragging(0)) f.tagDrag = true;
    if (f.tagDrag) {
      const ImVec2 d = ImGui::GetMouseDragDelta(0);
      if (act) { f.tagDX = d.x; f.tagDY = d.y; }
      else {
        f.tagDrag = false; f.tagDX = f.tagDY = 0.0f;
        SnapTag(f, p.x - vp->WorkPos.x, p.y - vp->WorkPos.y, size.x, size.y, size.x, size.y);
        SaveAppSettings();
      }
    } else if (pressed && f.min) {
      f.min = false;
      SaveAppSettings();
    }
  }
}

// While something is selected: hides its outline, name and gizmo, or brings them
// back. In the top left corner, beside whatever panel stands there.
void Renderer::DrawHideButton() {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float gap = Em(8.0f);
  const char* text = highlightMode == 2 ? "Show" : "Hide All";
  const ImVec2 size(std::ceil(ImGui::CalcTextSize("Hide All").x + Em(24.0f)), std::ceil(Em(28.0f)));
  ImVec2 p(vp->WorkPos.x + gap, vp->WorkPos.y + gap);
  auto hits = [&](const FloatPanel& f) {
    return f.live && f.fold <= 0.0f && f.x < p.x + size.x + gap && f.x + f.sw + gap > p.x && f.y < p.y + size.y + gap && f.y + f.sh + gap > p.y;
  };
  for (int i = 0; i < kPanMax; ++i)                          // a name tag in that corner
    if (const FloatPanel& f = floatPanels[i]; f.live && f.fold > 0.0f && !f.tagRight && !f.tagBottom && f.tagX <= gap + 1.0f && f.tagY < gap + size.y)
      p.x = std::max(p.x, vp->WorkPos.x + f.tagX + FoldTagSize(i).x + gap);
  for (int n = 0; n < 4; ++n)
    for (int i = 0; i < kPanMax; ++i) {
      const FloatPanel& f = floatPanels[i];
      if (i == kPanViewport || !hits(f)) continue;
      if (i == kPanControls) p.y = f.y + f.sh + gap; else p.x = f.x + f.sw + gap;
    }
  ImGui::SetNextWindowPos(p);
  ImGui::SetNextWindowSize(size);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ImGui::GetStyle().WindowRounding > 0.0f ? size.y * 0.5f : 0.0f);
  ImGui::Begin("##hidebutton", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
  ImGui::PopStyleVar(3);
  if (ImGui::InvisibleButton("##hide", size)) highlightMode = highlightMode == 2 ? 0 : 2;
  const bool hov = ImGui::IsItemHovered();
  const ImVec2 ts = ImGui::CalcTextSize(text);
  ImGui::GetWindowDrawList()->AddText(ImVec2(std::floor(p.x + (size.x - ts.x) * 0.5f), std::floor(p.y + (size.y - ts.y) * 0.5f)),
                                      ImGui::GetColorU32(ImGuiCol_Text, hov ? 1.0f : 0.75f), text);
  if (hov) ImGui::SetTooltip(highlightMode == 2 ? "Show the outline, name and gizmo again" : "Hide the outline, name and gizmo. It stays selected.");
  ImGui::End();
}

// The height the current window's content needs. With a parent given, the
// current window is a list that takes the rest of that panel.
void Renderer::NotePanelHeight(int id, ImGuiWindow* parent) {
  const ImGuiWindow* w = ImGui::GetCurrentWindow();
  const ImGuiStyle& st = ImGui::GetStyle();
  if (w->SkipItems) return;                                  // behind another tab
  const float content = w->DC.CursorMaxPos.y - w->DC.CursorStartPos.y;
  floatPanels[id].wantH = std::ceil(1.0f + content + st.WindowPadding.y +
                                    (parent ? w->Pos.y - parent->Pos.y : w->TitleBarHeight + st.WindowPadding.y));
  if (!parent) floatPanels[id].wantW = std::ceil(1.0f + w->DC.CursorMaxPos.x - w->DC.CursorStartPos.x + 2.0f * st.WindowPadding.x);
}

void Renderer::EndPanel(int id) { PropEnd(); NotePanelHeight(id, nullptr); ImGui::End(); }

// The grid. Places are kept as shares of the window, counted so that two panels
// side by side share ONE number whatever the window's size, with the gap between
// them: left = gap + u0 * (D - gap), right = u1 * (D - gap).
void Renderer::KeepPanelShares(FloatPanel& f, int axis) {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float gap = Em(8.0f);
  const float W = std::max((axis ? vp->WorkSize.y : vp->WorkSize.x) - gap, 1.0f);
  const float n = axis ? f.sh : f.sw;
  const float a = std::clamp(axis ? f.y - vp->WorkPos.y : f.x - vp->WorkPos.x, 0.0f, std::max(W + gap - n, 0.0f));
  f.u[axis * 2] = (a - gap) / W;
  f.u[axis * 2 + 1] = (a + n) / W;
  (axis ? f.cy : f.cx) = true;
}

// How far panel i is from lining up with a border or another panel, per axis;
// 0 when nothing is near.
ImVec2 Renderer::SnapPanel(int i) const {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const FloatPanel& f = floatPanels[i];
  const float gap = Em(8.0f), reach = Em(14.0f);
  float best[2] = { reach, reach }, d[2] = { 0.0f, 0.0f };
  auto offer = [&](int axis, float from, float to) {
    const float v = to - from;
    if (std::fabs(v) < best[axis]) { best[axis] = std::fabs(v); d[axis] = v; }
  };
  const float x0 = f.x, x1 = f.x + f.sw, y0 = f.y, y1 = f.y + f.sh;
  offer(0, x0, vp->WorkPos.x + gap);  offer(0, x1, vp->WorkPos.x + vp->WorkSize.x - gap);
  offer(0, (x0 + x1) * 0.5f, vp->WorkPos.x + vp->WorkSize.x * 0.5f);
  offer(1, y0, vp->WorkPos.y + gap);  offer(1, y1, vp->WorkPos.y + vp->WorkSize.y - gap);
  for (int j = 0; j < kPanMax; ++j) {
    const FloatPanel& o = floatPanels[j];
    if (j == i || !o.live || o.fold > 0.0f) continue;
    const float a0 = o.x, a1 = o.x + o.sw, b0 = o.y, b1 = o.y + o.sh;
    offer(0, x0, a0); offer(0, x1, a1); offer(0, x0, a1 + gap); offer(0, x1, a0 - gap);
    offer(1, y0, b0); offer(1, y1, b1); offer(1, y0, b1 + gap); offer(1, y1, b0 - gap);
  }
  return ImVec2(d[0], d[1]);
}

// A grid line moved by resizing panel i: what else ends or begins on it goes along.
void Renderer::MovePanelLine(int i, int axis, bool startEdge, float from, float by) {
  const float gap = Em(8.0f), tol = 2.5f, least = Em(90.0f);
  for (int j = 0; j < kPanMax; ++j) {
    FloatPanel& o = floatPanels[j];
    if (j == i || j == kPanControls || j == kPanViewport || !o.live || o.fold > 0.0f) continue;
    float& a = axis ? o.y : o.x;
    float& n = axis ? o.sh : o.sw;
    const bool start = std::fabs(a - (startEdge ? from : from + gap)) < tol;
    const bool end   = std::fabs(a + n - (startEdge ? from - gap : from)) < tol;
    if (start == end || n + (start ? -by : by) < least) continue;
    if (start) { a += by; n -= by; } else n += by;
    KeepPanelShares(o, axis);
  }
}

// Opens and shuts the Scene list. Returns the panel it has to itself, or -1
// when it shares one: a panel keeps its size whichever tab is open.
int Renderer::StepSceneOpen(bool settling) {
  const ImGuiContext& g = *ImGui::GetCurrentContext();
  const int pan = tabPanel[0];
  if (std::count(std::begin(tabPanel), std::end(tabPanel), pan) > 1) { sceneOpenT = 1.0f; return -1; }
  const ImGuiDockNode* n = ImGui::DockBuilderGetNode(floatPanels[pan].node);
  const ImGuiWindow* host = n ? n->HostWindow : nullptr;
  auto mine = [&](const ImGuiWindow* w) { return w && host && w->RootWindowDockTree == host; };
  bool want = mine(g.HoveredWindow) || sceneSearchActive || sceneSearchFocus || sceneQuery[0] != '\0';
  // What belongs to an open list: its menus, a row being dragged.
  if (!want && sceneOpenT > 0.0f && g.HoveredWindow)
    want = !std::strcmp(g.HoveredWindow->Name, "##hoverQuickMenu") || !std::strcmp(g.HoveredWindow->Name, "##ghostQuickMenu");
  if (!want && sceneOpenT > 0.0f) want = scenePopup || (g.ActiveId && mine(g.ActiveIdWindow)) || g.DragDropActive;
  // Esc shuts it under the mouse too: until the mouse has left, or the search is used again.
  if ((sceneOpenT <= 0.0f && !mine(g.HoveredWindow)) || sceneSearchActive || sceneSearchFocus) sceneShutNow = false;
  // Something selected keeps it open, at that thing; Esc lets go of that too.
  {
    static int lastSel = -1; static bool letGo = false;
    const int sel = selectedIdx != -1 ? selectedIdx : ghostSelActive ? -2000000 - (ghostSel.key ^ (ghostSel.gal << 12)) : universeSelected ? -1999999 : -1;
    if (sel != lastSel) { lastSel = sel; letGo = false; }
    if (sceneShutNow) letGo = true;
    want = want || (sel != -1 && !letGo);
  }
  if (sceneShutNow) { want = false; sceneOpenSeen = -1.0; }
  if (want) sceneOpenSeen = ImGui::GetTime();
  const bool open = !settling && sceneOpenSeen >= 0.0 && ImGui::GetTime() - sceneOpenSeen < 0.3;
  const float dt = std::min(g.IO.DeltaTime, 0.034f) / 0.16f;
  sceneOpenT = settling ? 0.0f : std::clamp(sceneOpenT + (open ? dt : -dt), 0.0f, 1.0f);
  // What was picked in the scene is kept in the middle until the list has its size.
  if (open && SceneScrollWanted() && (sceneOpenT < 1.0f || std::fabs(sceneFitH - sceneFitTo) > 1.5f))
    gSceneScrollFrame = ImGui::GetFrameCount();
  return pan;
}

void Renderer::LayoutFloatingPanels(unsigned int oldDockspace) {
  ImGuiContext& g = *ImGui::GetCurrentContext();
  ImGuiIO& io = ImGui::GetIO();
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const ImVec2 O = vp->WorkPos, D = vp->WorkSize;
  const float gap = Em(8.0f);

  io.ConfigWindowsMoveFromTitleBarOnly = true;
  io.ConfigDockingNoSplit = true;                            // dropped on a panel, a tab joins it; it never splits it

  // Coming into the editor, the panels are laid out for a few frames out of
  // sight, until each knows the height it needs, and then slide in.
  const int frame = ImGui::GetFrameCount();
  const bool build = !dockLayoutInitialized;
  if (frame != floatFrame + 1) { floatFade = 0.0f; panelSettle = 5; panelTabsRestore = true; }
  else if (build) panelSettle = 5;
  floatFrame = frame;
  const bool settling = panelSettle > 0;
  if (settling) { --panelSettle; if (build) floatFade = 0.0f; }
  else floatFade = std::min(1.0f, floatFade + std::min(io.DeltaTime, 0.034f) / 0.24f);
  ImGui::GetStyle().Alpha = settling ? 0.004f : std::max(0.004f, floatFade * (2.0f - floatFade));
  panelsOut = 1.0f;

  if (build) {
    dockLayoutInitialized = true;
    panelTabsRestore = true;
    ImGui::DockBuilderRemoveNode(oldDockspace);              // what a saved layout may still hold
    ImGui::DockBuilderDockWindow("Controls", 0);
    ImGui::DockBuilderDockWindow("Viewport", 0);
    for (int i = 0; i < kPanMax; ++i) {
      char id[24]; std::snprintf(id, sizeof(id), "##Panel%d", i);
      floatPanels[i].node = ImHashStr(id);
      if (i == kPanControls || i == kPanViewport) continue;
      ImGui::DockBuilderRemoveNode(floatPanels[i].node);
      if (std::find(std::begin(tabPanel), std::end(tabPanel), i) != std::end(tabPanel)) ImGui::DockBuilderAddNode(floatPanels[i].node, ImGuiDockNodeFlags_None);
    }
    for (int t = 0; t < kTabCount; ++t) ImGui::DockBuilderDockWindow(kTabs[t].name, floatPanels[tabPanel[t]].node);
  }

  // Which tab is in which panel now. A tab pulled out has a node of its own,
  // which is a new panel.
  bool hasTab[kPanMax] = {};
  for (FloatPanel& f : floatPanels) f.live = false;
  floatPanels[kPanControls].live = true;
  floatPanels[kPanViewport].live = editorViewport;
  for (int t = 0; t < kTabCount; ++t) {
    const ImGuiWindow* w = ImGui::FindWindowByName(kTabs[t].name);
    if (!build && w && w->DockId) {
      int at = -1, spare = -1;
      for (int i = 0; i < kPanMax; ++i) {
        if (i == kPanControls || i == kPanViewport) continue;
        if (floatPanels[i].node == w->DockId) { at = i; break; }
        if (i >= kPanCount && spare < 0 && !hasTab[i] && std::find(std::begin(tabPanel), std::end(tabPanel), i) == std::end(tabPanel)) spare = i;
      }
      if (at < 0 && spare >= 0 && w->DockNode) {
        at = spare;
        FloatPanel& f = floatPanels[at];
        f = FloatPanel{};
        f.node = w->DockId;
        f.x = w->DockNode->Pos.x;  f.y = w->DockNode->Pos.y;
        f.sw = w->DockNode->Size.x; f.sh = w->DockNode->Size.y;
        KeepPanelShares(f, 0); KeepPanelShares(f, 1);
        f.drag = ImGui::IsMouseDown(0);
      }
      if (at >= 0 && at != tabPanel[t]) { tabPanel[t] = at; panelsDirty = true; }
    }
    FloatPanel& f = floatPanels[tabPanel[t]];
    hasTab[tabPanel[t]] = true;
    if (settling ? std::strcmp(kTabs[t].name, "History") != 0 : (w && w->WasActive)) f.live = true;
    if (!f.tab) f.tab = kTabs[t].name;
    if (!panelTabsRestore && !settling && floatFade > 0.5f && w && w->WasActive && w->DockIsActive && w->DockTabIsVisible && f.tab != kTabs[t].name) {
      f.tab = kTabs[t].name;
      panelsDirty = true;
    }
  }
  for (int i = kPanScene; i < kPanMax; ++i)                  // all its tabs went elsewhere
    if (!hasTab[i] && i != kPanViewport) {
      const FloatPanel was = floatPanels[i];
      floatPanels[i] = FloatPanel{};
      floatPanels[i].wantH = was.wantH; floatPanels[i].node = i < kPanCount ? was.node : 0;
    }

  // What the mouse did to each since the last frame.
  bool held[kPanMax] = {};
  for (int i = 0; i < kPanMax; ++i) {
    FloatPanel& f = floatPanels[i];
    if (!f.live) continue;
    const bool own = i == kPanControls || i == kPanViewport; // a plain window, not tabs
    ImGuiDockNode* n = own ? nullptr : ImGui::DockBuilderGetNode(f.node);
    if (n) n->SetLocalFlags(n->LocalFlags | ImGuiDockNodeFlags_NoWindowMenuButton | ImGuiDockNodeFlags_NoCloseButton);
    const ImGuiWindow* w = own ? ImGui::FindWindowByName(i == kPanControls ? "Controls" : "Viewport") : n ? n->HostWindow : nullptr;
    if (settling || floatFade < 1.0f || f.fold > 0.0f) { f.drag = false; continue; }
    const bool there = w && w->WasActive && f.sw > 0.0f;
    const bool moving = there && g.MovingWindow && g.MovingWindow->RootWindowDockTree == w;
    if (moving && (std::fabs(w->Pos.x - f.x) > 0.5f || std::fabs(w->Pos.y - f.y) > 0.5f)) f.drag = true;
    if (f.drag) {
      if (ImGui::IsMouseDown(0)) {
        held[i] = true;
        if (there) { f.x = w->Pos.x; f.y = w->Pos.y; f.sw = w->SizeFull.x; f.sh = w->SizeFull.y; }
        const ImVec2 d = SnapPanel(i);
        if (d.x != 0.0f || d.y != 0.0f)                      // where it will go when let go
          ImGui::GetForegroundDrawList()->AddRect(ImVec2(f.x + d.x, f.y + d.y), ImVec2(f.x + d.x + f.sw, f.y + d.y + f.sh),
                                                  ImGui::GetColorU32(ImGuiCol_SliderGrab, 0.7f), ImGui::GetStyle().WindowRounding, 0, Em(1.5f));
        continue;
      }
      f.drag = false;
      const ImVec2 d = SnapPanel(i);
      f.x += d.x; f.y += d.y;
      if (i == tabPanel[0]) f.sh = std::max(f.sh, std::floor(f.cy ? (f.u[3] - f.u[2]) * (D.y - gap) - gap : D.y * 0.4f));
      KeepPanelShares(f, 0); KeepPanelShares(f, 1);
      panelsDirty = true;
      continue;
    }
    if (!there || moving || !g.ActiveId || g.ActiveIdWindow != w) continue;
    const float dl = w->Pos.x - f.x, dt = w->Pos.y - f.y;
    const float dr = w->Pos.x + w->SizeFull.x - f.x - f.sw, db = w->Pos.y + w->SizeFull.y - f.y - f.sh;
    const bool wide = std::fabs(w->SizeFull.x - f.sw) > 0.5f, tall = std::fabs(w->SizeFull.y - f.sh) > 0.5f;
    if (!wide && !tall) continue;
    held[i] = true;
    if (wide && std::fabs(dl) > 0.5f) MovePanelLine(i, 0, true,  f.x, dl);
    if (wide && std::fabs(dr) > 0.5f) MovePanelLine(i, 0, false, f.x + f.sw, dr);
    if (tall && std::fabs(dt) > 0.5f) MovePanelLine(i, 1, true,  f.y, dt);
    if (tall && std::fabs(db) > 0.5f) MovePanelLine(i, 1, false, f.y + f.sh, db);
    f.x = w->Pos.x; f.y = w->Pos.y; f.sw = w->SizeFull.x; f.sh = w->SizeFull.y;
    if (wide) KeepPanelShares(f, 0);
    if (tall) KeepPanelShares(f, 1);
    panelsDirty = true;
  }
  if (panelsDirty && !ImGui::IsMouseDown(0)) { panelsDirty = false; SaveAppSettings(); }

  // Alone in its panel, the Scene list is only its search box until the mouse is
  // over it or something is being searched for (StepSceneOpen).
  const int scenePan = StepSceneOpen(settling);

  // Their places when left alone: a column down each side, the timeline
  // between them. In a narrow window the timeline gets the whole width and the
  // columns end above it. A panel is the same size whichever tab is open.
  auto place = [&](int i, float x0, float y0, float x1, float y1) {
    FloatPanel& f = floatPanels[i];
    if (held[i]) return;
    float w = x1 - x0, h = y1 - y0;
    if (f.cx) { x0 = gap + f.u[0] * (D.x - gap); if (i != kPanControls) w = f.u[1] * (D.x - gap) - x0; }
    if (f.cy) { y0 = gap + f.u[2] * (D.y - gap); if (i != kPanControls) h = f.u[3] * (D.y - gap) - y0; }
    w = std::floor(std::clamp(w, std::min(Em(120.0f), D.x), std::max(D.x - 2.0f * gap, 1.0f)) + 0.5f);
    h = std::floor(std::clamp(h, std::min(Em(34.0f), D.y), std::max(D.y - 2.0f * gap, 1.0f)) + 0.5f);
    if (i == scenePan) {                                     // it opens downwards, or upwards at the bottom border
      // No taller than its rows need.
      const float most = h;
      sceneFullH = most;
      float fit = sceneNeedH > 0.0f ? std::min(sceneNeedH, most) : most;
      if (sceneNeedH > most + 1.0f && sceneRowPitch > 0.0f && most > sceneAround + sceneRowPitch)      // whole rows only
        fit = sceneAround + std::floor((most - sceneAround) / sceneRowPitch) * sceneRowPitch;
      sceneFitTo = fit;
      if (sceneOpenT <= 0.0f || sceneFitH <= 0.0f || std::fabs(fit - sceneFitH) < 1.0f) sceneFitH = fit;
      else if (!sceneShutNow && !(escKeyPressed && escStartedInSearch)) sceneFitH += (fit - sceneFitH) * std::min(1.0f, io.DeltaTime * 18.0f);
      h = std::min(sceneFitH, most);
      const float box = std::min(sceneBoxH > 0.0f ? sceneBoxH : Em(72.0f), h), k = sceneOpenT * sceneOpenT * (3.0f - 2.0f * sceneOpenT);
      const bool  low = y0 + most > D.y - 2.0f * gap && y0 > D.y * 0.25f;
      const float now = std::floor(box + (h - box) * k + 0.5f);
      if (low) y0 += most - now;
      h = now;
    }
    f.x = std::floor(O.x + std::clamp(x0, 0.0f, std::max(D.x - w, 0.0f)) + 0.5f);
    f.y = std::floor(O.y + std::clamp(y0, 0.0f, std::max(D.y - h, 0.0f)) + 0.5f);
    f.sw = w; f.sh = h;
  };
  auto fit = [&](int i, float most) { const float h = floatPanels[i].wantH; return h > 0.0f ? std::min(h, most) : most; };
  const bool  narrow = D.x < Em(1250.0f);
  const float leftW  = std::floor(std::min(std::max(D.x * 0.17f, Em(230.0f)), D.x * 0.36f));
  const float rightW = std::floor(std::min(std::max(D.x * 0.20f, Em(280.0f)), D.x * 0.42f));
  const float third  = std::floor(D.y * 0.31f);
  const float rightX = D.x - gap - rightW, midX = gap + leftW + gap;

  const FloatPanel& ctl = floatPanels[kPanControls];
  const float ctlW = ctl.wantW > 0.0f ? std::min(ctl.wantW, D.x - 2.0f * gap) : D.x - 2.0f * gap, ctlH = ctl.wantH > 0.0f ? ctl.wantH : Em(38.0f);
  // Each column goes up to the very top where the row of buttons leaves it room.
  // The row keeps clear of the left one; while it records it is longer, and the
  // right one may have to go under it.
  const bool  besideL = ctl.cy || midX + ctlW <= D.x - gap;
  const float ctlX = std::max(std::floor((D.x - ctlW) * 0.5f), besideL ? midX : gap);
  place(kPanControls, ctlX, gap, ctlX + ctlW, gap + ctlH);
  const bool  besideR = ctl.cy || ctlX + ctlW + gap <= rightX;
  const float under = ctl.cy ? gap : gap + ctlH + gap, leftY = besideL ? gap : under, rightY = besideR ? gap : under;

  const float tagH = Em(28.0f);
  const FloatPanel& bot = floatPanels[kPanBottom];
  place(kPanBottom, narrow ? gap : midX, D.y - gap - fit(kPanBottom, third), narrow ? D.x - gap : rightX - gap, D.y - gap);
  // Where what stands on the bottom row ends.
  auto above = [&](const FloatPanel& f, float floor) {
    if (!f.live) return floor;
    if (f.min || f.fold > 0.0f) return floor - tagH - gap;
    return f.y - O.y > D.y * 0.35f ? std::min(floor, f.y - O.y - gap) : floor;
  };
  const float floorY = D.y - gap;
  const float sideFloor = narrow ? above(bot, floorY) : floorY;
  const FloatPanel& cine = floatPanels[kPanCinematic];
  place(kPanCinematic, gap, sideFloor - fit(kPanCinematic, third), gap + leftW, sideFloor);
  const bool cineUnder = cine.x - O.x < gap + leftW;         // still in the left column
  const float sceneFloor = cineUnder ? above(cine, sideFloor) : sideFloor;
  place(kPanScene, gap, leftY, gap + leftW, leftY + std::min(std::floor(D.y * 0.4f), std::max(sceneFloor - leftY, Em(120.0f))));
  place(kPanRight, rightX, rightY, D.x - gap, rightY + std::min(std::floor(D.y * 0.5f), std::max(sideFloor - rightY, Em(120.0f))));
  place(kPanViewport, midX, under, rightX - gap, above(bot, floorY));
  for (int i = kPanCount; i < kPanMax; ++i)
    if (floatPanels[i].live) place(i, gap, under, gap + leftW, under + third);

  for (int i = 0; i < kPanMax; ++i) {
    const FloatPanel& f = floatPanels[i];
    if (i == kPanControls || i == kPanViewport || !f.node || held[i]) continue;
    const ImGuiDockNode* n = ImGui::DockBuilderGetNode(f.node);
    if (!n) continue;
    if (f.fold > 0.0f) { ImGui::DockBuilderSetNodePos(f.node, kOffScreen); continue; }
    const ImVec2 o = SlideOffset(f);
    if (build || std::fabs(n->Pos.x - f.x - o.x) > 0.5f || std::fabs(n->Pos.y - f.y - o.y) > 0.5f) ImGui::DockBuilderSetNodePos(f.node, ImVec2(f.x + o.x, f.y + o.y));
    if (i == scenePan && !build) continue;                   // its size moves: given once the frame is drawn, or the border trails the list
    if (build || std::fabs(n->Size.x - f.sw) > 0.5f || std::fabs(n->Size.y - f.sh) > 0.5f)         ImGui::DockBuilderSetNodeSize(f.node, ImVec2(f.sw, f.sh));
  }

  // A soft shadow under every window there is.
  ImDrawList* dl = ImGui::GetBackgroundDrawList();
  for (const ImGuiWindow* w : g.Windows) {
    if (!w->WasActive || w->Hidden || w->RootWindowDockTree != w || w->Collapsed ||
        (w->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_NoBackground))) continue;
    const float r = w->WindowRounding;
    for (int i = 5; i >= 1; --i) {
      const float e = Em(2.6f) * (float)i;
      dl->AddRectFilled(ImVec2(w->Pos.x - e, w->Pos.y - e + Em(4.0f)), ImVec2(w->Pos.x + w->Size.x + e, w->Pos.y + w->Size.y + e + Em(4.0f)),
                        ImGui::GetColorU32(IM_COL32(0, 0, 0, 18)), r + e);
    }
  }
}

// The panels are made anew when the editor comes up: open the tab that was
// open in each. Called once their windows have been submitted.
void Renderer::RestorePanelTabs() {
  if (const FloatPanel& f = floatPanels[tabPanel[0]]; f.node && f.sw > 0.0f)
    if (const ImGuiDockNode* n = ImGui::DockBuilderGetNode(f.node); n && (std::fabs(n->Size.x - f.sw) > 0.5f || std::fabs(n->Size.y - f.sh) > 0.5f))
      ImGui::DockBuilderSetNodeSize(f.node, ImVec2(f.sw, f.sh));
  float fit = 14.0f;
  for (int i = kPanScene; i < kPanMax; ++i) {                // a panel's title bar belongs to its host window
    if (i == kPanViewport || !floatPanels[i].live) continue;
    const ImGuiDockNode* n = ImGui::DockBuilderGetNode(floatPanels[i].node);
    if (!n || !n->HostWindow || !n->HostWindow->Active) continue;
    ImGui::Begin(n->HostWindow->Name);
    // The first tab's clear end, left of where ImGui's own begins, opens it too.
    if (ImGuiTabBar* tb = n->TabBar; tb && tb->Tabs.Size && gTabPad.y > 0.0f) {
      const ImVec2 m = ImGui::GetIO().MousePos;
      const bool on = m.x >= n->Pos.x && m.x < tb->BarRect.Min.x && m.y >= n->Pos.y && m.y < n->Pos.y + TabStripH();
      // (On release: held, it is the panel's title, which keeps the focus where it was.)
      static int pressed = -1;
      if (ImGui::IsMouseClicked(0)) {
        if (on && ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) pressed = i;
        else if (pressed == i) pressed = -1;
      }
      if (on && pressed == i && ImGui::IsMouseReleased(0) && ImGui::GetIO().MouseDragMaxDistanceSqr[0] < 16.0f)
        ImGui::FocusWindow(tb->Tabs[0].Window);              // (a panel shows the tab that has the focus)
      float names = Em(30.0f);
      for (const ImGuiTabItem& t : tb->Tabs) if (t.Window) names += ImGui::CalcTextSize(t.Window->Name, nullptr, true).x + 1.0f + ImGui::GetStyle().ItemInnerSpacing.x;
      fit = std::min(fit, (n->Size.x - names) / (float)(2 * tb->Tabs.Size + 1));
    }
    DrawTabStrip(n);
    MinimiseButton(i);
    ImGui::End();
  }
  gTabPadFit = std::max(fit, 6.0f);
  if (!panelTabsRestore) return;
  for (const FloatPanel& f : floatPanels)
    if (const ImGuiWindow* w = f.tab ? ImGui::FindWindowByName(f.tab) : nullptr; w && w->DockNode) {
      w->DockNode->SelectedTabId = w->TabId;
      if (w->DockNode->TabBar) w->DockNode->TabBar->NextSelectedTabId = w->TabId;
    }
  if (panelSettle > 0) return;                               // new windows take the focus, and the tab, as they come up
  panelTabsRestore = false;
  if (floatPanels[kPanRight].tab) ImGui::SetWindowFocus(floatPanels[kPanRight].tab);
}

// Leaving the editor: the panels, as plain boxes, slide out and fade.
void Renderer::DrawPanelsLeaving() {
  if (panelsOut <= 0.0f) return;
  panelsOut = std::max(0.0f, panelsOut - std::min(ImGui::GetIO().DeltaTime, 0.034f) / 0.2f);
  floatFade = panelsOut;
  const float A = panelsOut * panelsOut;
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const float round = ImGui::GetStyle().WindowRounding;
  for (int i = 0; i < kPanMax; ++i) {
    const FloatPanel& f = floatPanels[i];
    if (!f.live || f.fold > 0.0f || i == kPanViewport) continue;
    const ImVec2 o = SlideOffset(f), p(f.x + o.x, f.y + o.y), q(p.x + f.sw, p.y + f.sh);
    dl->AddRectFilled(p, q, ImGui::GetColorU32(ImGuiCol_WindowBg, A), round);
    dl->AddRect(p, q, ImGui::GetColorU32(ImGuiCol_Border, A), round);
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawUniversePanel  (floating — the universe generator, see docs/universe.md)
// ─────────────────────────────────────────────────────────────────────────────
// MOCKUP. Every dial from the design is present so the shape can be judged
// before anything is wired; controls that do nothing yet are marked. Kept in
// its own window rather than the Spawn tab because it is far too large to sit
// in a docked side panel.
void Renderer::DrawUniversePanel() {
  if (!showUniversePanel) return;
  const PropSpacing spacing;
  ImGui::SetNextWindowSize(ImVec2(Em(460), Em(760)), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Universe Generator", &showUniversePanel)) { ImGui::End(); return; }
  DrawUniverseSettings();
  ImGui::End();
}

// The universe's settings themselves: in their own window when making one from
// Spawn New, and in the inspector when the Universe row is selected.
void Renderer::DrawUniverseSettings(bool inInspector) {
    auto todo = [&]() {
      const ImVec4 amber(0.85f, 0.65f, 0.25f, 1.0f);
      const float room = ImGui::GetCurrentWindow()->WorkRect.Max.x - ImGui::GetItemRectMax().x;
      ImGui::PushStyleColor(ImGuiCol_TextDisabled, amber);
      if (room > ImGui::CalcTextSize("(not implemented)").x + Em(12.0f)) { ImGui::SameLine(); ImGui::TextDisabled("(not implemented)"); }
      else PropNote("(not implemented)");
      ImGui::PopStyleColor();
    };
    auto& U = universeForm;
    auto percent = [](const char* id, float* share) {           // kept as 0..1, shown as 0..100
      float p = *share * 100.0f;
      if (ui::SliderFloat(id, &p, 0.0f, 100.0f, "%.0f%%")) *share = p / 100.0f;
    };

    PropCard();
    PropLabel("Name");
    ui::InputText("##uni", U.name, sizeof(U.name));

    // The controls that actually build something live at the TOP: the panel is
    // long and mostly mockup, and having to scroll past all of it to reach the
    // button (and back up to change a count) is a chore every single time.
    PropLabel("Galaxies");
    // Logarithmic: the useful range now spans three decades, and a linear slider
    // over it makes every count under a few hundred impossible to hit.
    ui::SliderInt("##unigalcount", &universeGalaxyCount, 10, 10000, "%d",
                     ImGuiSliderFlags_Logarithmic);
    PropLabel("Stars each"); ui::SliderInt("##unistars", &universeStarsPerGalaxy, 1000, 200000, "%d",
                     ImGuiSliderFlags_Logarithmic);
    PropNote("= %.1fM stars total",
                        universeGalaxyCount * (double)universeStarsPerGalaxy / 1e6);
    // Each galaxy is its own object with its own draw, so the per-frame cost is
    // linear in the count regardless of how few stars each one is built at.
    if (universeGalaxyCount > 2000)
      PropNote("Every galaxy draws separately — past ~2000 the frame rate drops.");
    if (!inInspector) {
      if (ImGui::Button("Create Universe", ImVec2(-FLT_MIN, 0))) {
        if (universeCreate) universeCreate(universeForm);
      }
    } else {
      // In the inspector this is the universe that exists: it is replaced, not added to.
      if (ImGui::Button("Regenerate universe", ImVec2(-FLT_MIN, 0))) ImGui::OpenPopup("Regenerate universe?");
      ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
      if (ImGui::BeginPopupModal("Regenerate universe?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("The universe will be deleted and a new one made from these settings.");
        ImGui::TextUnformatted("Its galaxies go, with everything named, moved or deleted in it.");
        ImGui::TextUnformatted("Your own objects and clouds are not touched.");
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.55f, 0.10f, 0.10f, 1.00f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.75f, 0.20f, 0.20f, 1.00f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.90f, 0.15f, 0.15f, 1.00f)));
        if (ImGui::Button("Delete and regenerate", ImVec2(Em(200), 0))) {
          universeRegenPending = true;          // done after every panel has drawn: it removes clouds
          ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(3);
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(Em(100), 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
      }
    }
    PropNote("Generated objects never simulate physics by default.");
    ImGui::Separator();

    PropLabel("Preset");
    ImGui::SetNextItemWidth(-1);
    const char* presets[] = { "Observable Universe", "Home (familiar start)",
                              "Sandbox", "Deep Field", "Custom" };
    ui::Combo("##unipreset", &U.preset, presets, IM_ARRAYSIZE(presets)); todo();
    PropNote("Presets are the main interface — the dials below are for tuning.");

    // ── The one axis that matters ──
    PropHeading("Reality Mix");
    ImGui::Text("%.0f%% empirical", U.empirical * 100.0f);
    ImGui::SetNextItemWidth(-1);
    ui::SliderFloat("##uniempirical", &U.empirical, 0.0f, 1.0f, ""); todo();
    PropNote("REAL  <-------------------->  PROCEDURAL");
    PropNote("Nothing is partly real: this is how much of the universe is\n"
                        "grounded in measurements rather than generated.");

    ui::Checkbox("Home surroundings", &U.homeSurroundings); todo();
    PropNote("Pin the real Milky Way and Solar System so you start\n"
                        "somewhere familiar, wherever the slider sits.");

    // ── Real source ──
    if (PropSection("Configure Real Source")) {
      PropLabel("Dataset preset");
      const char* dsets[] = { "Best available", "Gaia-focused", "Extragalactic",
                              "Nearby universe", "Custom" };
      ImGui::SetNextItemWidth(-1);
      ui::Combo("##unidset", &U.datasetPreset, dsets, IM_ARRAYSIZE(dsets)); todo();

      PropHeading("Data sources");
      ui::Checkbox("Stars##us",      &U.srcStars);
      ui::Checkbox("Galaxies##us",   &U.srcGalaxies);
      ui::Checkbox("Exoplanets##us", &U.srcExoplanets);
      ui::Checkbox("Nebulae##us",    &U.srcNebulae);
      ui::Checkbox("Black holes##us",&U.srcBlackHoles);
      ui::Checkbox("Clusters##us",   &U.srcClusters);
      PropNote("Real does not mean complete — catalogues are"); todo();
      PropNote("magnitude-limited and full of holes.");

      PropHeading("Unknown data");
      ImGui::RadioButton("Leave unknown##uu",        &U.unknownData, 0);
      ImGui::RadioButton("Infer statistically##uu",  &U.unknownData, 1);
      ImGui::RadioButton("Procedurally complete##uu",&U.unknownData, 2); todo();

      PropHeading("Measurement handling");
      ImGui::RadioButton("Best estimate##um",     &U.measurement, 0);
      ImGui::RadioButton("Sample uncertainty##um",&U.measurement, 1);
      ImGui::RadioButton("Show uncertainty##um",  &U.measurement, 2); todo();

      PropLabel("Epoch");
      const char* epochs[] = { "Current observational data" };
      ImGui::SetNextItemWidth(-1);
      ui::Combo("##uniepoch", &U.epoch, epochs, IM_ARRAYSIZE(epochs)); todo();
    }

    // ── Procedural ──
    if (PropSection("Configure Generator", ImGuiTreeNodeFlags_DefaultOpen)) {
      PropLabel("Seed");
      ImGui::SetNextItemWidth(Em(-90));
      int seedi = (int)U.seed;
      if (ImGui::InputInt("##uniseed", &seedi, 0, 0)) U.seed = (unsigned)seedi;
      ImGui::SameLine();
      if (ImGui::Button("Randomize##uni")) U.seed = (unsigned)(U.seed * 1664525u + 1013904223u);

      PropLabel("Generator");
      const char* gens[] = { "Standard Cosmological", "Artistic", "Uniform",
                             "Clustered", "Custom" };
      ImGui::SetNextItemWidth(-1);
      ui::Combo("##unigen", &U.generator, gens, IM_ARRAYSIZE(gens)); todo();

      PropHeading("Scale");
      PropLabel("Radius"); ui::SliderFloat("##uniradius", &U.radiusGly, 0.1f, 46.0f, "%.1f Gly"); todo();

      PropHeading("Structure");
      PropLabel("Cosmic web"); ui::SliderFloat("##uweb",  &U.cosmicWeb,     0.0f, 2.0f, "%.2f");
      PropLabel("Clustering"); ui::SliderFloat("##uclu",  &U.clustering,    0.0f, 2.0f, "%.2f");
      PropLabel("Void size"); ui::SliderFloat("##uvoid", &U.voidSize,      0.0f, 2.0f, "%.2f");
      PropLabel("Galaxy density"); ui::SliderFloat("##uden",  &U.galaxyDensity, 0.0f, 2.0f, "%.2f"); todo();

      PropHeading("Galaxy population");
      PropLabel("Spiral"); percent("##upsp", &U.popSpiral);
      PropLabel("Elliptical"); percent("##upel", &U.popElliptical);
      PropLabel("Irregular"); percent("##upir", &U.popIrregular); todo();

      PropHeading("Physical model");
      ImGui::RadioButton("Realistic##up",   &U.physicalModel, 0); ImGui::SameLine();
      ImGui::RadioButton("Relaxed##up",     &U.physicalModel, 1); ImGui::SameLine();
      ImGui::RadioButton("Custom laws##up", &U.physicalModel, 2); todo();

      PropHeading("Galaxy contents");
      ui::Checkbox("Central black holes##uc", &U.centralBlackHoles);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("A supermassive hole at each galaxy's centre, sized from its own\n"
                          "rotation curve (M-sigma). Gives every galaxy something you can\n"
                          "select and fly to.");
      PropLabel("Nebulae per galaxy"); ui::SliderInt("##unneb", &U.nebulaePerGalaxy, 0, 8, "%d");
      PropLabel("Variety"); ui::SliderFloat("##uvar", &U.variety, 0.0f, 1.0f, "%.2f");
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How far generation strays from a star and some bare planets.\n"
                          "0    plain systems, as universes used to be\n"
                          "0.3  plausible: air, clouds, rings, moons, asteroids, double\n"
                          "     suns, the odd black hole\n"
                          "1    anything goes: monster holes, ringed rocks, potato\n"
                          "     planets, wild colours");
      PropLabel("Clusters per galaxy"); ui::SliderInt("##uncl",  &U.clustersPerGalaxy, 0, 12, "%d");
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Small clouds inside each galaxy, each with its own look: knots of\n"
                          "stars, glowing nebulae, and dark dust that blots out what is behind\n"
                          "it. They appear when you are in or beside the galaxy. (A galaxy\n"
                          "whose black hole is drawn oversized also gets a ring of cloud round\n"
                          "it; Variety decides how many do.)");
      PropLabel("Planets per system"); ui::SliderInt("##unpl",  &U.planetsPerSystem, 0, 12, "%d");
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Every star in a galaxy can have planets - the systems sit on\n"
                          "the galaxy's OWN stars, so the star you fly at is the star you\n"
                          "arrive at. The nearest few become real objects as you approach.");
      PropLabel("Live at once"); ui::SliderInt("##unlive", &U.liveObjectBudget, 0, 512, "%d");
      PropLabel("Nebula detail"); ui::SliderInt("##unres", &U.nebulaVolumeRes, 16, 128, "%d");
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Baked volume per generated nebula. Out here they are tens of\n"
                          "pixels across, so this is mostly a VRAM dial: %.1f MB each,\n"
                          "%.0f MB if the budget filled with nebulae.",
                          std::pow((double)U.nebulaVolumeRes,3.0)*8.0/1e6,
                          std::pow((double)U.nebulaVolumeRes,3.0)*8.0/1e6*U.liveObjectBudget);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Contents are generated from each galaxy's seed and cost nothing\n"
                          "until they are near enough to draw. This caps how many exist as\n"
                          "real objects at any moment - the nearest galaxies win.\n"
                          "About %.0f MB at this setting.", U.liveObjectBudget * 0.192);
      {
        const int per = (U.centralBlackHoles ? 1 : 0) + U.nebulaePerGalaxy;
        PropNote("%d galaxies x %d = %.3g bodies described, %d real at once",
                            universeGalaxyCount, per,
                            (double)universeGalaxyCount * per, U.liveObjectBudget);
      }

      PropHeading("Generation depth");
      const char* depth[] = { "Full", "Dynamic", "On demand", "Off" };
      PropLabel("Galaxies"); ui::Combo("##udg", &U.depthGalaxies, depth, IM_ARRAYSIZE(depth));
      PropLabel("Planets"); ui::Combo("##udp", &U.depthPlanets,  depth, IM_ARRAYSIZE(depth));
      PropLabel("Surfaces"); ui::Combo("##udu", &U.depthSurfaces, depth, IM_ARRAYSIZE(depth)); todo();
    }

    // ── Mixing ──
    if (PropSection("Mixing")) {
      PropHeading("Mixing mode");
      ImGui::RadioButton("Preserve observed objects##ux", &U.mixMode, 0);
      ImGui::RadioButton("Spatial blend##ux",             &U.mixMode, 1);
      ImGui::RadioButton("Statistical blend##ux",         &U.mixMode, 2);
      ImGui::RadioButton("Replace progressively##ux",     &U.mixMode, 3); todo();

      PropHeading("Reality constraints (by scale)");
      PropNote("Reality fades with distance — we genuinely know more nearby.");
      ImGui::BeginDisabled(true);
      PropLabel("Solar System"); ui::SliderFloat("##rc1", &U.scaleSolar,      0,1, "LOCKED");
      PropLabel("Nearby stars"); percent("##rc2", &U.scaleNearby);
      PropLabel("Milky Way"); percent("##rc3", &U.scaleMilkyWay);
      PropLabel("Local Group"); percent("##rc4", &U.scaleLocalGroup);
      PropLabel("Nearby galaxies"); percent("##rc5", &U.scaleNearbyGal);
      PropLabel("Large-scale structure"); percent("##rc6", &U.scaleLSS);
      PropLabel("Distant universe"); percent("##rc7", &U.scaleDistant);
      ImGui::EndDisabled(); todo();

      PropHeading("Reality by data type");
      ImGui::BeginDisabled(true);
      PropLabel("Stars"); percent("##rt1", &U.typeStars);
      PropLabel("Exoplanets"); percent("##rt2", &U.typeExo);
      PropLabel("Galaxies"); percent("##rt3", &U.typeGalaxies);
      PropLabel("Nebulae"); percent("##rt4", &U.typeNebulae);
      PropLabel("Black holes"); percent("##rt5", &U.typeBlackHoles);
      PropLabel("Dark matter"); percent("##rt6", &U.typeDarkMatter);
      ImGui::EndDisabled(); todo();
    }

    PropDivider();
    PropNote("Everything above is still mockup — the live controls are at the top.");
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawSpawnPanel  (docked left-top — spawn tools)
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DrawSpawnPanel(const SceneCallbacks& cb) {
  // A popout in the middle of the screen, opened by "Spawn New" in the Scene
  // panel: four buttons. Universe and Cloud go straight to their own creator
  // windows; Object and Camera open theirs here, in place of the buttons.
  // Anything that spawns or opens a creator puts it away again.
  if (!showSpawnPopup) return;
  const PropSpacing spacing;
  {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    // The forms get a fixed, comfortable width and whatever height their
    // contents need (the object form grows and shrinks with its type).
    if (spawnPage != 0) {
      const float w = spawnPage == 1 ? Em(440) : Em(380);
      ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0.0f), ImVec2(w, vp->WorkSize.y * 0.9f));
    }
  }
  ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                           ImGuiWindowFlags_AlwaysAutoResize;
  // A window of its own per page, so each opens centred at its own size.
  const char* title = spawnPage == 1 ? "New Object" : spawnPage == 2 ? "New Camera" : "Spawn New";
  if (!ImGui::Begin(title, &showSpawnPopup, flags)) { ImGui::End(); return; }

  if (spawnPage == 0) {
    const ImVec2 bs(Em(220), ImGui::GetFrameHeight() * 1.6f);
    if (ImGui::Button("Universe", bs)) { showUniversePanel = true; showSpawnPopup = false; }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Opens the universe generator: galaxies and their contents from a seed");
    if (ImGui::Button("Object", bs)) spawnPage = 1;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("A planet, star, black hole, nebula, small body or model");
    if (ImGui::Button("Cloud", bs)) { showProceduralGen = true; showSpawnPopup = false; }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Opens the cloud creator: a galaxy, a sculpted shape or a formation file");
    if (ImGui::Button("Camera", bs)) spawnPage = 2;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("A viewpoint you can frame, keyframe and view in the secondary window");
  } else {
    // ── Object ──
    if (spawnPage == 1) {
      PropCard();
      PropLabel("Name");
      ui::InputText("##Name##sp", spawnForm.name, sizeof(spawnForm.name));
      {
        double mMin = 1e-12, mMax = 1e8;
        PropLabel("Mass");
        ImGui::DragScalar("##Mass##sp", ImGuiDataType_Double, &spawnForm.mass,
                          0.01f, &mMin, &mMax, "%.4g Suns", ImGuiSliderFlags_Logarithmic);
        PropNote("= %s", units::FormatMassMsun(spawnForm.mass).c_str());
      }

      PropCheckbox("Spawn in front of camera##sfront", &spawnForm.placeInFront);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Place it ahead of the camera, framed by its size,\n"
                          "instead of at the position below.");
      ImGui::BeginDisabled(spawnForm.placeInFront);
      PropLabelAbove("Position (AU)");
      float pos[3] = { spawnForm.posX, spawnForm.posY, spawnForm.posZ };
      if (ui::DragFloat3("##spos", pos, 0.1f, -50.f, 50.f, "%.2f")) {
        spawnForm.posX = pos[0]; spawnForm.posY = pos[1]; spawnForm.posZ = pos[2];
      }
      ImGui::EndDisabled();

      PropLabelAbove("Velocity (AU/yr)");
      float vel[3] = { spawnForm.velX, spawnForm.velY, spawnForm.velZ };
      if (ui::DragFloat3("##svel", vel, 0.01f, -10.f, 10.f, "%.3f")) {
        spawnForm.velX = vel[0]; spawnForm.velY = vel[1]; spawnForm.velZ = vel[2];
      }

      ImGui::Spacing();
      const char* shaderItems[] = { "Planet", "Star", "Black Hole", "Free Model", "Nebula", "Small Body" };
      PropLabel("Type");
      if (ui::Combo("##stype", &spawnForm.shaderType, shaderItems, 6)) {
        spawnForm.surfacePreset = (spawnForm.shaderType == 5) ? 7 : -1;
        if (spawnForm.shaderType == 5)      { spawnForm.mass = 1.0e-13; spawnForm.visualRadius = 2.0e-7f; }  // a ~30 km moonlet
        else if (spawnForm.shaderType == 0) spawnForm.mass = 3.0e-6;  // Earth
        else if (spawnForm.shaderType == 1) spawnForm.mass = 1.0;     // Sun
        else if (spawnForm.shaderType == 2) spawnForm.mass = 4.15e6;  // Sgr A*
        else if (spawnForm.shaderType == 4) spawnForm.mass = 1.0e-9;  // Nebula: a volume, no pull to speak of
        else                                spawnForm.mass = 3.0e-6;  // Free Model
      }
      if (spawnForm.shaderType == 4) {
        ImGui::TextWrapped("A ray-marched emission volume: gas lit by its own embedded stars, "
                           "coloured by species, dust lanes carved by absorption. Everything "
                           "comes from the seed; tune it in the inspector after spawning.");
        PropLabel("Radius (ly)");
        ui::DragFloat("##snebr", &spawnForm.nebulaRadiusLy, 0.1f, 0.2f, 300.0f, "%.1f ly", ImGuiSliderFlags_Logarithmic);
        PropLabel("Palette");
        const char* pals[] = { "Natural (H-alpha pink, OIII teal)", "Hubble (SII red, H-alpha green, OIII blue)" };
        ui::Combo("##snebp", &spawnForm.nebulaPalette, pals, 2);
        PropLabel("Seed");
        ImGui::InputInt("##snebs", &spawnForm.nebulaSeed);
      }
      if (spawnForm.shaderType == 1) {
        PropLabel("Temperature");
        ImGui::SetNextItemWidth(-(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x));
        ui::SliderFloat("##stemp", &spawnForm.temperature, 1000.f, 50000.f, "%.0f K");
        float r, g, b;
        BlackbodyColor(spawnForm.temperature, r, g, b);
        ImGui::SameLine();
        ImGui::ColorButton("##sbb", ImVec4(r, g, b, 1.f), ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
      }

      // Planet / Small Body: an optional (planet) or required (small body)
      // generated surface. Everything else is tuned in the inspector afterwards.
      if (spawnForm.shaderType == 0 || spawnForm.shaderType == 5) {
        const bool small = (spawnForm.shaderType == 5);
        if (small) {
          PropLabel("Size (AU)");
          ui::DragFloat("##sbsize", &spawnForm.visualRadius, 1e-8f, 1e-9f, 1e-3f, "%.3g AU",
                           ImGuiSliderFlags_Logarithmic);
        }
        PropLabel("Surface");
        const char* cur = (spawnForm.surfacePreset < 0) ? "Plain colour" : SurfacePresetName(spawnForm.surfacePreset);
        if (ui::BeginCombo("##ssurf", cur)) {
          if (!small && ui::Option("Plain colour", spawnForm.surfacePreset < 0)) spawnForm.surfacePreset = -1;
          for (int p = small ? 6 : 0; p < (small ? kSurfacePresetCount : kSurfacePlanetPresets); ++p)
            if (ui::Option(SurfacePresetName(p), spawnForm.surfacePreset == p)) spawnForm.surfacePreset = p;
          ui::EndCombo();
        }
        if (spawnForm.surfacePreset >= 0) {
          PropLabel("Seed");
          ImGui::InputInt("##ssurfseed", &spawnForm.surfaceSeed);
        }
      }

      // Free Model: size + OBJ mesh picker
      bool freeModel = (spawnForm.shaderType == 3);
      if (freeModel) {
        PropLabel("Size (AU)");
        ui::DragFloat("##ssize", &spawnForm.visualRadius, 0.001f, 1e-5f, 5.0f, "%.4g AU",
                         ImGuiSliderFlags_Logarithmic);
        PropHeading("Mesh (.obj)");
        static std::vector<std::string> modelFiles;
        static bool modelsScanned = false;
        if (!modelsScanned) { modelFiles = ScanModelFiles(); modelsScanned = true; }
        if (ImGui::Button("Rescan##sfo")) modelFiles = ScanModelFiles();
        ImGui::SameLine();
        ImGui::TextDisabled("%zu in models/", modelFiles.size());
        std::string curName = std::filesystem::path(spawnForm.meshPath).filename().string();
        ImGui::SetNextItemWidth(-1);
        if (ui::BeginCombo("##sfomodel", curName.empty() ? "(pick a model)" : curName.c_str(), true)) {
          for (const auto& f : modelFiles)
            if (ui::Option(f.c_str(), curName == f))
              std::snprintf(spawnForm.meshPath, sizeof(spawnForm.meshPath), "models/%s", f.c_str());
          ui::EndCombo();
        }
        ImGui::SetNextItemWidth(-1);
        ui::InputTextWithHint("##sfopath", "models/your_model.obj",
                                 spawnForm.meshPath, sizeof(spawnForm.meshPath));
      }

      PropDivider();
      bool canSpawn = !freeModel || spawnForm.meshPath[0] != '\0';
      if (!canSpawn) ImGui::BeginDisabled();
      if (ImGui::Button("Spawn", ImVec2(-FLT_MIN, 0))) {
        if (cb.spawnPhysicsObject) cb.spawnPhysicsObject(spawnForm);
        spawnForm.placeInFront = true;   // back to the default for the next spawn
        showSpawnPopup = false;
      }
      if (!canSpawn) {
        ImGui::EndDisabled();
        PropNote("Pick or type an .obj path first.");
      }
      if (ImGui::Button(ghostDragActive ? "Cancel Drag" : "Place (Drag)", ImVec2(-FLT_MIN, 0))) {
        ghostDragActive = !ghostDragActive;
        if (ghostDragActive) {
          ghostX = spawnForm.posX; ghostY = spawnForm.posY; ghostZ = spawnForm.posZ;
          showSpawnPopup = false;          // out of the way of the viewport
        }
      }
      if (ghostDragActive)
        ImGui::TextColored(ImVec4(0.2f, 0.8f, 1.0f, 1.0f), "Click viewport to place");
    }

    // ── Camera ──
    if (spawnPage == 2) {
      PropCard();
      static float camSpawnPos[3] = { 0.0f, 0.0f, -3.0f };
      static float camSpawnFov    = 45.0f;
      ImGui::TextWrapped("A viewpoint you can frame, keyframe and view in the "
                         "secondary window. Shown as a frustum in the scene.");
      PropLabelAbove("Position (AU)");
      ui::DragFloat3("##camspawnpos", camSpawnPos, 0.1f, -50.f, 50.f, "%.2f");
      PropLabel("Field of View");
      ui::SliderFloat("##camspawnfov", &camSpawnFov, 1.0f, 120.0f, "%.1f deg");
      PropDivider();
      if (ImGui::Button("Spawn Camera", ImVec2(-FLT_MIN, 0))) {
        SceneCamera cam;
        cam.name     = "Camera " + std::to_string(sceneCameras.size() + 1);
        cam.position = dvec3(camSpawnPos[0], camSpawnPos[1], camSpawnPos[2]);
        cam.fov      = camSpawnFov;
        sceneCameras.push_back(cam);
        selectedIdx  = CameraSentinel((int)sceneCameras.size() - 1);
        showSpawnPopup = false;
      }
      if (ImGui::Button("Spawn at Freecam", ImVec2(-FLT_MIN, 0))) {
        const float r2d = 57.2957795f;
        SceneCamera cam;
        cam.name       = "Camera " + std::to_string(sceneCameras.size() + 1);
        cam.position   = dvec3(gCamAnchor[0] - cameraTranslate[0],
                               gCamAnchor[1] - cameraTranslate[1],
                               gCamAnchor[2] - cameraTranslate[2]);
        cam.rotationDeg = { pitch * r2d, rotation * r2d, roll * r2d };
        cam.fov        = zoom;
        showSpawnPopup = false;
        sceneCameras.push_back(cam);
        selectedIdx    = CameraSentinel((int)sceneCameras.size() - 1);
      }
      PropNote("%zu camera(s) in scene", sceneCameras.size());
    }
  }
  ImGui::End();
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawSceneHierarchy  (docked left-bottom — object list + save/load)
// ─────────────────────────────────────────────────────────────────────────────
// ─────────────────────────────────────────────────────────────────────────────
// Scene list rows: a dot in the kind's colour (the same palette as the
// exploration labels), the name, and a dim detail right-aligned. One row style
// for every kind; selection uses the theme's own highlight. Returns the
// Selectable's click; the row is the last item, so hover / drag / context
// menus attached after it work as with a plain Selectable.
// ─────────────────────────────────────────────────────────────────────────────
static const ImU32 kFrameGreen = IM_COL32(70, 255, 95, 255);
static void FrameDot(ImDrawList* dl, ImVec2 c, float r) {
  dl->AddCircleFilled(c, r + 1.5f, IM_COL32(0, 0, 0, 170), 20);
  dl->AddCircleFilled(c, r, kFrameGreen, 20);
}
// The dot in a line of text, the name going on after it.
static void FrameDotInline() {
  const float h = ImGui::GetTextLineHeight();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::Dummy(ImVec2(h * 0.6f, h));
  FrameDot(ImGui::GetWindowDrawList(), ImVec2(p.x + h * 0.3f, p.y + h * 0.5f), h * 0.22f);
  ImGui::SameLine(0.0f, Em(5));
}
const char* const kFrameTip = "The camera goes along with it as time plays, here and in exploration,\n"
                               "and turns with it when you are low over its ground.\n"
                               "One thing at a time.";

// A row is two lines tall, its name a little larger than the rest of the UI.
// Every row and the list round it are laid out from these: one gap between the
// blocks, one inset at each side of a row, and a slot for the dot or icon.
static float SceneRowH()    { return std::floor(ImGui::GetTextLineHeight() * 2.0f + Em(6.0f)); }
static float SceneGap()     { return std::floor(Em(8.0f)); }
static float SceneInset()   { return std::floor(Em(4.0f)); }         // between the list's surface and a row's highlight
static constexpr float kSceneRowGap = 2.0f;
static float SceneFoldW()   { return Em(16.0f); }                    // the arrow of a row that opens
static float gSceneRowRight = 12.0f;                                 // clear at a row's right end, for the scroll bar
static float SceneDotX()    { return Em(16.0f); }                    // the middle of the dot
static float SceneNameX()   { return Em(30.0f); }
static void SceneRowBack(ImVec2 r0, ImVec2 r1, bool selected, bool gray) {
  const float r = std::min(ImGui::GetStyle().ChildRounding, Em(7.0f));
  const ImVec2 a(r0.x, r0.y + 1.0f), b(r1.x, r1.y - 1.0f);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (selected) dl->AddRectFilled(a, b, gray ? ImGui::GetColorU32(ImVec4(0.62f, 0.64f, 0.68f, 0.40f)) : ImGui::GetColorU32(ImGuiCol_Header), r);
  if (ImGui::IsItemHovered())
    dl->AddRectFilled(a, b, selected ? ImGui::GetColorU32(ImGuiCol_Text, 0.05f) : ImGui::GetColorU32(ImGuiCol_HeaderHovered), r);
}
static bool SceneRowHit(const char* id) {
  const ImVec4 none(0.0f, 0.0f, 0.0f, 0.0f);
  ImGui::PushStyleColor(ImGuiCol_Header, none); ImGui::PushStyleColor(ImGuiCol_HeaderHovered, none); ImGui::PushStyleColor(ImGuiCol_HeaderActive, none);
  const bool hit = ImGui::Selectable(id, false, ImGuiSelectableFlags_SpanAvailWidth, ImVec2(0.0f, SceneRowH()));
  ImGui::PopStyleColor(3);
  return hit;
}
static void SceneChevron(ImDrawList* dl, ImVec2 c, bool open, ImU32 col) {
  const float e = Em(3.5f);
  if (open) { dl->PathLineTo(ImVec2(c.x - e, c.y - e * 0.5f)); dl->PathLineTo(ImVec2(c.x, c.y + e * 0.5f)); dl->PathLineTo(ImVec2(c.x + e, c.y - e * 0.5f)); }
  else      { dl->PathLineTo(ImVec2(c.x - e * 0.5f, c.y - e)); dl->PathLineTo(ImVec2(c.x + e * 0.5f, c.y)); dl->PathLineTo(ImVec2(c.x - e * 0.5f, c.y + e)); }
  dl->PathStroke(col, 0, std::max(1.0f, Em(1.4f)));
}
static float SceneRowFont() { return std::floor(ImGui::GetFontSize() * 1.15f); }

// Names in the order a reader expects: capitals count as small letters and a
// number by its value, so NGC 238 comes before NGC 1265.
static int NameOrder(const std::string& a, const std::string& b) {
  size_t i = 0, j = 0;
  auto digit = [](char c) { return c >= '0' && c <= '9'; };
  while (i < a.size() && j < b.size()) {
    if (digit(a[i]) && digit(b[j])) {
      while (i < a.size() && a[i] == '0') ++i;
      while (j < b.size() && b[j] == '0') ++j;
      size_t ie = i, je = j;
      while (ie < a.size() && digit(a[ie])) ++ie;
      while (je < b.size() && digit(b[je])) ++je;
      if (ie - i != je - j) return ie - i < je - j ? -1 : 1;
      for (; i < ie; ++i, ++j) if (a[i] != b[j]) return a[i] < b[j] ? -1 : 1;
      continue;
    }
    const int x = std::tolower((unsigned char)a[i]), y = std::tolower((unsigned char)b[j]);
    if (x != y) return x < y ? -1 : 1;
    ++i; ++j;
  }
  return a.size() - i < b.size() - j ? -1 : a.size() - i > b.size() - j ? 1 : 0;
}

// fold: -1 a plain row, else a row that opens (0 shut, 1 open); onFold says that
// the click was on its arrow.
static bool SceneRow(const char* id, bool selected, KindRGBf dot, const char* name, const char* detail, bool frame = false,
                     int fold = -1, bool* onFold = nullptr) {
  const bool clicked = SceneRowHit(id);
  if (selected && SceneScrollWanted()) ImGui::SetScrollHereY(0.5f);
  const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
  SceneRowBack(r0, r1, selected, gSceneRowGray);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float cy = std::floor((r0.y + r1.y) * 0.5f), dotR = Em(4.5f), nameF = SceneRowFont();
  float x = r0.x;
  if (fold >= 0) {
    const bool over = ImGui::IsItemHovered() && ImGui::GetIO().MousePos.x < r0.x + SceneFoldW() + Em(6.0f);
    SceneChevron(dl, ImVec2(r0.x + Em(13.0f), cy), fold == 1, ImGui::GetColorU32(over ? ImGuiCol_Text : ImGuiCol_TextDisabled));
    if (onFold) *onFold = clicked && over;
    x += SceneFoldW();
  }
  dl->AddCircleFilled(ImVec2(x + SceneDotX(), cy), dotR,
                      ImGui::GetColorU32(IM_COL32((int)(dot.r * 255), (int)(dot.g * 255), (int)(dot.b * 255), 255)), 16);
  float textX = x + SceneNameX();
  if (frame) { FrameDot(dl, ImVec2(textX + dotR, cy), dotR); textX += dotR * 2.0f + Em(6); }
  const float right = r1.x - gSceneRowRight;
  float nameEnd = right;
  if (detail && *detail) {
    const float dx = std::floor(right - ImGui::CalcTextSize(detail).x);
    dl->AddText(ImVec2(dx, std::floor(cy - ImGui::GetTextLineHeight() * 0.5f)), ImGui::GetColorU32(ImGuiCol_TextDisabled), detail);
    nameEnd = dx - Em(12);
  }
  // A name too long for its place ends in dots.
  nameEnd = std::max(textX, nameEnd);
  const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(nameF, FLT_MAX, 0.0f, name);
  const ImVec2 at(textX, std::floor(cy - nameF * 0.5f));
  if (ts.x <= nameEnd - textX) dl->AddText(ImGui::GetFont(), nameF, at, ImGui::GetColorU32(ImGuiCol_Text), name);
  else {
    const char* rest = name; const float dots = ImGui::GetFont()->CalcTextSizeA(nameF, FLT_MAX, 0.0f, "...").x;
    const ImVec2 cutAt = ImGui::GetFont()->CalcTextSizeA(nameF, std::max(nameEnd - textX - dots, 1.0f), 0.0f, name, nullptr, &rest);
    dl->AddText(ImGui::GetFont(), nameF, at, ImGui::GetColorU32(ImGuiCol_Text), name, rest);
    dl->AddText(ImGui::GetFont(), nameF, ImVec2(at.x + cutAt.x, at.y), ImGui::GetColorU32(ImGuiCol_Text), "...");
  }
  return clicked;
}

// The small picture in front of a group of a galaxy's contents.
enum SceneGroupIcon { kGrHoles, kGrStars, kGrNebulae, kGrSystems, kGrSpiral, kGrElliptical, kGrIrregular };
static void DrawGroupIcon(ImDrawList* dl, ImVec2 c, float r, int icon, ImU32 col) {
  const float w = std::max(1.0f, r * 0.17f), pi = IM_PI;
  switch (icon) {
    case kGrHoles:
      dl->AddCircle(c, r, col, 0, w);
      dl->AddCircleFilled(c, r * 0.62f, col);
      break;
    case kGrStars:
      dl->AddCircle(c, r * 0.45f, col, 0, w);
      for (int i = 0; i < 8; ++i) {
        const float a = (float)i * pi * 0.25f, x = std::cos(a), y = std::sin(a);
        dl->AddLine(ImVec2(c.x + x * r * 0.75f, c.y + y * r * 0.75f), ImVec2(c.x + x * r * 1.05f, c.y + y * r * 1.05f), col, w);
      }
      break;
    case kGrNebulae:
      dl->PathArcTo(ImVec2(c.x - r * 0.55f, c.y + r * 0.22f), r * 0.45f, pi * 0.5f, pi * 1.45f);
      dl->PathArcTo(ImVec2(c.x - r * 0.05f, c.y - r * 0.15f), r * 0.58f, pi * 1.08f, pi * 1.88f);
      dl->PathArcTo(ImVec2(c.x + r * 0.60f, c.y + r * 0.27f), r * 0.40f, -pi * 0.5f, pi * 0.5f);
      dl->PathStroke(col, ImDrawFlags_Closed, w);
      break;
    case kGrSystems:
      dl->AddCircle(c, r, col, 0, w);
      dl->AddEllipse(c, ImVec2(r * 0.45f, r), col, 0.0f, 0, w);
      dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), col, w);
      break;
    case kGrSpiral:
      dl->AddCircleFilled(c, r * 0.28f, col);
      for (int k = 0; k < 2; ++k) {
        for (int i = 0; i <= 12; ++i) {
          const float t = (float)i / 12.0f, a = (float)k * pi + t * pi * 1.1f, q = r * (0.35f + 0.70f * t);
          dl->PathLineTo(ImVec2(c.x + std::cos(a) * q, c.y + std::sin(a) * q));
        }
        dl->PathStroke(col, 0, w);
      }
      break;
    case kGrElliptical:
      dl->AddEllipse(c, ImVec2(r, r * 0.62f), col, -0.45f, 0, w);
      dl->AddCircleFilled(c, r * 0.22f, col);
      break;
    default: {
      static const float d[5][3] = {{-0.55f, -0.25f, 0.26f}, {0.10f, -0.60f, 0.18f}, {0.50f, -0.05f, 0.30f}, {-0.15f, 0.25f, 0.20f}, {0.20f, 0.70f, 0.16f}};
      for (const auto& q : d) dl->AddCircleFilled(ImVec2(c.x + q[0] * r, c.y + q[1] * r), q[2] * r, col);
    }
  }
}

// A row that opens and shuts what is under it. icon < 0: a dot of that colour.
static bool SceneGroupRow(const char* id, int icon, KindRGBf dot, const char* name, bool open) {
  const bool clicked = SceneRowHit(id);
  const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
  SceneRowBack(r0, r1, false, false);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float cy = std::floor((r0.y + r1.y) * 0.5f), nameF = SceneRowFont();
  const ImU32 soft = ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_Text : ImGuiCol_TextDisabled);
  const ImVec2 c(r0.x + SceneDotX(), cy);
  if (icon >= 0) DrawGroupIcon(dl, c, Em(7.0f), icon, soft);
  else           dl->AddCircleFilled(c, Em(4.5f), ImGui::GetColorU32(ImVec4(dot.r, dot.g, dot.b, 1.0f)), 16);
  const float ax = r1.x - gSceneRowRight - Em(4.0f);
  dl->PushClipRect(r0, ImVec2(ax - Em(10.0f), r1.y), true);
  dl->AddText(ImGui::GetFont(), nameF, ImVec2(r0.x + SceneNameX() + Em(2.0f), std::floor(cy - nameF * 0.5f)), ImGui::GetColorU32(ImGuiCol_Text), name);
  dl->PopClipRect();
  SceneChevron(dl, ImVec2(ax, cy), open, soft);
  return clicked;
}

// "20 000": a count with a thin space every three digits.
static std::string GroupedCount(long long n) {
  std::string d = std::to_string(n < 0 ? -n : n), out;
  for (size_t i = 0; i < d.size(); ++i) {
    if (i > 0 && (d.size() - i) % 3 == 0) out += ' ';
    out += d[i];
  }
  return (n < 0 ? "-" : "") + out;
}

static std::string BodyDetail(const PhysicsObject& o) {
  if (o.shaderType == ObjectType::Nebula)    return units::FormatDistanceAU((double)o.visualRadius);
  return "";
}

// The quick-menu actions for a generated body that is not loaded. It is fully
// described by the seed, so it can be gone to, brought here or deleted as it is.
const Renderer::UniSeedList* Renderer::UniSeedListFor(int cloudIdx) {
  const int f = ImGui::GetFrameCount();
  if (f != uniSeedFrame) {
    if (f - uniSeedFrame > 1 || uniSeedStamp != uniListStamp) { uniSeedCache.clear(); ++uniSeedGen; uniSeedStamp = uniListStamp; }
    uniSeedFrame = f; uniSeedBudget = 48;
  }
  auto it = uniSeedCache.find(cloudIdx);
  if (it == uniSeedCache.end()) {
    if (uniSeedBudget <= 0 || !uniListGalaxy) return nullptr;
    --uniSeedBudget;
    it = uniSeedCache.emplace(cloudIdx, UniSeedList{}).first;
    uniListGalaxy(cloudIdx, it->second.items, -1);
    for (const auto& u : it->second.items) {
      std::string l; l.reserve(u.name.size());
      for (char c : u.name) l += (char)std::tolower((unsigned char)c);
      it->second.lower.push_back(std::move(l));
    }
  }
  return &it->second;
}
void Renderer::UniNoteLoaded(const std::vector<PhysicsObject>& objects) {
  uniLoadedKeys.clear();
  for (const auto& o : objects)
    if (o.isUniverseSlot() && o.uniActive) uniLoadedKeys.insert(UniBodyId(o.uniRecord, o.uniGalaxy, o.uniContent));
}

void Renderer::GhostLocate(const UniListed& u) {
  float effR = u.radius * activeSizeExag();
  if (u.kind == 1) effR *= 2.6f;
  LocateCameraOn(u.origin, u.offset, std::max(effR, 1e-9f));
  ghostSel = u; ghostSelActive = true; selectedIdx = -1; highlightMode = 0; focusInspectorNext = true;
}
void Renderer::GhostBring(UniListed u) {
  float effR = u.radius * activeSizeExag();
  if (u.kind == 1) effR *= 2.6f;
  effR = std::max(effR, 1e-9f);
  u.origin = dvec3{gCamAnchor[0], gCamAnchor[1], gCamAnchor[2]};
  u.offset = CameraFramingPosition(effR);
  if (uniEdit) uniEdit(u, 0, u.origin, u.offset);
  ++uniListStamp;
  ClampNearPlaneFor(effR);
  ghostSel = u; ghostSelActive = true; selectedIdx = -1; highlightMode = 0; focusInspectorNext = true;
}
void Renderer::GhostDelete(const UniListed& u) {
  if (uniEdit) uniEdit(u, 1, u.origin, u.offset);
  ++uniListStamp;
  if (ghostSelActive && ghostSel.rec == u.rec && ghostSel.gal == u.gal && ghostSel.key == u.key) ghostSelActive = false;
}

void Renderer::DrawSceneHierarchy(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds, const SceneCallbacks& /*cb*/) {
  ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
  BeginPanel(kPanScene, "Scene", flags);
  // Anchor rect for the hover quick-menu ("right next to the hierarchy list").
  { ImVec2 sp = ImGui::GetWindowPos(), ss = ImGui::GetWindowSize();
    scenePanelPos[0] = sp.x; scenePanelPos[1] = sp.y;
    scenePanelSize[0] = ss.x; scenePanelSize[1] = ss.y; }

  // One large search box, and a plus to add things. Type and the list narrows to
  // the names that contain it; k puts the cursor here, Esc clears it.
  const float pad = Em(11.0f), lens = Em(5.0f), gapX = SceneGap(), big = ImGui::GetStyle().FontSizeBase * 1.15f;
  char hint[96]; snprintf(hint, sizeof(hint), "Search %s  [k]", projectNameBuf);
  ImGui::PushFont(nullptr, big);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, themeModern ? pad : ImGui::GetStyle().FrameRounding);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pad * 2.0f + lens * 2.0f, pad));
  const float boxH = ImGui::GetFrameHeight();
  if (sceneSearchFocus) { ImGui::SetKeyboardFocusHere(); sceneSearchFocus = false; }
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - boxH - gapX);
  ImGui::InputTextWithHint("##scenesearch", hint, sceneQuery, sizeof(sceneQuery));
  sceneSearchActive = ImGui::IsItemActive();
  const bool searchLeft = ImGui::IsItemDeactivated();
  {
    const ImVec2 a = ImGui::GetItemRectMin(), c(a.x + pad + lens, a.y + boxH * 0.5f - 1.0f);
    const ImU32 col = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    ImGui::GetWindowDrawList()->AddCircle(c, lens, col, 20, 1.5f);
    ImGui::GetWindowDrawList()->AddLine(ImVec2(c.x + lens * 0.72f, c.y + lens * 0.72f), ImVec2(c.x + lens * 1.6f, c.y + lens * 1.6f), col, 1.5f);
  }
  ImGui::SameLine(0.0f, gapX);
  if (ImGui::Button("##spawnnew", ImVec2(boxH, boxH))) { showSpawnPopup = !showSpawnPopup; spawnPage = 0; }
  {
    const ImVec2 a = ImGui::GetItemRectMin(), c(std::floor(a.x + boxH * 0.5f), std::floor(a.y + boxH * 0.5f));
    const ImU32 col = ImGui::GetColorU32(ImGuiCol_Text);
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(c.x - lens, c.y - 1.0f), ImVec2(c.x + lens, c.y + 1.0f), col);
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(c.x - 1.0f, c.y - lens), ImVec2(c.x + 1.0f, c.y + lens), col);
  }
  ImGui::PopStyleVar(2);
  ImGui::PopFont();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Spawn new: a universe, an object, a cloud or a camera");
  if (const ImGuiWindow* w = ImGui::GetCurrentWindow(); !w->SkipItems)
    sceneBoxH = std::ceil(ImGui::GetItemRectMax().y + ImGui::GetStyle().WindowPadding.y + 1.0f - w->RootWindowDockTree->Pos.y);

  // Left alone it is only that box. The rest comes out under it.
  scenePopup = false;
  if (sceneOpenT <= 0.0f) { sceneWasShut = true; ImGui::End(); return; }
  const float shown = sceneOpenT * sceneOpenT;
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * shown);
  // As in exploration's search: the arrows move a cursor through what is
  // listed, the list follows it, and Enter selects it.
  const bool searchKeys  = sceneSearchActive || searchLeft;
  const bool searchEnter = searchKeys && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter));
  static std::vector<int> rowIds; rowIds.clear();          // every row drawn this frame, top to bottom
  const int selAtStart = selectedIdx;
  static std::vector<std::pair<int, UniListed>> ghostRows; ghostRows.clear();   // the not-loaded ones among them, by row id
  // Called straight after a row: remembers it, and keeps the cursor's row in view.
  auto noteRow = [&](int id) {
    rowIds.push_back(id);
    if (sceneQuery[0] == '\0' || id != sceneCursor) return;
    if (sceneCursorScroll) { ImGui::SetScrollHereY(0.5f); sceneCursorScroll = false; }
  };
  std::string sceneQ;
  for (const char* c = sceneQuery; *c; ++c) sceneQ += (char)std::tolower((unsigned char)*c);
  while (!sceneQ.empty() && sceneQ.back() == ' ') sceneQ.pop_back();
  sceneQ.erase(0, sceneQ.find_first_not_of(' ') == std::string::npos ? sceneQ.size() : sceneQ.find_first_not_of(' '));
  const bool searching = !sceneQ.empty();
  auto nameOk = [&](const std::string& name) {
    if (!searching) return true;
    std::string l; l.reserve(name.size());
    for (char c : name) l += (char)std::tolower((unsigned char)c);
    return l.find(sceneQ) != std::string::npos;
  };
  // While searching, the row highlight shows the cursor, as in exploration's
  // search; otherwise it shows the selection.
  gSceneRowGray = searching;
  auto rowLit = [&](int id, bool sel) { return searching ? id == sceneCursor : sel; };
  auto cloudLabel = [&](int i) { return clouds[i]->name.empty() ? "Cloud " + std::to_string(i) : clouds[i]->name; };

  // Show and sort apply to the whole list, and stay put with Spawn New while
  // the list scrolls under them.
  static const char* kFilter[] = { "everything", "galaxies", "black holes",
                                   "stars", "planets", "nebulae" };
  static const char* kSort[]   = { "nearest", "kind", "name", "size" };
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y + gapX);
  {
    const float all = ImGui::GetContentRegionAvail().x, half = std::floor((all - gapX) * 0.5f);
    auto pick = [&](const char* id, const char* what, int& mode, const char* const* names, int n) {
      char now[48]; snprintf(now, sizeof(now), "%s %s", what, names[mode]);
      ImGui::SetNextItemWidth(&mode == &uniSortMode ? all - half - gapX : half);
      ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Em(12.0f), Em(8.0f)));
      ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, themeModern ? Em(9.0f) : ImGui::GetStyle().FrameRounding);
      const bool open = ImGui::BeginCombo(id, now, ImGuiComboFlags_NoArrowButton);
      ImGui::PopStyleVar(2);
      if (!open) {
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        SceneChevron(ImGui::GetWindowDrawList(), ImVec2(b.x - Em(15.0f), std::floor((a.y + b.y) * 0.5f)), true,
                     ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_Text : ImGuiCol_TextDisabled));
        return;
      }
      for (int i = 0; i < n; ++i) if (ui::Option(names[i], mode == i)) mode = i;
      ui::EndCombo();
    };
    uniFilterMode = std::clamp(uniFilterMode, 0, IM_ARRAYSIZE(kFilter) - 1);
    uniSortMode   = std::clamp(uniSortMode, 0, IM_ARRAYSIZE(kSort) - 1);
    pick("##unifilter", "Show", uniFilterMode, kFilter, IM_ARRAYSIZE(kFilter));
    ImGui::SameLine(0.0f, gapX);
    pick("##unisort", "Sort", uniSortMode, kSort, IM_ARRAYSIZE(kSort));
  }

  auto camDist2 = [&](const dvec3& p, const dvec3& off) {
    const double x = (p.x - gCamAnchor[0]) + cameraTranslate[0] + off.x;
    const double y = (p.y - gCamAnchor[1]) + cameraTranslate[1] + off.y;
    const double z = (p.z - gCamAnchor[2]) + cameraTranslate[2] + off.z;
    return x*x + y*y + z*z;
  };
  auto bodyKind = [&](const PhysicsObject& o) {          // 1 hole, 2 star, 3 planet, 4 nebula
    switch (o.shaderType) {
      case ObjectType::BlackHole: return 1;
      case ObjectType::Star:      return 2;
      case ObjectType::Nebula:    return 4;
      default:                    return 3;
    }
  };
  auto passes = [&](int kind) { return uniFilterMode == 0 || (uniFilterMode - 1) == kind; };
  // More rows than fit: a line under them says how many.
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y + gapX);
  const float inset = SceneInset(), pitch = SceneRowH() + kSceneRowGap;
  const float listTop = ImGui::GetCursorScreenPos().y + inset - ImGui::GetCurrentWindow()->RootWindowDockTree->Pos.y;
  const bool  alone = floatPanels[tabPanel[0]].node && std::count(std::begin(tabPanel), std::end(tabPanel), tabPanel[0]) == 1;
  const float tallest = PanelsFloat() && alone && sceneFullH > 0.0f ? sceneFullH : ImGui::GetCurrentWindow()->RootWindowDockTree->Size.y;
  const float moreH = sceneNeedH > tallest + 1.0f ? std::floor(Em(28.0f)) : 0.0f;
  sceneRowPitch = pitch;
  sceneAround = std::ceil(listTop + std::floor(Em(28.0f)) + ImGui::GetStyle().WindowPadding.y + 1.0f);
  // One surface for the rows, the scroll bar over their right end and that line.
  const ImVec2 sf0 = ImGui::GetCursorScreenPos(), sfs = ImGui::GetContentRegionAvail();
  ImGui::GetWindowDrawList()->AddRectFilled(sf0, ImVec2(sf0.x + sfs.x, sf0.y + sfs.y), ImGui::GetColorU32(ImGuiCol_ChildBg),
                                            themeModern ? Em(11.0f) : ImGui::GetStyle().ChildRounding);
  ImGui::SetCursorScreenPos(ImVec2(sf0.x + inset, sf0.y + inset));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::BeginChild("##scenelist", ImVec2(sfs.x - 2.0f * inset, std::max(sfs.y - inset - (moreH > 0.0f ? moreH : inset), 1.0f)), 0,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleColor();
  ImGuiWindow* listWin = ImGui::GetCurrentWindow();
  // The scroll bar, taken before the rows so that the mouse on it is not on them.
  const float barW = Em(10.0f), barX = listWin->Pos.x + listWin->Size.x - barW - 1.0f;
  const bool  barOn = moreH > 0.0f && listWin->Size.y > 4.0f * barW;
  static float barHeld = 0.0f;                               // where on the handle it was taken
  bool barDown = false, barHot = false;
  const float barH = listWin->Size.y, barGrab = std::min(barH, std::max(Em(44.0f), barH * barH / (barH + listWin->ScrollMax.y))), barRoom = std::max(barH - barGrab, 1.0f);
  gSceneRowRight = barOn ? barW + Em(8.0f) : Em(12.0f);
  if (barOn) {
    const ImVec2 at = listWin->DC.CursorPos, most = listWin->DC.CursorMaxPos, ideal = listWin->DC.IdealMaxPos;
    ImGui::SetCursorScreenPos(ImVec2(barX - Em(3.0f), listWin->Pos.y));
    ImGui::InvisibleButton("##scenebar", ImVec2(barW + Em(3.0f), barH));
    barDown = ImGui::IsItemActive(); barHot = barDown || ImGui::IsItemHovered();
    const float y = listWin->ScrollMax.y > 0.0f ? std::clamp(listWin->Scroll.y / listWin->ScrollMax.y, 0.0f, 1.0f) * barRoom : 0.0f;
    const float m = ImGui::GetIO().MousePos.y - listWin->Pos.y;
    if (ImGui::IsItemActivated()) barHeld = m >= y && m <= y + barGrab ? m - y : barGrab * 0.5f;      // beside the handle: it comes to the mouse
    ImGui::SetCursorScreenPos(at);
    listWin->DC.CursorMaxPos = most; listWin->DC.IdealMaxPos = ideal; listWin->DC.IsSetPos = false;
    if (barDown) ImGui::SetScrollY(std::clamp(m - barHeld, 0.0f, barRoom) / barRoom * listWin->ScrollMax.y);
  }
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, kSceneRowGap));
  {
    // The wheel pushes the list, and it runs on and comes to rest by itself.
    static double at = 0.0, speed = 0.0;                     // pixels, pixels a second
    static int shownAs = -1;
    constexpr double kSlow = 5.0;                            // speed falls by e in a fifth of a second
    const int as = uniFilterMode * 16 + uniSortMode;
    if (sceneWasShut || as != shownAs) {                     // it opens at the top, and another order starts there
      sceneWasShut = false; shownAs = as;
      at = speed = 0.0; ImGui::SetScrollY(0.0f);
    } else {
      const ImGuiIO& io = ImGui::GetIO();
      const double now = ImGui::GetScrollY(), end = ImGui::GetScrollMaxY(), dt = std::min(io.DeltaTime, 0.05f);
      if (std::fabs(now - at) > 1.5) { at = now; speed = 0.0; }      // something else moved it
      const bool over = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
      if (barDown || (over && ImGui::IsMouseClicked(0))) speed = 0.0;
      if (over && io.MouseWheel != 0.0f && !io.KeyCtrl) {
        const double push = -(double)io.MouseWheel * SceneRowH() * 2.5 * kSlow;      // two and a half rows a notch
        if (push * speed < 0.0) speed = 0.0;
        speed += push;
      }
      if (speed != 0.0) {
        const double keep = std::exp(-kSlow * dt);
        at += speed * (1.0 - keep) / kSlow;
        speed *= keep;
        if (at <= 0.0 || at >= end || std::fabs(speed) < 4.0) { at = std::clamp(at, 0.0, std::max(end, 0.0)); speed = 0.0; }
        ImGui::SetScrollY((float)at);
      }
    }
  }

  // ── Universe node ──────────────────────────────────────────────────────────
  // Galaxies generated by a universe are its CHILDREN, not loose top-level
  // objects. The node owns the generation settings; anything not generated by
  // it stays outside and is unaffected (see docs/universe.md).
  int universeCount = 0;
  for (const auto& cl : clouds) if (cl && cl->universeMember) ++universeCount;
  static bool uniGrouped = false;
  static double ghostHoverSeen = -1.0;                       // when a row that is not loaded was last under the mouse
  static std::unordered_set<int> openGal;                    // clouds whose contents are shown under them, in groups
  static std::unordered_set<uint64_t> openGroup;             // which of those groups are open
  // Picking a galaxy opens it, and shuts the one opened by the pick before.
  {
    static int lastPick = -1, byPick = -1;
    if (selectedIdx != lastPick) {
      lastPick = selectedIdx;
      const int c = selectedIdx <= -2 && selectedIdx > -kCameraSelBase ? -(selectedIdx + 2) : -1;
      if (c >= 0) {
        if (byPick >= 0 && byPick != c) openGal.erase(byPick);
        byPick = openGal.insert(c).second || byPick == c ? c : -1;
      }
    }
    if (selectedIdx == -1 && !ghostSelActive && !universeSelected) {      // nothing selected: as it was
      if (byPick >= 0) { openGal.erase(byPick); byPick = -1; }
      uniGrouped = false;
    }
  }
  static bool universeShut = false;                          // folded, its galaxies are not listed
  bool universeOpen = searching || !universeShut;            // (a search looks inside it too)
  auto universeRow = [&]() {
    if (SceneScrollWanted() &&
        ((selectedIdx >= 0 && selectedIdx < (int)physicsObjects.size() && physicsObjects[selectedIdx].isUniverseSlot()) ||
         (selectedIdx <= -2 && selectedIdx > -kCameraSelBase && -(selectedIdx + 2) < (int)clouds.size() &&
          clouds[-(selectedIdx + 2)] && clouds[-(selectedIdx + 2)]->universeMember)))
      universeShut = false;                                  // what was clicked is in here
    if (selectedIdx != -1 || ghostSelActive) universeSelected = false;
    bool onFold = false;
    const bool hit = SceneRow("##universeNode", universeSelected && !searching, KindRGB(kAkGalaxy), "Universe",
                              (GroupedCount(universeCount) + " galaxies").c_str(), false, searching || !universeShut ? 1 : 0, &onFold);
    if (onFold) universeShut = !universeShut;
    universeOpen = searching || !universeShut;
    // The arrow folds it; the row itself selects it, and its settings are in the inspector.
    if (hit && !onFold) {
      uniGrouped = !(uniGrouped && universeSelected);      // picked, its galaxies stand in groups; picked again, in the list
      universeSelected = uniGrouped; selectedIdx = -1; ghostSelActive = false; highlightMode = 0; focusInspectorNext = uniGrouped;
      if (uniGrouped && universeLoadForm) universeLoadForm(universeForm);
    }
    // Drop a cloud row here to make it a universe member. Membership is a tag,
    // not a transform parent (the universe IS the coordinate space), so joining
    // never moves the object.
    if (ImGui::BeginDragDropTarget()) {
      if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("SPACE_CLOUD_IDX")) {
        int di = *(const int*)pl->Data;
        if (di >= 0 && di < (int)clouds.size() && clouds[di])
          clouds[di]->universeMember = true;
      }
      ImGui::EndDragDropTarget();
    }
  };

  // What a row says at its right end: what the list is sorted by, or else what it is.
  auto sortDetail = [&](double d2, double radius, const std::string& other) {
    return uniSortMode == 0 ? units::FormatDistanceAU(std::sqrt(d2)) : uniSortMode == 3 && radius > 0.0 ? units::FormatDistanceAU(radius) : other;
  };
  auto cloudSize = [&](int i) {
    if (clouds[i]->renderedObject.isGalaxy) return (double)clouds[i]->renderedObject.galaxyDesc.radius;
    dvec3 c; double r = 1.0; clouds[i]->boundsEstimate(c, r); return r;
  };
  auto bodySize = [&](const PhysicsObject& o) { return (double)std::max(o.visualRadius, o.shaderType == ObjectType::BlackHole ? o.schwarzschildRadius : 0.0f); };
  // To the surface: beside a giant planet, the giant comes before its moons.
  auto bodyDist2 = [&](const PhysicsObject& o) {
    const double d2 = camDist2(o.data.position, o.localOffset);
    if (o.shaderType == ObjectType::Nebula) return d2;
    const double d = std::max(std::sqrt(d2) - (double)o.visualRadius, 0.0);
    return d * d;
  };
  auto bodyDetail = [&](const PhysicsObject& o) { return sortDetail(bodyDist2(o), bodySize(o), BodyDetail(o)); };

  // Cloud entries. Where a row stands is DISPLAY only, the clouds vector is
  // never reordered (selection sentinels -(2+i) index into it).
  auto drawCloudRow = [&](int i, int fold) {             // fold as in SceneRow
    const bool inUniverse = clouds[i]->universeMember;
    int sentinel = -(2 + i);
    bool cloudSel = (selectedIdx == sentinel);
    // A galaxy reports the stars it HAS, not the LOD stand-in currently built.
    // The built count changes as you fly around; that is a rendering detail and
    // watching it jump is noise, not information.
    const RenderedObject& cro = clouds[i]->renderedObject;
    int shownCount = cro.isGalaxy ? cro.galaxyFullStars : clouds[i]->particleCount();
    char cloudId[32];   snprintf(cloudId, sizeof(cloudId), "##cloud%d", i);
    char cloudName[96];
    if (!clouds[i]->name.empty()) snprintf(cloudName, sizeof(cloudName), "%s", clouds[i]->name.c_str());
    else                          snprintf(cloudName, sizeof(cloudName), "Cloud %d", i);
    const std::string cloudDetail = sortDetail(camDist2(clouds[i]->position, dvec3{0,0,0}), uniSortMode == 3 ? cloudSize(i) : 0.0,
                                               GroupedCount(shownCount) + (cro.isGalaxy ? " stars" : " particles"));
    bool onFold = false;
    const bool hit = SceneRow(cloudId, rowLit(sentinel, cloudSel), KindRGB(cro.isGalaxy ? kAkGalaxy : kAkCloud), cloudName, cloudDetail.c_str(),
                              IsFrame(sentinel), fold, &onFold);
    if (onFold) { if (!openGal.erase(i)) openGal.insert(i); }
    else if (hit) {
      selectedIdx   = cloudSel ? -1 : sentinel;
      if (cloudSel) openGal.erase(i); else focusInspectorNext = true;
      highlightMode = 0;
    }
    if (cloudSel && openGal.count(i) && SceneScrollWanted()) ImGui::SetScrollHereY(0.15f);      // room for what is under it
    noteRow(sentinel);
    if (ImGui::IsItemHovered()) {
      if (hoverIdx != sentinel) { hoverIdx = sentinel; hoverStartTime = ImGui::GetTime(); }
      hoverLastSeen = ImGui::GetTime();
      hoverRowY     = ImGui::GetItemRectMin().y;
    }
    if (ImGui::BeginDragDropSource()) {
      ImGui::SetDragDropPayload("SPACE_CLOUD_IDX", &i, sizeof(int));
      if (!clouds[i]->name.empty()) ImGui::TextUnformatted(clouds[i]->name.c_str());
      else                          ImGui::Text("Cloud %d", i);
      ImGui::EndDragDropSource();
    }
    // Every row is a drop target: dropping among universe members JOINS,
    // dropping among loose clouds LEAVES — dragging "in between" works the way
    // it reads. The [U] node itself and empty space below also accept drops.
    if (ImGui::BeginDragDropTarget()) {
      if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("SPACE_CLOUD_IDX")) {
        int di = *(const int*)pl->Data;
        if (di >= 0 && di < (int)clouds.size() && clouds[di])
          clouds[di]->universeMember = inUniverse;
      }
      ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopupContextItem()) {
      if (inUniverse) {
        if (ImGui::MenuItem("Remove from Universe")) clouds[i]->universeMember = false;
      } else if (universeCount > 0) {
        if (ImGui::MenuItem("Add to Universe"))      clouds[i]->universeMember = true;
      }
      ImGui::EndPopup();
    }
  };
  {
    // ONE list in one order: the user's own things, cameras, galaxies and what
    // is in the galaxy the camera is in. An opened galaxy also has its contents
    // under it, by kind, each kind in the same order.
    enum { kRowGalaxy, kRowCloud, kRowCamera, kRowObject, kRowBody };
    struct Entry { int type, idx; double key, d2; const std::string* name; };
    static std::vector<int> rows; rows.clear();       // the universe's galaxies, as indices of clouds
    static std::vector<Entry> order; order.clear();
    static std::unordered_map<uint64_t, int> rowOfGal; rowOfGal.clear();   // (record, galaxy) -> its row
    static const std::string kNoName = "Cloud";
    const bool bodiesOnly = (uniFilterMode >= 2);
    // Galaxies last among the kinds: there are thousands of them.
    auto kindRank = [](int kind) { return kind == 3 ? 0 : kind == 2 ? 1 : kind == 1 ? 2 : 3; };
    auto add = [&](int type, int idx, double d2, double size, int rank, const std::string& name) {
      order.push_back({type, idx, uniSortMode == 1 ? (double)rank : uniSortMode == 3 ? -size : 0.0, d2, &name});
    };
    auto before = [&](const Entry& a, const Entry& b) {
      if (uniSortMode == 2) {
        if (const int c = NameOrder(*a.name, *b.name)) return c < 0;
      } else if (a.key != b.key) return a.key < b.key;
      return a.d2 < b.d2;
    };
    for (int i = 0; i < (int)clouds.size(); i++) {
      if (!clouds[i]) continue;
      const std::string& nm = clouds[i]->name.empty() ? kNoName : clouds[i]->name;
      const double d2 = camDist2(clouds[i]->position, dvec3{0,0,0}), size = uniSortMode == 3 ? cloudSize(i) : 0.0;
      if (clouds[i]->universeMember) {
        rowOfGal.emplace(((uint64_t)(uint32_t)clouds[i]->uniRecord << 32) | (uint32_t)clouds[i]->uniIndex, (int)rows.size());
        add(kRowGalaxy, (int)rows.size(), d2, size, 5, nm);
        rows.push_back(i);
      } else if (!bodiesOnly && nameOk(cloudLabel(i))) add(kRowCloud, i, d2, size, 5, nm);
    }
    for (int i = 0; i < (int)sceneCameras.size() && uniFilterMode == 0; i++)
      if (nameOk(sceneCameras[i].name)) add(kRowCamera, i, camDist2(sceneCameras[i].position, dvec3{0,0,0}), 0.0, 4, sceneCameras[i].name);
    for (int i = 0; i < (int)physicsObjects.size(); i++) {
      const PhysicsObject& o = physicsObjects[i];
      if (o.isUniverseSlot() && !o.uniActive) continue;
      if (!passes(bodyKind(o)) || !nameOk(o.name)) continue;
      int type = kRowObject;
      if (o.isUniverseSlot()) {
        const auto it = rowOfGal.find(((uint64_t)(uint32_t)o.uniRecord << 32) | (uint32_t)o.uniGalaxy);
        if (it == rowOfGal.end()) continue;
        const CloudObject& gc = *clouds[rows[(size_t)it->second]];
        const double R = gc.renderedObject.galaxyDesc.radius;
        if (!searching && !bodiesOnly && camDist2(gc.position, dvec3{0,0,0}) > R * R) continue;      // in a galaxy far from here
        type = kRowBody;
      }
      add(type, i, bodyDist2(o), bodySize(o), kindRank(bodyKind(o)), o.name);
    }
    std::stable_sort(order.begin(), order.end(), before);

    auto objectRow = [&](int i) {
      auto& obj = physicsObjects[i];
      char label[32];
      snprintf(label, sizeof(label), "##o%d", i);
      bool sel = (selectedIdx == i);
      if (SceneRow(label, rowLit(i, sel), BodyRGB(obj), obj.name.c_str(), bodyDetail(obj).c_str(), IsFrame(i))) {
        selectedIdx   = sel ? -1 : i;
        if (!sel) focusInspectorNext = true;
        highlightMode = 0;
      }
      noteRow(i);
      if (ImGui::IsItemHovered()) {
        ghostHoverSeen = -1.0;
        if (hoverIdx != i) { hoverIdx = i; hoverStartTime = ImGui::GetTime(); }
        hoverLastSeen = ImGui::GetTime();
        hoverRowY     = ImGui::GetItemRectMin().y;
      }
    };
    auto cameraRow = [&](int i) {
      int sentinel = CameraSentinel(i);
      bool camSel = (selectedIdx == sentinel);
      char camId[32];
      snprintf(camId, sizeof(camId), "##scam%d", i);
      const std::string detail = sortDetail(camDist2(sceneCameras[i].position, dvec3{0,0,0}), 0.0, "camera");
      if (SceneRow(camId, rowLit(sentinel, camSel), KindRGBf{0.85f, 0.85f, 0.85f}, sceneCameras[i].name.c_str(), detail.c_str())) {
        selectedIdx   = camSel ? -1 : sentinel;
        if (!camSel) focusInspectorNext = true;
        highlightMode = 0;
      }
      noteRow(sentinel);
    };

    auto bodyRow = [&](int i) {
      const PhysicsObject& o = physicsObjects[i];
      char lbl[32];
      snprintf(lbl, sizeof(lbl), "##ub%d", i);
      if (SceneRow(lbl, rowLit(i, selectedIdx == i), BodyRGB(o), o.name.c_str(), bodyDetail(o).c_str(), IsFrame(i))) {
        selectedIdx = i; focusInspectorNext = true;
      }
      noteRow(i);
      if (ImGui::IsItemHovered()) {
        ghostHoverSeen = -1.0;
        if (hoverIdx != i) { hoverIdx = i; hoverStartTime = ImGui::GetTime(); }
        hoverLastSeen = ImGui::GetTime();
        hoverRowY     = ImGui::GetItemRectMin().y;
        ImGui::SetTooltip("%s\n%s away", o.name.c_str(),
            units::FormatDistanceAU(std::sqrt(camDist2(o.data.position, o.localOffset))).c_str());
      }
    };

    // Bodies that are not loaded: a galaxy's notable contents when it is
    // unfolded, and anything named when it is searched for. Dim rows; choosing
    // one shows what is known of it in the inspector.
    static std::vector<UniListed> named; named.clear();
    static UniListed ghostHover; static double ghostHoverStart = 0.0; static float ghostHoverY = 0.0f;
    // A number in the search is a star's number: "planet 7421c" lists star
    // 7421's system in the galaxies searched, though nothing offers it yet.
    int qGal = -1, qStar = -1;
    if (searching) ParseUniQuery(sceneQuery, qGal, qStar);
    constexpr int kGalaxiesSearched = 32;      // nearest in the list's order, plus any that are unfolded
    int rowN = 0;
    static std::vector<UniListed> ghostsHere;
    if (searching) UniNoteLoaded(physicsObjects);
    if (searching && uniListNamed) uniListNamed(named);
    auto ghostId = [](const UniListed& u) {
      const uint32_t h = (uint32_t)u.rec * 73856093u ^ (uint32_t)u.gal * 19349663u ^ (uint32_t)u.key * 83492791u;
      return (int)(0x40000000u | (h & 0x3FFFFFFFu));
    };
    auto ghostRow = [&](const UniListed& u) {
      const int id = ghostId(u);
      const bool sel = ghostSelActive && selectedIdx == -1 &&
                       ghostSel.rec == u.rec && ghostSel.gal == u.gal && ghostSel.key == u.key;
      char lbl[64];
      snprintf(lbl, sizeof(lbl), "##gh%d_%d_%d", u.rec, u.gal, u.key);
      ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
      const bool hit = SceneRow(lbl, rowLit(id, sel), KindRGBf{0.42f, 0.44f, 0.50f}, u.name.c_str(), sortDetail(camDist2(u.origin, u.offset), u.radius, "").c_str());
      ImGui::PopStyleColor();
      (void)hit;                                  // a click does not select what is not loaded: its menu and Enter do
      noteRow(id);
      ghostRows.push_back({id, u});
      if (ImGui::IsItemHovered()) {
        if (!(ghostHover.rec == u.rec && ghostHover.gal == u.gal && ghostHover.key == u.key)) ghostHoverStart = ImGui::GetTime();
        ghostHover = u; ghostHoverSeen = ImGui::GetTime(); ghostHoverY = ImGui::GetItemRectMin().y;
        hoverIdx = -1;                             // one menu at a time
      }
    };

    static std::vector<UniListed> listed;
    // The user's own bodies belong to the smallest of the user's own clouds they are in.
    static std::vector<int> homeOf, homeCount;
    homeOf.assign(physicsObjects.size(), -1); homeCount.assign(clouds.size(), 0);
    if (!searching && !bodiesOnly) {
      static std::vector<double> homeR; homeR.assign(physicsObjects.size(), 0.0);
      for (int k = 0; k < (int)clouds.size(); ++k) {
        if (!clouds[k] || clouds[k]->uniIndex >= 0 || clouds[k]->uniClusterGal >= 0) continue;
        dvec3 c; double r = 0.0; clouds[k]->boundsEstimate(c, r);
        for (int i = 0; i < (int)physicsObjects.size(); ++i) {
          const PhysicsObject& o = physicsObjects[i];
          if (o.isUniverseSlot() || (homeOf[i] >= 0 && homeR[i] <= r)) continue;
          const double x = o.data.position.x - c.x, y = o.data.position.y - c.y, z = o.data.position.z - c.z;
          if (x*x + y*y + z*z <= r * r) { homeOf[i] = k; homeR[i] = r; }
        }
      }
      for (int h : homeOf) if (h >= 0) ++homeCount[h];
    }
    auto groupKey = [](int ci, int group, int sub) { return ((uint64_t)(uint32_t)(ci + 1) << 40) | ((uint64_t)group << 32) | (uint32_t)(sub + 1); };
    auto groupOpen = [&](uint64_t key, int icon, KindRGBf dot, const char* name) {
      char id[40]; snprintf(id, sizeof(id), "##gr%llx", (unsigned long long)key);
      if (SceneGroupRow(id, icon, dot, name, openGroup.count(key) != 0) && !openGroup.erase(key)) openGroup.insert(key);
      return openGroup.count(key) != 0;
    };
    // What a cloud contains, by kind. A kind it has none of is not mentioned.
    auto contentGroups = [&](int ci) {
      struct Item { Entry e; int ghost, kind, sys; };        // e.idx = the object, or -1 and ghost = its place in `listed`
      static std::vector<Item> items; items.clear();
      const CloudObject& gc = *clouds[ci];
      auto sysOf = [](int key) { return key < kUniRecipeKeys ? -1 : (key - kUniRecipeKeys) / kUniOrbitsPerStar; };
      auto put = [&](int obj, int ghost, int kind, int sys, double d2, double size, const std::string& name) {
        items.push_back({{kRowBody, obj, uniSortMode == 3 ? -size : 0.0, d2, &name}, ghost, kind, sys});
      };
      listed.clear();
      if (gc.uniIndex >= 0) {
        for (int i = 0; i < (int)physicsObjects.size(); ++i) {
          const PhysicsObject& o = physicsObjects[i];
          if (o.isUniverseSlot() && o.uniActive && o.uniRecord == gc.uniRecord && o.uniGalaxy == gc.uniIndex)
            put(i, -1, bodyKind(o), sysOf(o.uniContent), bodyDist2(o), bodySize(o), o.name);
        }
        if (uniListGalaxy) uniListGalaxy(ci, listed, -1);
        for (int k = 0; k < (int)listed.size(); ++k) {
          const UniListed& u = listed[(size_t)k];
          if (u.obj < 0) put(-1, k, u.kind, sysOf(u.key), camDist2(u.origin, u.offset), u.radius, u.name);
        }
      } else {
        for (int i = 0; i < (int)physicsObjects.size(); ++i) {
          if (homeOf[i] != ci) continue;
          const PhysicsObject& o = physicsObjects[i];
          const int kind = bodyKind(o);
          int sys = kind == 4 ? -1 : i;
          if (kind == 3) {                                   // the sun it feels most, within half a light year
            double best = 0.0; sys = -1;
            for (int k = 0; k < (int)physicsObjects.size(); ++k) {
              const PhysicsObject& q = physicsObjects[k];
              if (homeOf[k] != ci || (bodyKind(q) != 1 && bodyKind(q) != 2)) continue;
              const double x = (o.data.position.x - q.data.position.x) + (o.localOffset.x - q.localOffset.x);
              const double y = (o.data.position.y - q.data.position.y) + (o.localOffset.y - q.localOffset.y);
              const double z = (o.data.position.z - q.data.position.z) + (o.localOffset.z - q.localOffset.z);
              const double d2 = x*x + y*y + z*z, pull = (double)q.data.mass / std::max(d2, 1e-12);
              if (d2 < 3.2e4 * 3.2e4 && pull > best) { best = pull; sys = k; }
            }
          }
          put(i, -1, kind, sys, bodyDist2(o), bodySize(o), o.name);
        }
      }
      std::stable_sort(items.begin(), items.end(), [&](const Item& a, const Item& b) { return before(a.e, b.e); });
      auto itemRow = [&](const Item& it) { if (it.e.idx >= 0) bodyRow(it.e.idx); else ghostRow(listed[(size_t)it.ghost]); };
      static const struct { int kind, icon; const char* name; } kGroups[] = {
        {1, kGrHoles, "Black holes"}, {2, kGrStars, "Stars"}, {4, kGrNebulae, "Nebulae"}, {3, kGrSystems, "Planetary systems"}};
      ImGui::PushID("contents"); ImGui::PushID(ci);
      ImGui::Indent(SceneFoldW());
      for (const auto& g : kGroups) {
        if (std::none_of(items.begin(), items.end(), [&](const Item& it) { return it.kind == g.kind; })) continue;
        if (!groupOpen(groupKey(ci, g.kind, -1), g.icon, {}, g.name)) continue;
        ImGui::Indent(SceneFoldW());
        if (g.kind != 3) {
          for (const Item& it : items) if (it.kind == g.kind) itemRow(it);
        } else {
          // A row for each sun that has planets, its planets and moons under it.
          static std::vector<int> done; done.clear();
          for (const Item& sun : items) {
            if (sun.sys < 0 || sun.kind == 3 || std::count(done.begin(), done.end(), sun.sys)) continue;
            if (std::none_of(items.begin(), items.end(), [&](const Item& it) { return it.kind == 3 && it.sys == sun.sys; })) continue;
            done.push_back(sun.sys);
            if (!groupOpen(groupKey(ci, 3, sun.sys), -1, KindRGB(sun.kind == 1 ? kAkHole : kAkStar), sun.e.name->c_str())) continue;
            ImGui::Indent(SceneFoldW());
            for (const Item& it : items) if (it.kind == 3 && it.sys == sun.sys) itemRow(it);
            ImGui::Unindent(SceneFoldW());
          }
          for (const Item& it : items)
            if (it.kind == 3 && !std::count(done.begin(), done.end(), it.sys)) itemRow(it);      // with no sun in the list
        }
        ImGui::Unindent(SceneFoldW());
      }
      ImGui::Unindent(SceneFoldW());
      ImGui::PopID(); ImGui::PopID();
    };
    auto galaxyRow = [&](int ci) {
      const CloudObject& gc = *clouds[ci];
      const bool grouped = !searching && !bodiesOnly;      // a search or a kind filter lists matches, not groups
      const bool galOpen = openGal.count(ci) != 0;
      // Not loaded, from the seed: what a search matches in the galaxies near
      // the top of the list.
      ghostsHere.clear();
      const bool seeded = uniListGalaxy && searching && (rowN < kGalaxiesSearched || gc.uniIndex + 1 == qGal);
      ++rowN;
      if (seeded) {
        uniListGalaxy(ci, listed, searching ? qStar : -1);
        for (const auto& u : listed) if (u.obj < 0 && passes(u.kind) && nameOk(u.name)) ghostsHere.push_back(u);
      } else if (searching && uniListGalaxy) {
        if (const UniSeedList* sl = UniSeedListFor(ci)) {
          for (size_t k = 0; k < sl->items.size(); ++k)
            if (passes(sl->items[k].kind) && sl->lower[k].find(sceneQ) != std::string::npos &&
                !uniLoadedKeys.count(UniBodyId(sl->items[k].rec, sl->items[k].gal, sl->items[k].key))) ghostsHere.push_back(sl->items[k]);
        } else {
          for (const auto& u : named)
            if (u.obj < 0 && u.rec == gc.uniRecord && u.gal == gc.uniIndex && passes(u.kind) && nameOk(u.name)) ghostsHere.push_back(u);
        }
      }
      const bool showGhosts = !ghostsHere.empty() && (galOpen || searching);
      if (ghostsHere.size() > 1)
        std::stable_sort(ghostsHere.begin(), ghostsHere.end(), [&](const UniListed& a, const UniListed& b) {
          if (uniSortMode == 2) return NameOrder(a.name, b.name) < 0;
          if (uniSortMode == 3 && a.radius != b.radius) return a.radius > b.radius;
          if (uniSortMode == 1 && a.kind != b.kind) return kindRank(a.kind) < kindRank(b.kind);
          return camDist2(a.origin, a.offset) < camDist2(b.origin, b.offset);
        });
      if ((bodiesOnly || (searching && !nameOk(cloudLabel(ci)))) && !showGhosts) return;
      // A galaxy that is one line and scrolled out of sight is a gap of a
      // row's height, as its unloaded bodies below are: two thousand rows
      // were made in full every frame, each with its arrow and its dot.
      static float galRowH = 0.0f;
      const bool plainRow = !showGhosts && !(grouped && galOpen);
      if (plainRow && galRowH > 1.0f) {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        if (!ImGui::IsRectVisible(p0, ImVec2(p0.x + 8.0f, p0.y + galRowH))) {
          const int id = -(2 + ci);
          rowIds.push_back(id);
          if (searching && id == sceneCursor && sceneCursorScroll)     // the cursor went here: bring it into view, where it is made
            ImGui::SetScrollFromPosY(p0.y - ImGui::GetWindowPos().y, 0.5f);
          ImGui::Dummy(ImVec2(1.0f, std::max(galRowH - ImGui::GetStyle().ItemSpacing.y, 0.0f)));
          return;
        }
      }
      const float rowY0 = ImGui::GetCursorPosY();
      drawCloudRow(ci, galOpen || (searching && showGhosts) ? 1 : 0);
      if (plainRow) galRowH = ImGui::GetCursorPosY() - rowY0;
      if (grouped) { if (galOpen) contentGroups(ci); return; }
      // Every match is in the list, but only the rows in view are made: a
      // galaxy's block that is scrolled out of sight is one gap of its height.
      if (showGhosts) {
        ImGui::Indent(SceneFoldW());
        static float ghostRowH = 0.0f;
        const float  rh = ghostRowH > 1.0f ? ghostRowH : ImGui::GetTextLineHeightWithSpacing();
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float  bh = rh * (float)ghostsHere.size();
        if (ImGui::IsRectVisible(p0, ImVec2(p0.x + 8.0f, p0.y + bh))) {
          for (const auto& u : ghostsHere) { const float y0 = ImGui::GetCursorPosY(); ghostRow(u); ghostRowH = ImGui::GetCursorPosY() - y0; }
        } else {
          for (size_t k = 0; k < ghostsHere.size(); ++k) {
            const int id = ghostId(ghostsHere[k]);
            rowIds.push_back(id);
            if (id == sceneCursor && sceneCursorScroll)       // the cursor went here: bring it into view, where it is made
              ImGui::SetScrollFromPosY(p0.y - ImGui::GetWindowPos().y + rh * (float)k, 0.5f);
          }
          ImGui::Dummy(ImVec2(1.0f, std::max(bh - ImGui::GetStyle().ItemSpacing.y, 0.0f)));
        }
        ImGui::Unindent(SceneFoldW());
      }
    };
    // One of the user's own clouds: it opens only if something is in it.
    auto cloudRow = [&](int ci) {
      const bool has = homeCount[ci] > 0, open = has && openGal.count(ci) != 0;
      drawCloudRow(ci, !has ? -1 : open ? 1 : 0);
      if (open) contentGroups(ci);
    };
    // The universe picked: its galaxies by type.
    const bool byType = uniGrouped && !searching && !bodiesOnly;
    auto universeGroups = [&]() {
      static const struct { GalaxyType type; int icon; const char* name; } kTypes[] = {
        {GalaxyType::Spiral, kGrSpiral, "Spiral galaxies"}, {GalaxyType::Elliptical, kGrElliptical, "Elliptical galaxies"},
        {GalaxyType::Irregular, kGrIrregular, "Irregular galaxies"}};
      ImGui::Indent(SceneFoldW());
      for (const auto& t : kTypes) {
        auto is = [&](const Entry& e) { return e.type == kRowGalaxy && clouds[rows[(size_t)e.idx]]->renderedObject.galaxyDesc.type == t.type; };
        if (std::none_of(order.begin(), order.end(), is)) continue;
        const uint64_t key = groupKey(-1, 8 + (int)t.type, -1);
        if (SceneScrollWanted() && std::any_of(order.begin(), order.end(), [&](const Entry& e) { return is(e) && selectedIdx == -(2 + rows[(size_t)e.idx]); }))
          openGroup.insert(key);                              // what was picked is in here
        if (!groupOpen(key, t.icon, {}, t.name)) continue;
        ImGui::Indent(SceneFoldW());
        for (const Entry& e : order) if (is(e)) galaxyRow(rows[(size_t)e.idx]);
        ImGui::Unindent(SceneFoldW());
      }
      ImGui::Unindent(SceneFoldW());
    };

    // Showing one kind of body: every one the universe's galaxies list, loaded or
    // not, tens of thousands of them. The order is kept and only made again when
    // it can have changed; only the rows in view are drawn.
    static std::vector<Entry> all;
    static std::vector<const UniListed*> allOf;
    const bool listAll = bodiesOnly && !searching && uniListGalaxy;
    static std::unordered_map<uint64_t, int> loadedAt; loadedAt.clear();     // a listed body that is loaded -> the object
    if (!listAll) { all.clear(); allOf.clear(); }
    else {
      size_t have = 0;
      static std::vector<const UniSeedList*> lists; lists.assign(rows.size(), nullptr);
      for (size_t r = 0; r < rows.size(); ++r)
        if (clouds[rows[r]]->uniIndex >= 0 && (lists[r] = UniSeedListFor(rows[r]))) ++have;
      static int gen = -1, kind = -1, mode = -1; static size_t had = 0; static double madeAt = -1.0, nearest = 0.0; static dvec3 from{};
      const dvec3 cam{gCamAnchor[0] - cameraTranslate[0], gCamAnchor[1] - cameraTranslate[1], gCamAnchor[2] - cameraTranslate[2]};
      const double mx = cam.x - from.x, my = cam.y - from.y, mz = cam.z - from.z, since = ImGui::GetTime() - madeAt;
      const bool moved = uniSortMode <= 1 && std::sqrt(mx*mx + my*my + mz*mz) > 0.02 * nearest;
      if (gen != uniSeedGen || kind != uniFilterMode || mode != uniSortMode || (since > 0.5 && (had != have || moved))) {
        gen = uniSeedGen; kind = uniFilterMode; mode = uniSortMode; had = have; madeAt = ImGui::GetTime(); from = cam;
        all.clear(); allOf.clear(); nearest = 1e300;
        for (const UniSeedList* l : lists) {
          if (!l) continue;
          for (const UniListed& u : l->items) {
            if (!passes(u.kind)) continue;
            const double d2 = camDist2(u.origin, u.offset);
            nearest = std::min(nearest, d2);
            all.push_back({kRowBody, (int)allOf.size(), uniSortMode == 3 ? -(double)u.radius : 0.0, d2, &u.name});
            allOf.push_back(&u);
          }
        }
        nearest = all.empty() ? 0.0 : std::sqrt(nearest);
        std::stable_sort(all.begin(), all.end(), before);
      }
      // A loaded body that is listed is not listed twice.
      order.erase(std::remove_if(order.begin(), order.end(), [&](const Entry& e) {
        if (e.type == kRowGalaxy) return true;
        if (e.type != kRowBody) return false;
        const PhysicsObject& o = physicsObjects[e.idx];
        const auto it = rowOfGal.find(((uint64_t)(uint32_t)o.uniRecord << 32) | (uint32_t)o.uniGalaxy);
        const UniSeedList* l = it == rowOfGal.end() ? nullptr : lists[(size_t)it->second];
        if (!l || std::none_of(l->items.begin(), l->items.end(), [&](const UniListed& u) { return u.key == o.uniContent; })) return false;
        loadedAt[UniBodyId(o.uniRecord, o.uniGalaxy, o.uniContent)] = e.idx;
        return true;
      }), order.end());
    }
    size_t allDone = 0;
    auto allUpTo = [&](size_t to) {
      if (to <= allDone) return;
      static float h = 0.0f;
      if (h <= 1.0f) h = SceneRowH() + ImGui::GetStyle().ItemSpacing.y;
      auto at = [&](size_t k) -> const UniListed& { return *allOf[(size_t)all[k].idx]; };
      const size_t n = to - allDone;
      const ImVec2 p0 = ImGui::GetCursorScreenPos();
      const float  y0 = ImGui::GetWindowDrawList()->GetClipRectMin().y, y1 = ImGui::GetWindowDrawList()->GetClipRectMax().y;
      const size_t a = (size_t)std::clamp((double)std::floor((y0 - p0.y) / h), 0.0, (double)n);
      const size_t b = (size_t)std::clamp((double)std::ceil((y1 - p0.y) / h), (double)a, (double)n);
      const float  sp = ImGui::GetStyle().ItemSpacing.y;
      if (SceneScrollWanted() && selectedIdx >= 0 && selectedIdx < (int)physicsObjects.size() && physicsObjects[selectedIdx].isUniverseSlot())
        for (size_t k = allDone; k < to; ++k) {
          const UniListed& u = at(k); const PhysicsObject& o = physicsObjects[selectedIdx];
          if (u.key == o.uniContent && u.gal == o.uniGalaxy && u.rec == o.uniRecord) { ImGui::SetScrollFromPosY(p0.y - ImGui::GetWindowPos().y + h * (float)(k - allDone), 0.5f); break; }
        }
      if (a > 0) ImGui::Dummy(ImVec2(1.0f, h * (float)a - sp));
      for (size_t k = allDone + a; k < allDone + b; ++k) {
        const UniListed& u = at(k);
        const auto it = loadedAt.find(UniBodyId(u.rec, u.gal, u.key));
        const float y = ImGui::GetCursorPosY();
        if (it != loadedAt.end()) bodyRow(it->second); else ghostRow(u);
        h = ImGui::GetCursorPosY() - y;
      }
      if (b < n) ImGui::Dummy(ImVec2(1.0f, h * (float)(n - b) - sp));
      allDone = to;
    };

    // The universe's own row stands just before the first thing that is in it.
    bool universeSaid = (searching && !nameOk("Universe")) || bodiesOnly;
    for (const Entry& e : order) {
      if (!all.empty()) allUpTo((size_t)(std::lower_bound(all.begin(), all.end(), e, before) - all.begin()));
      const bool member = e.type == kRowGalaxy || e.type == kRowBody;
      if (member && !universeSaid) { universeSaid = true; universeRow(); if (byType && universeOpen) universeGroups(); }
      if (member && !universeOpen) continue;
      if (byType && e.type == kRowGalaxy) continue;          // it is in its group
      switch (e.type) {
        case kRowGalaxy: galaxyRow(rows[(size_t)e.idx]); break;
        case kRowCloud:  cloudRow(e.idx); break;
        case kRowCamera: cameraRow(e.idx);    break;
        default:         objectRow(e.idx);    break;
      }
    }
    allUpTo(all.size());
    if (rowIds.empty() && all.empty() && !(searching && nameOk("Universe"))) {
      ImGui::SetCursorPos(ImVec2(Em(12.0f), ImGui::GetCursorPosY() + std::floor((SceneRowH() - ImGui::GetTextLineHeight()) * 0.5f)));
      ImGui::TextDisabled(searching ? "nothing found" : "nothing of that kind nearby");
      ImGui::Dummy(ImVec2(1.0f, Em(6.0f)));
    }

    ImGui::PopStyleVar();                                    // (the rows' spacing)
    // The same quick menu a loaded row gets, beside the row.
    {
      static bool menuHot = false;
      const double nowT = ImGui::GetTime();
      if (menuHot) ghostHoverSeen = nowT;
      const bool show = ghostHoverSeen >= 0.0 && nowT - ghostHoverSeen < 0.25 && nowT - ghostHoverStart > 0.15;
      menuHot = false;
      if (show) {
        ImGui::SetNextWindowPos({scenePanelPos[0] + scenePanelSize[0] + 8.0f, ghostHoverY - 4.0f}, ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.88f);
        if (ImGui::Begin("##ghostQuickMenu", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing)) {
          const float mw = MenuW(ghostHover.name.c_str());
          MenuTitle(ghostHover.name.c_str());
          ImGui::Dummy(ImVec2(0.0f, 0.0f)); ImGui::SameLine(0.0f, Em(3.0f));
          ImGui::TextDisabled("not loaded");
          ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, Em(4.0f)));
          bool done = false;
          if (MenuRow("Locate", mw))      { GhostLocate(ghostHover); done = true; }
          if (MenuRow("Bring to me", mw)) { GhostBring(ghostHover);  done = true; }
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("Move it in front of the camera. It loads here.");
          if (MenuRow("Inspector", mw)) {
            ghostSel = ghostHover; ghostSelActive = true; selectedIdx = -1; highlightMode = 0; focusInspectorNext = true; done = true;
          }
          ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.55f, 0.10f, 0.10f, 1.00f)));
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.75f, 0.20f, 0.20f, 1.00f)));
          ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.90f, 0.15f, 0.15f, 1.00f)));
          if (MenuRow("Delete", mw))      { GhostDelete(ghostHover); done = true; }
          ImGui::PopStyleColor(3);
          ImGui::PopStyleVar();
          menuHot = !done && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
          if (done) ghostHoverSeen = -1.0;
        }
        ImGui::End();
      }
    }
  }

  scenePopup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
  int below = 0;
  if (const ImGuiWindow* w = listWin; !w->SkipItems) {
    const float content = w->DC.CursorMaxPos.y - w->DC.CursorStartPos.y;
    sceneNeedH = std::ceil(listTop + content + inset + ImGui::GetStyle().WindowPadding.y + 1.0f);
    below = (int)std::ceil((content - w->Scroll.y - w->Size.y) / pitch - 0.35f);
  }
  if (barOn) {
    // Seen while the list moves or the mouse is on it, and for a moment after.
    static float wasAt = 0.0f, seen = 0.0f; static double movedAt = -10.0;
    if (barHot || std::fabs(listWin->Scroll.y - wasAt) > 0.5f) movedAt = ImGui::GetTime();
    wasAt = listWin->Scroll.y;
    const bool show = ImGui::GetTime() - movedAt < 0.7;
    seen = std::clamp(seen + ImGui::GetIO().DeltaTime / (show ? 0.10f : -0.30f), 0.0f, 1.0f);
    const float y = listWin->Pos.y + (listWin->ScrollMax.y > 0.0f ? std::clamp(listWin->Scroll.y / listWin->ScrollMax.y, 0.0f, 1.0f) * barRoom : 0.0f);
    const float in = barHot ? 0.0f : Em(1.5f);
    if (seen > 0.0f)
      ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(barX + in, y + in), ImVec2(barX + barW - in, y + barGrab - in),
                                                ImGui::GetColorU32(ImGuiCol_Text, (barDown ? 0.60f : barHot ? 0.45f : 0.28f) * seen), barW * 0.5f);
  }
  ImGui::EndChild();
  if (moreH > 0.0f && below > 0) {
    const std::string t = GroupedCount(below) + (below == 1 ? " more item" : " more items");
    const ImVec2 ts = ImGui::CalcTextSize(t.c_str());
    ImGui::GetWindowDrawList()->AddText(ImVec2(std::floor(sf0.x + (sfs.x - ts.x) * 0.5f), std::floor(sf0.y + sfs.y - (moreH + ts.y) * 0.5f)),
                                        ImGui::GetColorU32(ImGuiCol_TextDisabled), t.c_str());
  }
  ImGui::PopStyleVar();

  // The search cursor, from the rows just listed. Typing puts it on the first
  // match; the arrows move it; Enter selects what it is on and ends the search.
  if (searching) {
    static std::string lastQ;
    int at = -1;
    for (int i = 0; i < (int)rowIds.size(); ++i) if (rowIds[(size_t)i] == sceneCursor) { at = i; break; }
    if (sceneQ != lastQ || at < 0) { at = rowIds.empty() ? -1 : 0; sceneCursorScroll = true; lastQ = sceneQ; }
    if (searchKeys && at >= 0) {
      if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) { at = std::min(at + 1, (int)rowIds.size() - 1); sceneCursorScroll = true; }
      if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))   { at = std::max(at - 1, 0);                      sceneCursorScroll = true; }
    }
    // A row clicked with the mouse is selected, and the highlight goes with it.
    if (selectedIdx != selAtStart && selectedIdx != -1)
      for (int i = 0; i < (int)rowIds.size(); ++i) if (rowIds[(size_t)i] == selectedIdx) { at = i; break; }
    sceneCursor = at >= 0 ? rowIds[(size_t)at] : -1;
    if (searchEnter && at >= 0) {
      selectedIdx = sceneCursor;
      if (sceneCursor >= 0x40000000) selectedIdx = selAtStart;      // an unloaded row: only the one found below
      for (const auto& g : ghostRows)
        if (g.first == sceneCursor) { ghostSel = g.second; ghostSelActive = true; selectedIdx = -1; break; }
      highlightMode = 0;
      focusInspectorNext = true;
      sceneQuery[0] = '\0';                                 // the full list again, at the chosen row
      gSceneScrollFrame = ImGui::GetFrameCount();
    }
  }

  // Whole-window drop target: dragging a member row anywhere outside the [U]
  // node takes it OUT of the universe. ImGui gives overlapping targets to the
  // smallest rect, so the node's own (join) target still wins over this one.
  if (universeCount > 0 && ImGui::GetDragDropPayload() != nullptr) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (ImGui::BeginDragDropTargetCustom(win->Rect(), win->ID)) {
      if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("SPACE_CLOUD_IDX")) {
        int di = *(const int*)pl->Data;
        if (di >= 0 && di < (int)clouds.size() && clouds[di])
          clouds[di]->universeMember = false;
      }
      ImGui::EndDragDropTarget();
    }
  }

  ImGui::End();
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawInspector  (docked right — properties of selected object)
// ─────────────────────────────────────────────────────────────────────────────
// The dials of a procedural surface (surfaceGen.h). Nothing here bakes: the
// recipe is edited in place and Renderer::UpdateProceduralSurfaces notices.
static void DrawSurfaceEditor(SurfaceRecipe& r, bool small) {
  ImGui::PushID(small ? "sfsmall" : "sfplanet");
  PropLabel("Preset");
  if (ui::BeginCombo("##preset", "Start from...")) {
    for (int p = small ? 6 : 0; p < (small ? kSurfacePresetCount : kSurfacePlanetPresets); ++p)
      if (ui::Option(SurfacePresetName(p))) ApplySurfacePreset(r, p);
    ui::EndCombo();
  }
  PropLabel("Seed");
  {
    int sd = (int)r.seed;
    ImGui::SetNextItemWidth(-(Em(64) + ImGui::GetStyle().ItemSpacing.x));
    if (ImGui::InputInt("##seed", &sd)) r.seed = (uint32_t)std::max(sd, 1);
    ImGui::SameLine();
    if (ImGui::Button("Random", ImVec2(Em(64), 0))) r.seed = (uint32_t)(1 + std::rand() % 99991);
  }
  // What you find standing on it (press l while exploring). Not part of the globe.
  PropLabel("Ground: Erosion");
  ui::SliderFloat("##gerosion", &r.erosion, 0.0f, 1.0f, "%.2f");
  PropLabel("Ground: Sediment");
  ui::SliderFloat("##gsediment", &r.sediment, 0.0f, 1.0f, "%.2f");
  PropLabel("Ground: Rocks");
  ui::SliderFloat("##grocks", &r.rocks, 0.0f, 1.0f, "%.2f");
  PropLabel("Ground: Plants");
  ui::SliderFloat("##gplants", &r.plants, 0.0f, 1.0f, "%.2f");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 = nothing grows. Needs an atmosphere.\nGrass grows where the planet is green in its picture,\nor where the climate allows on a generated one.");
  auto slider = [](const char* label, const char* id, float* v, float lo, float hi) {
    PropLabel(label);
    ui::SliderFloat(id, v, lo, hi, "%.2f");
  };
  auto colour = [](const char* label, const char* id, vec3& c) {
    PropLabel(label);
    PropRight(ImGui::GetFrameHeight());
    ImGui::ColorEdit3(id, &c.x, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
  };

  if (small && PropSub("Shape", ImGuiTreeNodeFlags_DefaultOpen)) {
    slider("Height", "##axy", &r.axes.y, 0.25f, 1.0f);
    slider("Depth", "##axz", &r.axes.z, 0.25f, 1.0f);
    slider("Lumpiness", "##lumps", &r.lumps, 0.0f, 1.0f);
    slider("Lump size", "##lumpscale", &r.lumpScale, 0.5f, 4.0f);
    slider("Equator ridge", "##ridge", &r.ridge, 0.0f, 1.5f);
  }
  if (PropSub("Terrain", ImGuiTreeNodeFlags_DefaultOpen)) {
    slider(small ? "Large features" : "Continents", "##cont", &r.continents, 0.0f, 1.0f);
    slider(small ? "Feature count" : "Islands", "##contscale", &r.continentScale, 0.5f, 6.0f);
    slider("Mountains", "##mnt", &r.mountains, 0.0f, 1.0f);
    slider("Mountain size", "##mntscale", &r.mountainScale, 2.0f, 16.0f);
    slider("Roughness", "##rough", &r.roughness, 0.0f, 1.0f);
    slider("Bump strength", "##relief", &r.relief, 0.0f, 3.0f);
  }
  if (PropSub("Craters", ImGuiTreeNodeFlags_DefaultOpen)) {
    slider("Amount", "##cr", &r.craters, 0.0f, 1.0f);
    slider("Size", "##crsize", &r.craterSize, 0.0f, 1.0f);
    slider("Depth", "##crdepth", &r.craterDepth, 0.0f, 2.0f);
  }
  if (!small && PropSub("Liquid and ice", ImGuiTreeNodeFlags_DefaultOpen)) {
    PropCheckbox("Liquid##liq", &r.liquid);
    if (r.liquid) {
      slider("Level", "##sea", &r.seaLevel, 0.0f, 1.0f);
      slider("Depth shading", "##seadepth", &r.liquidDepth, 0.0f, 1.0f);
      colour("Liquid colour", "##colliq", r.colLiquid);
    }
    slider("Ice caps", "##ice", &r.ice, 0.0f, 0.8f);
    if (r.ice > 0.001f) colour("Ice colour", "##colice", r.colIce);
  }
  if (!small && PropSub("Gas giant")) {
    slider("Banding", "##bands", &r.bands, 0.0f, 1.0f);
    slider("Band count", "##bandcount", &r.bandCount, 2.0f, 24.0f);
    slider("Storms", "##storms", &r.storms, 0.0f, 1.0f);
  }
  if (PropSub("Colours", ImGuiTreeNodeFlags_DefaultOpen)) {
    colour("Low ground", "##collow", r.colLow);
    colour("Middle", "##colmid", r.colMid);
    colour("High ground", "##colhigh", r.colHigh);
    slider("Patches", "##tint", &r.tint, 0.0f, 1.0f);
    if (r.tint > 0.001f || r.bands > 0.001f) {
      colour(r.bands > 0.001f ? "Patch / storm colour" : "Patch colour", "##coltint", r.colTint);
      slider("Patch size", "##tintscale", &r.tintScale, 0.5f, 10.0f);
    }
    slider("Two-tone", "##hemi", &r.hemi, 0.0f, 1.0f);
    if (r.hemi > 0.001f) colour("Second side", "##colhemi", r.colHemi);
  }
  ImGui::PopID();
}

void Renderer::DrawInspector(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds, const SceneCallbacks& cb) {
  const PropSpacing spacing;
  ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse;
  PanelTabClass();
  TabBegin("Inspector", nullptr, flags);

  // ── The universe itself ──
  if (selectedIdx != -1 || ghostSelActive) universeSelected = false;
  if (universeSelected) {
    int galaxies = 0, bodies = 0;
    for (const auto& cl : clouds) if (cl && cl->universeMember) ++galaxies;
    for (const auto& o : physicsObjects) if (o.isUniverseSlot() && o.uniActive) ++bodies;
    if (galaxies == 0) universeSelected = false;
    else {
      PropName("Universe", ImVec4(0.20f, 0.70f, 1.00f, 1.00f));
      PropNote("%d galaxies, %d bodies loaded", galaxies, bodies);
      ImGui::Spacing();
      DrawUniverseSettings(true);
      EndPanel(kPanRight);
      return;
    }
  }

  // ── A generated body that is not loaded ──
  // Chosen from the Scene list or a search. There is no object to edit, only
  // what is known of it; once you are near enough for it to load, it becomes
  // the selection.
  if (selectedIdx != -1) ghostSelActive = false;
  if (ghostSelActive) {
    for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      const PhysicsObject& o = physicsObjects[(size_t)i];
      if (o.isUniverseSlot() && o.uniActive && o.uniRecord == ghostSel.rec && o.uniGalaxy == ghostSel.gal && o.uniContent == ghostSel.key) {
        selectedIdx = i; ghostSelActive = false; break;
      }
    }
  }
  if (ghostSelActive) {
    static const char* kKind[] = { "Body", "Black hole", "Star", "Planet", "Nebula" };
    PropName(ghostSel.name.c_str(), ImVec4(0.20f, 0.70f, 1.00f, 1.00f));
    const dvec3 rel = CameraRelative(ghostSel.origin, ghostSel.offset);
    PropNote("%s  -  %s away", kKind[std::clamp(ghostSel.kind, 0, 4)],
                        units::FormatDistanceAU(std::sqrt(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z)).c_str());
    ImGui::Spacing();
    ImGui::TextWrapped("This is not loaded. A universe only makes real the bodies near you; go to it or bring it here and it loads, and then it can be edited.");
    PropLabelAbove("Description");
    ImGui::TextWrapped("%s", ghostSel.description.empty() ? "Unknown" : ghostSel.description.c_str());
    ImGui::Spacing();
    if (ImGui::Button("Locate", ImVec2(-FLT_MIN, 0))) GhostLocate(ghostSel);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Move the camera to it. It loads when you arrive.");
    if (ImGui::Button("Bring to me", ImVec2(-FLT_MIN, 0))) GhostBring(ghostSel);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Move it in front of the camera. It loads here.");
    ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.55f, 0.10f, 0.10f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.75f, 0.20f, 0.20f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.90f, 0.15f, 0.15f, 1.00f)));
    if (ImGui::Button("Delete", ImVec2(-FLT_MIN, 0))) GhostDelete(ghostSel);
    ImGui::PopStyleColor(3);
    EndPanel(kPanRight);
    return;
  }

  // ── Physics Object ──
  if (selectedIdx >= 0 && selectedIdx < (int)physicsObjects.size()) {
    auto& obj = physicsObjects[selectedIdx];

    if (IsFrame(selectedIdx)) FrameDotInline();
    PropName(obj.name.c_str(), ImVec4(0.20f, 0.70f, 1.00f, 1.00f));
    PropCard();

    // Name
    char nameBuf[64];
    strncpy(nameBuf, obj.name.c_str(), sizeof(nameBuf) - 1);
    nameBuf[sizeof(nameBuf) - 1] = '\0';
    PropLabel("Name");
    if (ui::InputText("##iname", nameBuf, sizeof(nameBuf))) {
      RenameKeyTies(physicsObjects, clouds, selectedIdx, nameBuf);
      obj.name = nameBuf;
      if (IsFrame(selectedIdx)) exploreLockName = obj.name;
    }

    // Description — what the Explore search shows for it.
    PropLabelAbove("Description");
    {
      char descBuf[2048];
      std::strncpy(descBuf, obj.description.c_str(), sizeof(descBuf) - 1);
      descBuf[sizeof(descBuf) - 1] = '\0';
      if (ui::InputTextMultiline("##idesc", descBuf, sizeof(descBuf), ImVec2(-FLT_MIN, Em(72))))
        obj.description = descBuf;
    }


    // Type — Planet / Star / Black Hole / Free Model / Nebula
    const ObjectType typeOrder[6] =
      { ObjectType::Planet, ObjectType::Star, ObjectType::BlackHole, ObjectType::FreeModel, ObjectType::Nebula,
        ObjectType::SmallBody };
    int typeIdx = 0;
    for (int k = 0; k < 6; ++k) if (obj.shaderType == typeOrder[k]) typeIdx = k;
    const char* typeItems[] = { "Planet", "Star", "Black Hole", "Free Model", "Nebula", "Small Body" };
    PropLabel("Type");
    if (ui::Combo("##itype", &typeIdx, typeItems, 6)) {
      ObjectType newType = typeOrder[typeIdx];
      bool wasFree = (obj.shaderType == ObjectType::FreeModel || obj.shaderType == ObjectType::SmallBody);
      if (newType == ObjectType::SmallBody && !obj.surface.enabled) ApplySurfacePreset(obj.surface, 7);
      if (newType != ObjectType::SmallBody && newType != ObjectType::Planet) obj.surface.enabled = false;
      obj.shaderType = newType;
      ApplyShaderForType(obj.renderedObject, newType);
      obj.SyncNebulaToRender();
      if (newType != ObjectType::FreeModel && wasFree) {
        // Leaving Free Model → drop the mesh and go back to a sphere.
        obj.meshPath.clear();
        obj.renderedObject.GenerateMeshSphere(obj.visualRadius * activeSizeExag(), 32, 32);
      }
      // Entering Free Model with an existing meshPath keeps its mesh; otherwise
      // it stays a placeholder sphere until a model is chosen below.
    }

    // Mass — gravity only, no longer tied to visual size (solar masses)
    {
      double mMin = 1e-12, mMax = 1e8;
      PropLabel("Mass");
      ImGui::DragScalar("##Mass##i", ImGuiDataType_Double, &obj.data.mass,
                        0.01f, &mMin, &mMax, "%.4g Suns", ImGuiSliderFlags_Logarithmic);
      PropNote("= %s", units::FormatMassMsun(obj.data.mass).c_str());
    }

    // Size — visual radius in AU (real, before exaggeration)
    PropLabel("Size");
    ImGui::PushID(gizmoDragging ? ImGui::GetFrameCount() : 0);   // never holds a stale value
    const bool sized = ui::DragFloat("##Size##i", &obj.visualRadius, 0.01f, 1e-9f, 2.0f, "%.4g AU",
                         ImGuiSliderFlags_Logarithmic);
    ImGui::PopID();
    if (sized) {
      if (obj.renderedObject.isFreeMesh())
        obj.renderedObject.SetFreeMeshRadius(obj.visualRadius * activeSizeExag());
      else
        obj.renderedObject.GenerateMeshSphere(obj.visualRadius * activeSizeExag(), 32, 32);
    }

    PropTitle("Transform");

    // Simulate physics: when off, the object is driven by timeline keyframes
    // (capture with C) instead of gravity. Toggling clears its recorded frames.
    if (PropCheckbox("Simulate physics##isim", &obj.simulatePhysics)) {
      obj.clearRecording();
    }
    if (obj.shaderType == ObjectType::Planet || obj.shaderType == ObjectType::SmallBody) {
      PropCheckbox("Simulate collision##icol", &obj.simulateCollision);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Tick this on two planets and they break apart when they meet.\n"
                          "The time step comes down by itself as they get close.");
      if (obj.simulateCollision) {
        PropSub("Collision particles");
        ui::SliderInt("##icoln", &collisionParticles, 2000, 80000, "%d", ImGuiSliderFlags_Logarithmic);
        PropNote("For both planets together. Used from the next collision on.");
        PropSub("Molten inside");
        float heat = collision::InnerHeat(obj) * 100.0f;
        if (ui::SliderFloat("##icolheat", &heat, 0.0f, 100.0f, "%.0f %%")) obj.innerHeat = std::clamp(heat / 100.0f, 0.0f, 1.0f);
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("How hot the rock under this planet's crust glows where it is torn open.\n"
                            "Until you set it, it goes by the planet: the Earth all the way, Mars\n"
                            "about half, small moons little, gas giants not at all.");
        if (obj.atmosphereEnabled) {
          PropSub("Air at the ground");
          float rho = obj.airDensity >= 0.0f ? obj.airDensity : 1.225f;
          if (ui::SliderFloat("##icolair", &rho, 0.001f, 100.0f, "%.3f kg/m3", ImGuiSliderFlags_Logarithmic)) obj.airDensity = rho;
          if (ImGui::IsItemHovered())
            ImGui::SetTooltip("How thick this planet's air is for what falls through it: the Earth 1.225,\n"
                              "Mars 0.02, Venus 65. Small rocks burn up in it or explode high up;\n"
                              "only large or iron ones reach the ground.");
        }
      }
    }
    if (!obj.simulatePhysics)
      PropNote("Keyframed — press C to capture at the playhead");
    {
      bool asFrame = IsFrame(selectedIdx);
      if (PropCheckbox("Reference frame##iframe", &asFrame)) SetReferenceFrame(physicsObjects, clouds, selectedIdx, asFrame);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kFrameTip);
    }

    // Gizmo handles shown in the scene — Move (arrows) and Rotate (rings)
    // are independent; both on by default, either can be toggled off.
    PropLabel("Gizmo");
    PropRight(PropChipWidth("Move") + PropChipWidth("Rotate") + ImGui::GetStyle().ItemSpacing.x);
    PropChip("Move##giz", &showMoveGizmo);
    ImGui::SameLine();
    PropChip("Rotate##giz", &showRotateGizmo);

    // Locate: teleport the camera in front of the object, facing it
    if (ImGui::Button("Locate##iloc", ImVec2(-FLT_MIN, 0))) {
      float effR = obj.renderRadius() * activeSizeExag();
      if (obj.shaderType == ObjectType::BlackHole)
        effR = std::max(effR, obj.schwarzschildRadius * 2.6f); // shadow size
      LocateCameraOn(obj.data.position, obj.localOffset, effR);
    }
    if (ImGui::Button("Bring to me##obring", ImVec2(-FLT_MIN, 0))) {
      BringToCamera(&obj, nullptr);
    }

    // Position (AU)
    PropLabelAbove("Position (AU)");
    const dvec3 tp_ = obj.truePosition();
    double p[3] = { tp_.x, tp_.y, tp_.z };
    // While the gizmo drags, give the widget a fresh ID each frame so it can
    // never hold stale edit state — the display then always tracks the gizmo.
    if (gizmoDragging) ImGui::PushID(ImGui::GetFrameCount());
    if (ImGui::DragScalarN("##ipos", ImGuiDataType_Double, p, 3, 0.005f,
                           nullptr, nullptr, "%.4g")) {
      // The field shows the BODY, so a typed value moves the frame origin to
      // put the body there — the local offset (a planet's place in its system)
      // is kept, not folded into the origin.
      obj.data.position.x = p[0] - obj.localOffset.x;
      obj.data.position.y = p[1] - obj.localOffset.y;
      obj.data.position.z = p[2] - obj.localOffset.z;
    }
    if (gizmoDragging) ImGui::PopID();
    obj.renderedObject.coordinates = obj.data.position;
    obj.renderedObject.localOffset = obj.localOffset;

    // Velocity (AU/yr)
    PropLabelAbove("Velocity (AU/yr)");
    double v[3] = { obj.data.velocity.x, obj.data.velocity.y, obj.data.velocity.z };
    if (ImGui::DragScalarN("##ivel", ImGuiDataType_Double, v, 3, 0.01f,
                           nullptr, nullptr, "%.4g")) {
      obj.data.velocity.x = v[0]; obj.data.velocity.y = v[1]; obj.data.velocity.z = v[2];
    }

    // Rotation (Euler X/Y/Z degrees)
    PropLabelAbove("Rotation (deg)");
    float rot[3] = { obj.rotationDeg.x, obj.rotationDeg.y, obj.rotationDeg.z };
    if (gizmoDragging && gizmoDragKind == 1) ImGui::PushID(ImGui::GetFrameCount());
    if (ui::DragFloat3("##irot", rot, 0.5f, 0.0f, 0.0f, "%.1f")) {
      obj.rotationDeg = { std::fmod(rot[0], 360.0f),
                          std::fmod(rot[1], 360.0f),
                          std::fmod(rot[2], 360.0f) };
    }
    if (gizmoDragging && gizmoDragKind == 1) ImGui::PopID();

    PropLabel("Day length (h)");
    ui::DragFloat("##iday", &obj.rotationPeriodH, 0.1f, 0.0f, 0.0f, "%.2f");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hours for one turn about its own pole, in simulated time.\n0 = does not turn, negative = turns backwards.\nRotation above is then the tilt of the axis.");

    if (obj.shaderType != ObjectType::Nebula) PropTitle("Appearance");

    // Colour editor shared by Planet and Free Model.
    auto colorEditor = [&]() {
      PropLabelAbove("Color");
      float col[3] = { obj.data.color.x, obj.data.color.y, obj.data.color.z };
      if (ImGui::ColorEdit3("##icolor", col, ImGuiColorEditFlags_Float)) {
        obj.data.color.x = col[0]; obj.data.color.y = col[1]; obj.data.color.z = col[2];
      }
    };
    // Live preview image shared by Planet (sphere) and Free Model (mesh).
    auto previewImage = [&]() {
      RenderPlanetPreview(obj);
      float availW = ImGui::GetContentRegionAvail().x;
      float imgSz  = std::min(availW, 220.0f);
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (availW - imgSz) * 0.5f);
      ImGui::Image((ImTextureID)(uintptr_t)previewColorTex,
                   ImVec2(imgSz, imgSz), ImVec2(0, 1), ImVec2(1, 0));
    };
    // Temperature + blackbody swatch, shared by Planet and Star.
    auto temperatureEditor = [&]() {
      PropLabel("Temperature");
      ImGui::SetNextItemWidth(-(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x));
      ui::SliderFloat("##itemp", &obj.temperature, 0.f, 50000.f, "%.0f K");
      float r, g, b;
      BlackbodyColor(obj.temperature, r, g, b);
      ImGui::SameLine();
      ImGui::ColorButton("##ibb", ImVec4(r, g, b, 1.f), ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
    };
    // Image picker from assets/, shared by diffuse texture and normal map,
    // for Planet and Free Model. `normal` chooses which slot it drives.
    static std::vector<std::string> imgFiles;
    static bool imgScanned = false;
    if (!imgScanned) { imgFiles = ScanTextureFiles(); imgScanned = true; }
    // kind: 0 = diffuse texture, 1 = normal map, 2 = night-lights map
    auto imagePicker = [&](const char* id, std::string& pathRef, int kind) {
      if (ImGui::Button((std::string("Rescan##r") + id).c_str())) imgFiles = ScanTextureFiles();
      ImGui::SameLine();
      ImGui::TextDisabled("(%zu)", imgFiles.size());
      float listH = 5.0f * ImGui::GetTextLineHeightWithSpacing();
      if (ImGui::BeginListBox((std::string("##lb") + id).c_str(), ImVec2(-FLT_MIN, listH))) {
        if (ImGui::Selectable((std::string("None##n") + id).c_str(), pathRef.empty())) {
          pathRef.clear();
          if (kind == 1)      obj.renderedObject.clearNormalMap();
          else if (kind == 2) obj.renderedObject.clearNightMap();
          else                obj.renderedObject.clearTexture();
        }
        for (const auto& f : imgFiles) {
          std::string full = "assets/" + f;
          if (ImGui::Selectable((PrettyTexLabel(f) + "##" + id).c_str(), pathRef == full)) {
            pathRef = full;
            const bool mirror = !obj.renderedObject.isFreeMesh();   // planets: see loadTexture
            if (kind == 1)      obj.renderedObject.loadNormalMap(full, mirror);
            else if (kind == 2) obj.renderedObject.loadNightMap(full, mirror);
            else                obj.renderedObject.loadTexture(full, mirror);
          }
        }
        ImGui::EndListBox();
      }
    };

    if (obj.shaderType == ObjectType::BlackHole) {
      PropLabel("Rs");
      ui::DragFloat("##Rs##irs", &obj.schwarzschildRadius, 0.001f, 0.001f, 10.0f, "%.4f");
      PropNote("Photon sphere: %.4f", 1.5f * obj.schwarzschildRadius);
    }
    else if (obj.shaderType == ObjectType::Nebula) {
      // ── Nebula: a ray-marched volume driven by one seed and a few knobs ──
      auto& nb = obj.nebula;
      bool changed = false;
      PropTitle("Nebula");
      PropLabel("Radius (ly)");
      float rly = obj.visualRadius / 63241.077f;
      if (ui::DragFloat("##nb_r", &rly, 0.1f, 0.2f, 300.0f, "%.1f ly", ImGuiSliderFlags_Logarithmic)) {
        obj.visualRadius = rly * 63241.077f;
        obj.renderedObject.GenerateMeshSphere(obj.visualRadius * activeSizeExag(), 32, 32);
        sizesDirty = true;
      }
      PropLabel("Palette");
      const char* pals[] = { "Natural", "Hubble" };
      changed |= ui::Combo("##nb_pal", &nb.palette, pals, 2);
      PropLabel("Emission");
      changed |= ui::SliderFloat("##nb_em", &nb.emission, 0.05f, 6.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
      PropLabel("Ionisation reach");
      changed |= ui::SliderFloat("##nb_exc", &nb.excitation, 0.03f, 1.5f, "%.2f R", ImGuiSliderFlags_Logarithmic);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("How far the embedded stars' light reaches (x radius).\nSmall: high-excitation colours only at the core, low at the rim. Large: teal throughout.");
      PropLabel("Gas density");
      changed |= ui::SliderFloat("##nb_den", &nb.density, 0.1f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
      PropLabel("Dust");
      changed |= ui::SliderFloat("##nb_dust", &nb.dust, 0.0f, 3.0f, "%.2f");
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Absorption in the dense, unlit gas: dark lanes and bays.");
      PropLabel("Detail");
      changed |= ui::SliderFloat("##nb_det", &nb.detail, 0.2f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
      PropLabel("Illuminating stars");
      changed |= ui::SliderInt("##nb_l", &nb.lights, 1, 4);
      PropLabelAbove("Shape extent (x, y, z)");
      changed |= ui::SliderFloat3("##nb_ext", nb.extent, 0.1f, 1.0f, "%.2f");
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Box half-size along each local axis, as a fraction of the radius.\nRotate the object to orient it. Squash one axis for a disc, two for a bar.");
      PropLabel("Shape source");
      {
        std::string cur = (nb.sourceCloud < 0) ? "Recipe (bubble + filaments)"
                        : (nb.sourceCloud < (int)clouds.size() && clouds[nb.sourceCloud])
                          ? (clouds[nb.sourceCloud]->name.empty() ? "Cloud " + std::to_string(nb.sourceCloud) : clouds[nb.sourceCloud]->name)
                          : "(missing cloud)";
        if (ui::BeginCombo("##nb_src", cur.c_str())) {
          if (ui::Option("Recipe (bubble + filaments)", nb.sourceCloud < 0)) { nb.sourceCloud = -1; changed = true; }
          for (int ci = 0; ci < (int)clouds.size(); ci++) {
            if (!clouds[ci]) continue;
            std::string lbl = clouds[ci]->name.empty() ? "Cloud " + std::to_string(ci) : clouds[ci]->name;
            if (ui::Option(lbl.c_str(), nb.sourceCloud == ci)) { nb.sourceCloud = ci; changed = true; }
          }
          ui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Recipe: the built-in HII bubble. A cloud: its particles become the gas — any\nformation or procedural shape, with the fine turbulence multiplied on top.");
        if (nb.sourceCloud >= 0 && nb.sourceCloud < (int)clouds.size() && clouds[nb.sourceCloud]) {
          if (ImGui::Button("Attach to cloud##nb_att", ImVec2(-FLT_MIN, 0))) {
            CloudObject& c = *clouds[nb.sourceCloud];
            dvec3 cen; double rad = 1.0; c.boundsEstimate(cen, rad);
            obj.data.position = c.position;
            obj.renderedObject.coordinates = obj.data.position;
            obj.rotationDeg = c.rotationDeg;
            obj.visualRadius = (float)std::max(rad * 1.6, 1e-3);   // enclose the cloud
            obj.renderedObject.GenerateMeshSphere(obj.visualRadius * activeSizeExag(), 32, 32);
            nb.sourceDirty = true; changed = true; sizesDirty = true;
          }
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("Move and size this nebula onto the cloud (same position, rotation, bounds).");
          if (ImGui::Button("Re-splat particles##nb_re", ImVec2(-FLT_MIN, 0))) { nb.sourceDirty = true; changed = true; obj.renderedObject.nebBakeDirty = true; }
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("Redo the shape from the cloud's CURRENT particles (after simulating or editing it).");
        }
      }
      PropLabel("Volume resolution");
      {
        const int resOpts[4] = { 48, 64, 96, 128 };
        int ri = 2; for (int k = 0; k < 4; k++) if (nb.volumeRes == resOpts[k]) ri = k;
        const char* resItems[] = { "48 (1 MB)", "64 (2 MB)", "96 (7 MB)", "128 (16 MB)" };
        if (ui::Combo("##nb_res", &ri, resItems, 4)) { nb.volumeRes = resOpts[ri]; changed = true; }
      }
      PropLabel("Quality (steps)");
      changed |= ui::SliderInt("##nb_st", &nb.steps, 12, 128);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Ray-march steps per pixel in the Cinematic view (the nav view uses half).\nOne texture fetch each. Cost = steps x covered pixels / pass quality^2.");
      PropLabel("Seed");
      int sd = (int)nb.seed;
      if (ImGui::InputInt("##nb_seed", &sd)) { nb.seed = (unsigned)std::max(sd, 0); changed = true; }
      if (changed) obj.SyncNebulaToRender();
    }
    else if (obj.shaderType == ObjectType::FreeModel) {
      colorEditor();
      previewImage();

      if (PropSection("Mesh (.obj)", ImGuiTreeNodeFlags_DefaultOpen)) {
      static std::vector<std::string> modelFiles;
      static bool modelsScanned = false;
      if (!modelsScanned) { modelFiles = ScanModelFiles(); modelsScanned = true; }
      if (ImGui::Button("Rescan##imesh")) modelFiles = ScanModelFiles();
      ImGui::SameLine();
      ImGui::TextDisabled("%zu in models/", modelFiles.size());

      std::string cur = std::filesystem::path(obj.meshPath).filename().string();
      ImGui::SetNextItemWidth(-1);
      if (ui::BeginCombo("##imeshsel", cur.empty() ? "(pick a model)" : cur.c_str(), true)) {
        for (const auto& f : modelFiles) {
          if (ui::Option(f.c_str(), cur == f)) {
            std::string p = "models/" + f;
            if (obj.renderedObject.LoadMeshFromOBJ(p, obj.visualRadius * activeSizeExag()))
              obj.meshPath = p;
          }
        }
        ui::EndCombo();
      }
      static char imeshBuf[256];
      std::snprintf(imeshBuf, sizeof(imeshBuf), "%s", obj.meshPath.c_str());
      ImGui::SetNextItemWidth(-1);
      ui::InputTextWithHint("##imeshpath", "models/your_model.obj", imeshBuf, sizeof(imeshBuf));
      if (ImGui::Button("Load##imeshload", ImVec2(-FLT_MIN, 0)) && imeshBuf[0]) {
        if (obj.renderedObject.LoadMeshFromOBJ(imeshBuf, obj.visualRadius * activeSizeExag()))
          obj.meshPath = imeshBuf;
      }
      if (obj.meshPath.empty())
        PropNote("No mesh loaded — showing a placeholder sphere.");
      }

      if (PropSection("Surface", ImGuiTreeNodeFlags_DefaultOpen)) {
      PropLabelAbove("Texture");
      imagePicker("ftex", obj.texturePath, 0);
      PropLabelAbove("Normal Map");
      imagePicker("fnrm", obj.normalMapPath, 1);
      if (!obj.normalMapPath.empty()) {
        PropLabel("Strength");
        ui::SliderFloat("##fnormstr", &obj.normalMapStrength, 0.0f, 5.0f, "%.2f");
      }
      PropNote("Uses the model's UVs (needs vt in the .obj).");
      }
    }
    else if (obj.shaderType == ObjectType::Star) {
      temperatureEditor();
      if (PropSection("Surface", ImGuiTreeNodeFlags_DefaultOpen)) {
        auto& ss = obj.starSurface;
        bool on = ss.contrast > 0.0f;
        if (PropCheckbox("Granulation##ssOn", &on))
          ss.contrast = on ? 1.0f : 0.0f;
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("Convection cells, dark lanes and slow churn, drawn on the\n"
                            "surface. RASTER only - the raytraced view keeps the flat\n"
                            "star. It costs nothing until the star is more than a few\n"
                            "pixels across, and each layer fades in as you approach.");
        if (on) {
          PropLabel("Strength");
          ui::SliderFloat("##ssamt", &ss.contrast, 0.05f, 2.0f, "%.2f");
          PropLabel("Granules");
          ui::SliderFloat("##sssc", &ss.scale, 8.0f, 160.0f, "%.0f");
          PropLabel("Evolve");
          ui::SliderFloat("##ssev", &ss.evolve, 0.0f, 0.5f, "%.3f");
          if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Each layer drifts along its own direction, so the pattern\n"
                              "churns instead of scrolling as a sheet. 0 freezes it.");
          PropLabel("Spots");
          ui::SliderFloat("##ssspot", &ss.spots, 0.0f, 1.0f, "%.2f");
          PropLabel("Warp");
          ui::SliderFloat("##sswarp", &ss.warp, 0.0f, 3.0f, "%.2f");
        }
      }
    }
    else if (obj.shaderType == ObjectType::SmallBody) {
      if (PropSection("Surface", ImGuiTreeNodeFlags_DefaultOpen)) {
        PropNote("Generated shape and surface. Edits show on the body itself.");
        DrawSurfaceEditor(obj.surface, true);
        PropLabel("Relief");
        ui::SliderFloat("##sbnormstr", &obj.normalMapStrength, 0.0f, 5.0f, "%.2f");
      }
    }
    else { // Planet
      temperatureEditor();
      colorEditor();

      if (PropSection("Surface", ImGuiTreeNodeFlags_DefaultOpen)) {
      previewImage();
      if (PropCheckbox("Procedural##psurf", &obj.surface.enabled) && obj.surface.enabled) {
        SurfaceRecipe untouched; untouched.enabled = true;
        if (SurfaceHash(obj.surface) == SurfaceHash(untouched)) ApplySurfacePreset(obj.surface, 0);   // first time: start from Rocky
      }
      if (obj.surface.enabled) {
        DrawSurfaceEditor(obj.surface, false);
        PropLabel("Relief");
        ui::SliderFloat("##pprocnorm", &obj.normalMapStrength, 0.0f, 5.0f, "%.2f");
      } else {
      // A pictured planet still has ground to land on; these shape it and
      // leave the globe alone.
      if (PropSub("Ground when landed##pland")) {
        PropNote("Used only when you land. The globe keeps its texture.");
        DrawSurfaceEditor(obj.surface, false);
      }
      PropLabelAbove("Texture");
      imagePicker("ptex", obj.texturePath, 0);
      PropLabelAbove("Normal Map");
      imagePicker("pnrm", obj.normalMapPath, 1);
      if (!obj.normalMapPath.empty()) {
        PropLabel("Strength");
        ui::SliderFloat("##pnormstr", &obj.normalMapStrength, 0.0f, 5.0f, "%.2f");
      }
      }
      PropLabelAbove("Night Lights");
      imagePicker("pnight", obj.nightMapPath, 2);
      if (!obj.nightMapPath.empty()) {
        PropLabel("Brightness");
        ui::SliderFloat("##pnightstr", &obj.nightMapStrength, 0.0f, 6.0f, "%.2f");
      }
      PropNote("City lights on the night side (Cinematic view).");
      }

      if (PropSection("Atmosphere")) {
      PropCheckbox("Enabled##iatm", &obj.atmosphereEnabled);
      if (obj.atmosphereEnabled) {
        PropLabel("Height");
        ui::SliderFloat("##iatmh", &obj.atmosphereHeight, 0.05f, 1.0f, "%.2f");
        PropLabel("Density Falloff");
        ui::SliderFloat("##iatmf", &obj.atmosphereFalloff, 0.5f, 15.0f, "%.1f");
        PropLabel("Intensity");
        ui::SliderFloat("##iatmi", &obj.atmosphereIntensity, 0.05f, 10.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
        PropLabelAbove("Scatter Color");
        float atmCol[3] = { obj.atmosphereScatter.x, obj.atmosphereScatter.y, obj.atmosphereScatter.z };
        if (ImGui::ColorEdit3("##iatmc", atmCol, ImGuiColorEditFlags_Float)) {
          obj.atmosphereScatter.x = atmCol[0];
          obj.atmosphereScatter.y = atmCol[1];
          obj.atmosphereScatter.z = atmCol[2];
        }
      }
      }

      if (PropSection("Clouds")) {
      PropCheckbox("Enabled##icld", &obj.cloudsEnabled);
      if (obj.cloudsEnabled) {
        PropLabel("Coverage");
        ui::SliderFloat("##icldcov", &obj.cloudCoverage, 0.0f, 1.0f, "%.2f");
        PropLabel("Scale");
        ui::SliderFloat("##icldsc", &obj.cloudScale, 1.0f, 24.0f, "%.1f");
        PropLabel("Bandedness");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 = cumulus fields (Earth), 1 = gas-giant bands (Jupiter).");
        ui::SliderFloat("##icldband", &obj.cloudBanded, 0.0f, 1.0f, "%.2f");
        PropLabel("Turbulence");
        ui::SliderFloat("##icldturb", &obj.cloudTurbulence, 0.0f, 2.0f, "%.2f");
        PropLabel("Softness");
        ui::SliderFloat("##icldsoft", &obj.cloudSoftness, 0.02f, 0.5f, "%.2f");
        PropLabel("Altitude");
        ui::SliderFloat("##icldalt", &obj.cloudAltitude, 0.0f, 0.10f, "%.3f");
        PropLabel("Whiteness");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("1 = white clouds; 0 = tinted by the planet colour (banded palettes).");
        ui::SliderFloat("##icldwhite", &obj.cloudWhiteness, 0.0f, 1.0f, "%.2f");
        PropLabel("Drift Speed");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 = static (RT stays cached); >0 animates (RT re-renders per frame).");
        ui::SliderFloat("##iclddrift", &obj.cloudDrift, 0.0f, 0.2f, "%.3f");
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("How fast the clouds circle the planet while the simulation plays.\n"
                            "0.01 = once every 10 days; 0.1 = once a day. 0 = still.");
      }
      }

      if (PropSection("Rings")) {
      // Full-width labelled slider — there are 15 of these per ring, so the
      // Text/SetNextItemWidth/Slider triple used elsewhere is folded up here.
      auto ringF = [](const char* label, const char* id, float* v, float lo, float hi,
                      const char* fmt = "%.2f", const char* tip = nullptr,
                      ImGuiSliderFlags flags = 0) {
        PropLabel(label);
        if (tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
        ui::SliderFloat(id, v, lo, hi, fmt, flags);
      };

      PropNote("Rendered in the viewport and Cinematic Performant.");
      if ((int)obj.rings.size() < kMaxPlanetRings) {
        if (ImGui::Button("Add Ring", ImVec2(-FLT_MIN, 0))) obj.rings.push_back(PlanetRing{});
      } else {
        PropNote("Ring limit reached (%d).", kMaxPlanetRings);
      }

      int removeRing = -1;
      for (int ri = 0; ri < (int)obj.rings.size(); ri++) {
        PlanetRing& rg = obj.rings[ri];
        ImGui::PushID(ri);
        char header[96];
        std::snprintf(header, sizeof(header), "%s###ringhdr",
                      rg.name.empty() ? "Ring" : rg.name.c_str());
        if (PropSub(header, ImGuiTreeNodeFlags_DefaultOpen)) {
          PropCheckbox("Enabled", &rg.enabled);

          PropHeading("Extent");
          ringF("Inner Radius", "##rin", &rg.innerRadius, 1.0f, 10.0f, "%.2f",
                "Planet radii. Saturn's rings run 1.24 to 2.27.");
          ringF("Outer Radius", "##rout", &rg.outerRadius, 1.0f, 12.0f, "%.2f",
                "Planet radii. Must be larger than the inner radius.");
          if (rg.outerRadius <= rg.innerRadius)
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Outer must exceed inner.");
          ringF("Edge Softness", "##redge", &rg.edgeSoftness, 0.001f, 0.5f, "%.3f",
                "How far the ring fades in at each edge. Real ring edges are "
                "razor sharp - keep this low or it looks airbrushed.");

          PropHeading("Structure");
          ringF("Divisions", "##rgapn", &rg.gapCount, 0.0f, 12.0f, "%.0f",
                "Hard-edged gaps, Cassini-style. This is what makes ONE ring a "
                "whole ring system - you no longer need a second ring to get a gap.");
          ringF("Division Width", "##rgapw", &rg.gapWidth, 0.002f, 0.15f, "%.3f",
                "Widths vary around this: mostly narrow, with the occasional wide one.");
          ringF("Division Depth", "##rgapd", &rg.gapDepth, 0.0f, 1.0f, "%.2f",
                "1 = the gap is empty.");
          ringF("Zone Contrast", "##rzone", &rg.zoneContrast, 0.0f, 1.0f, "%.2f",
                "Broad dense and thin regions across the ring, like Saturn's "
                "faint C ring against its dense B ring. 0 = uniform.");
          ringF("Ringlets", "##rband", &rg.banding, 0.0f, 1.0f, "%.2f",
                "Fine radial texture. 0 = a smooth sheet.");
          ringF("Ringlet Detail", "##rdet", &rg.detail, 0.2f, 4.0f, "%.2f",
                "How fine the ringlets are. Detail below one pixel is filtered "
                "out rather than left to shimmer.");
          ringF("Seed", "##rseed", &rg.seed, 0.0f, 64.0f, "%.0f",
                "Dials a different ring system. Everything above is regenerated.");

          PropHeading("Plane");
          PropLabelAbove("Orientation");
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("Mean plane, Euler X/Y/Z degrees.");
          ui::SliderFloat3("##rorient", &rg.orientation.x, -180.0f, 180.0f, "%.1f");
          ringF("Tilt", "##rtilt", &rg.tilt, -90.0f, 90.0f, "%.1f",
                "Extra tilt about the ring's own axis, on top of the orientation.");
          ringF("Warp", "##rwarp", &rg.warp, -0.5f, 0.5f, "%.3f",
                "Bends the disc out of its plane, growing toward the outer edge.");

          PropHeading("Body");
          ringF("Thickness", "##rthick", &rg.thickness, 0.0005f, 0.5f, "%.4f",
                "Sets how near edge-on the ring goes opaque. Thinner = a harder line.",
                ImGuiSliderFlags_Logarithmic);
          ringF("Vertical Falloff", "##rvfall", &rg.verticalFalloff, 0.0f, 2.0f, "%.2f",
                "How much the ring thickens as it turns edge-on. "
                "0 = not at all, 1 = physically exact, above 1 = exaggerated.");
          ringF("Opacity", "##ropac", &rg.opacity, 0.0f, 3.0f, "%.2f",
                "Optical depth at normal incidence. 1 is about Saturn's dense B "
                "ring. The whole radial profile MULTIPLIES this, so pushing it "
                "well past 1 saturates every gap and ringlet to a flat sheet.");
          if (rg.opacity > 1.8f)
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                               "High: structure is washing out.");
          PropLabelAbove("Colour (inner)");
          ImGui::ColorEdit3("##rcol", &rg.color.x, ImGuiColorEditFlags_Float);
          PropLabelAbove("Colour (outer)");
          if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Colour is mixed across the ring, and thin regions "
                              "desaturate toward grey on their own.");
          ImGui::ColorEdit3("##rcolo", &rg.colorOuter.x, ImGuiColorEditFlags_Float);

          PropHeading("Offset");
          ringF("Eccentricity", "##recc", &rg.eccentricity, 0.0f, 0.6f, "%.3f",
                "Stretches the ring into an ellipse.");
          ringF("Ecc. Direction", "##reccd", &rg.eccentricityAngle, 0.0f, 360.0f, "%.1f",
                "Which way the ellipse points.");
          PropLabelAbove("Centre Offset");
          if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Shifts the ring off the planet centre, in planet radii.");
          ui::SliderFloat3("##rcen", &rg.centerOffset.x, -2.0f, 2.0f, "%.3f");

          ImGui::Spacing();
          if (ImGui::Button("Remove Ring", ImVec2(-FLT_MIN, 0))) removeRing = ri;
        }
        ImGui::PopID();
      }
      if (removeRing >= 0) obj.rings.erase(obj.rings.begin() + removeRing);
      }
    }

    PropNote("Frame: %u / %u", obj.getTimeframe(), obj.getBufferSize());

    PropDivider();
    ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.55f, 0.10f, 0.10f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.75f, 0.20f, 0.20f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.90f, 0.15f, 0.15f, 1.00f)));
    if (ImGui::Button("Delete", ImVec2(-FLT_MIN, 0))) {
      if (cb.deleteObject) cb.deleteObject(selectedIdx);
      selectedIdx = -1;
    }
    ImGui::PopStyleColor(3);
  }

  // ── Camera object ──
  else if (selectedIdx <= -kCameraSelBase) {
    int camIdx = SelectedCameraIndex();
    SceneCamera* cam = (camIdx >= 0 && camIdx < (int)sceneCameras.size())
                       ? &sceneCameras[camIdx] : nullptr;
    if (cam) {
      PropName(cam->name.c_str(), ImVec4(1.0f, 0.86f, 0.5f, 1.0f));
      PropCard();

      char nameBuf[64];
      std::strncpy(nameBuf, cam->name.c_str(), sizeof(nameBuf) - 1);
      nameBuf[sizeof(nameBuf) - 1] = '\0';
      PropLabel("Name");
      if (ui::InputText("##camname", nameBuf, sizeof(nameBuf))) cam->name = nameBuf;

      PropTitle("Transform");

      // Gizmo mode toggles (shared with objects)
      PropLabel("Gizmo");
      PropRight(PropChipWidth("Move") + PropChipWidth("Rotate") + ImGui::GetStyle().ItemSpacing.x);
      PropChip("Move##cgz", &showMoveGizmo);
      ImGui::SameLine();
      PropChip("Rotate##cgz", &showRotateGizmo);

      if (ImGui::Button("Locate##camloc", ImVec2(-FLT_MIN, 0))) {
        // Frame the camera object like any other object (freecam flies to it)
        LocateCamera(cam->position, 0.02f);
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Fly the freecam to this camera object");

      if (ImGui::Button("Match Freecam", ImVec2(-FLT_MIN, 0))) {
        const float r2d = 57.2957795f;
        cam->position   = dvec3(gCamAnchor[0] - cameraTranslate[0],
                                gCamAnchor[1] - cameraTranslate[1],
                                gCamAnchor[2] - cameraTranslate[2]);
        cam->rotationDeg = { pitch * r2d, rotation * r2d, roll * r2d };
        cam->fov        = zoom;
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Snap this camera to the current freecam view");

      PropLabelAbove("Position (AU)");
      double cpp[3] = { cam->position.x, cam->position.y, cam->position.z };
      if (gizmoDragging && gizmoDragKind == 0) ImGui::PushID(ImGui::GetFrameCount());
      if (ImGui::DragScalarN("##campos", ImGuiDataType_Double, cpp, 3, 0.01f,
                             nullptr, nullptr, "%.4g")) {
        cam->position = { cpp[0], cpp[1], cpp[2] };
      }
      if (gizmoDragging && gizmoDragKind == 0) ImGui::PopID();

      PropLabelAbove("Rotation (deg)");
      float crr[3] = { cam->rotationDeg.x, cam->rotationDeg.y, cam->rotationDeg.z };
      if (gizmoDragging && gizmoDragKind == 1) ImGui::PushID(ImGui::GetFrameCount());
      if (ui::DragFloat3("##camrot", crr, 0.5f, 0.0f, 0.0f, "%.1f")) {
        cam->rotationDeg = { std::fmod(crr[0], 360.0f), std::fmod(crr[1], 360.0f),
                             std::fmod(crr[2], 360.0f) };
      }
      if (gizmoDragging && gizmoDragKind == 1) ImGui::PopID();

      PropLabel("Field of View");
      ui::SliderFloat("##camfov", &cam->fov, 1.0f, 120.0f, "%.1f deg");

      PropDivider();
      ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.55f, 0.10f, 0.10f, 1.00f)));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.75f, 0.20f, 0.20f, 1.00f)));
      if (ImGui::Button("Delete", ImVec2(-FLT_MIN, 0))) {
        sceneCameras.erase(sceneCameras.begin() + camIdx);
        if (secondaryCameraSource == camIdx) secondaryCameraSource = -1;
        else if (secondaryCameraSource > camIdx) --secondaryCameraSource;
        selectedIdx = -1;
      }
      ImGui::PopStyleColor(2);
    }
  }

  // ── Cloud ──
  else if (selectedIdx <= -2) {
    int cloudIdx = -(selectedIdx + 2);
    CloudObject* cloud = (cloudIdx >= 0 && cloudIdx < (int)clouds.size()) ? clouds[cloudIdx].get() : nullptr;
    if (cloud) {
      // Sync cloudForm when the selected cloud changes
      if (cloudIdx != lastCloudIdx) {
        cloudForm.renderMode         = cloud->renderMode;
        cloudForm.nebulaScatterScale = cloud->nebulaScatterScale;
        cloudForm.particleSizeSpread = cloud->particleSizeSpread;
        cloudForm.temperature        = cloud->temperature;
        cloudForm.computeMethod      = static_cast<int>(cloud->computeMethod);
        cloudForm.theta              = cloud->barnesHutTheta;
        cloudForm.useDarkMatterHalo  = cloud->useDarkMatterHalo;
        cloudForm.formationFile      = cloud->formationFile;
        cloudForm.scale              = cloud->scale;
        lastCloudIdx = cloudIdx;
      }

      // Show WHICH cloud is being edited — with hundreds of near-identical
      // galaxies, "Cloud 12" alone can hide an inspector/selection mismatch.
      if (IsFrame(selectedIdx)) FrameDotInline();
      char title[160];
      if (!cloud->name.empty()) std::snprintf(title, sizeof(title), "%s  (Cloud %d)", cloud->name.c_str(), cloudIdx);
      else                      std::snprintf(title, sizeof(title), "Cloud %d", cloudIdx);
      PropName(title, ImVec4(0.90f, 0.75f, 0.40f, 1.00f));
      PropCard();

      // Name and description — the same two fields an object has.
      {
        char nameBuf[128];
        std::strncpy(nameBuf, cloud->name.c_str(), sizeof(nameBuf) - 1);
        nameBuf[sizeof(nameBuf) - 1] = '\0';
        PropLabel("Name");
        if (ui::InputTextWithHint("##cloudname", "Name", nameBuf, sizeof(nameBuf))) {
          RenameKeyTies(physicsObjects, clouds, selectedIdx, nameBuf);
          cloud->name = nameBuf;
          if (IsFrame(selectedIdx)) explorePlayCloudName = cloud->name;
        }
        PropLabelAbove("Description");
        char descBuf[2048];
        std::strncpy(descBuf, cloud->description.c_str(), sizeof(descBuf) - 1);
        descBuf[sizeof(descBuf) - 1] = '\0';
        if (ui::InputTextMultiline("##clouddesc", descBuf, sizeof(descBuf), ImVec2(-FLT_MIN, Em(72))))
          cloud->description = descBuf;
        bool asFrame = IsFrame(selectedIdx);
        if (PropCheckbox("Reference frame##cframe", &asFrame)) SetReferenceFrame(physicsObjects, clouds, selectedIdx, asFrame);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kFrameTip);
        ImGui::Spacing();
      }

      if (cloud->renderedObject.isGalaxy) {
        ImGui::Text("Stars: %d", cloud->renderedObject.galaxyFullStars);
        // Make the promote/demote state visible: "did it work?" should never
        // require guessing from the render.
        if (!cloud->renderedObject.isStarfield)
          ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.55f, 1.0f),
                             "Promoted: %d live particles (physics-ready)",
                             cloud->renderedObject.simulatableParticleCount());
        else if (cloud->renderedObject.simulatableParticleCount() > 0)
          ImGui::TextColored(ImVec4(0.55f, 0.75f, 0.95f, 1.0f),
                             "Simulated data, rendered as LOD chunks");
        else
          PropNote("Detail: %d built at this distance",
                              cloud->renderedObject.galaxyStarCount);
      } else {
        ImGui::Text("Active: %d particles", cloud->particleCount());
      }
      PropNote("Frame: %u / %u", cloud->getTimeframe(), cloud->getBufferSize());
      ImGui::Spacing();

      if (ImGui::Button("Locate##ciloc", ImVec2(-FLT_MIN, 0))) {
        dvec3 center; double radius = 1.0;
        cloud->boundsEstimate(center, radius);
        LocateCamera(center, (float)radius);   // world coords: works at any distance
      }
      if (ImGui::Button("Bring to me##cbring", ImVec2(-FLT_MIN, 0)))
        BringToCamera(nullptr, cloud);

      // Simulate physics: when off, the cloud centre is driven by timeline
      // keyframes (capture with C) instead of particle gravity. A galaxy is
      // PROMOTED to real particles when this turns on (see materializeGalaxy);
      // a catalogue starfield has no recipe or velocities, so it cannot
      // simulate and the checkbox is disabled rather than silently inert.
      const bool catalogueSf = cloud->renderedObject.isStarfield &&
                               !cloud->renderedObject.isGalaxy &&
                               cloud->renderedObject.simulatableParticleCount() == 0;
      ImGui::BeginDisabled(catalogueSf);
      if (PropCheckbox("Simulate physics##csim", &cloud->simulatePhysics)) {
        cloud->clearRecording();
      }
      ImGui::EndDisabled();
      if (catalogueSf && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Star catalogues carry no velocities - physics needs a\ngenerated galaxy or a procedural cloud.");
      if (!catalogueSf && !cloud->simulatePhysics)
        PropNote("Keyframed — press C to capture at the playhead");

      // ── Dynamics: what the current step can do with this cloud ──
      if (cloud->simulatePhysics && cloud->renderedObject.simulatableParticleCount() > 0) {
        const double dt = units::kDtYears * (double)simSpeed;
        const double T  = cloud->dynT;
        PropNote("Dynamics");
        if (T > 0.0) {
          const double steps = T / dt;
          ImGui::Text("Dynamical time %s   %.0f steps per orbit", units::FormatTimeYears(T).c_str(), steps);
          if (cloud->dynRigid)
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.35f, 1.0f),
                               "Rigid at this step: particles frozen, moves as one body");
          else
            PropNote("Integrated (particles simulate)");
        }
        // Halo: the declared field that holds the galaxy together.
        {
          RenderedObject& hro = cloud->renderedObject;
          float vf = hro.haloVFlat, rc = hro.haloRCore;
          ImGui::AlignTextToFramePadding();
          ImGui::Text("Halo");
          ImGui::SameLine();
          ImGui::SetNextItemWidth(Em(70));
          if (ui::DragFloat("##halov", &vf, 0.1f, 0.0f, 1.0e4f, "v %.3g", ImGuiSliderFlags_Logarithmic)) hro.haloVFlat = std::max(vf, 0.0f);
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("Flat rotation speed the halo enforces (AU/yr). 0 = no halo.");
          ImGui::SameLine();
          ImGui::SetNextItemWidth(Em(84));
          if (ui::DragFloat("##halor", &rc, 0.1f, 0.0f, 1.0e12f, "rc %.3g", ImGuiSliderFlags_Logarithmic)) hro.haloRCore = std::max(rc, 0.0f);
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("Core radius the curve rises over (AU).");
          ImGui::SameLine();
          if (ImGui::Button("Fit##halofit")) { cloud->fitHaloFromVelocities(); cloud->clearRecording(); }
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("Fit v_flat and rc to this cloud's own tangential speeds.\nClears the recording.");
        }
        const double q = cloud->virialRatio();
        if (q > 0.0) {
          const char* verdict = (q > 1.5) ? "unbound: flies apart"
                              : (q < 0.67) ? "over-bound: collapses" : "roughly balanced";
          ImGui::Text("v / v_circ = %.3g  (%s)", q, verdict);
          if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Median particle speed over the circular speed the cloud's own\n"
                              "mass gives at its median radius. 1 = the velocities match the gravity.");
          if (std::fabs(q - 1.0) > 0.1) {
            if (ImGui::Button("Virialize masses##cvir", ImVec2(-FLT_MIN, 0))) {
              cloud->virializeMasses();
              cloud->clearRecording();
            }
            if (ImGui::IsItemHovered())
              ImGui::SetTooltip("Scale every particle's mass by %.3g so the gravity matches\n"
                                "the velocities and the cloud holds together. Clears the recording.", q * q);
          }
        }
      }

      // Position (AU) — cloud centre. Numeric field always works even when the
      // centre is at galactic distance (gizmo would be unreachable there).
      PropLabelAbove("Position (AU)");
      double cp[3] = { cloud->position.x, cloud->position.y, cloud->position.z };
      if (gizmoDragging && gizmoDragKind == 0) ImGui::PushID(ImGui::GetFrameCount());
      if (ImGui::DragScalarN("##cipos", ImGuiDataType_Double, cp, 3, 0.05f,
                             nullptr, nullptr, "%.4g")) {
        cloud->position = dvec3{ cp[0], cp[1], cp[2] };
      }
      if (gizmoDragging && gizmoDragKind == 0) ImGui::PopID();

      // Rotation (Euler X/Y/Z degrees) — spins the whole particle cloud
      PropLabelAbove("Rotation (deg)");
      float crot[3] = { cloud->rotationDeg.x, cloud->rotationDeg.y, cloud->rotationDeg.z };
      if (gizmoDragging && gizmoDragKind == 1) ImGui::PushID(ImGui::GetFrameCount());
      if (ui::DragFloat3("##cirot", crot, 0.5f, 0.0f, 0.0f, "%.1f")) {
        cloud->rotationDeg = { std::fmod(crot[0], 360.0f),
                               std::fmod(crot[1], 360.0f),
                               std::fmod(crot[2], 360.0f) };
      }
      if (gizmoDragging && gizmoDragKind == 1) ImGui::PopID();

      // ── Formation file selector ──
      PropTitle("Formation");

      static std::vector<std::string> inspFormFiles;
      static bool inspScanned = false;
      if (!inspScanned) { inspFormFiles = ScanFormationFiles(); inspScanned = true; }
      if (ImGui::Button("Rescan##ci_rescan")) { inspFormFiles = ScanFormationFiles(); }
      ImGui::SameLine();
      ImGui::TextDisabled("(%zu files)", inspFormFiles.size());

      int formIdx = -1;
      for (int i = 0; i < (int)inspFormFiles.size(); i++) {
        if (inspFormFiles[i] == cloudForm.formationFile) { formIdx = i; break; }
      }
      const char* previewStr = (formIdx >= 0) ? inspFormFiles[formIdx].c_str() : "Procedural";
      PropLabel("File");
      if (ui::BeginCombo("##ci_form", previewStr, true)) {
        if (ui::Option("Procedural", formIdx < 0)) {
          cloudForm.formationFile.clear();
          formIdx = -1;
        }
        for (int i = 0; i < (int)inspFormFiles.size(); i++) {
          bool sel = (formIdx == i);
          if (ui::Option(inspFormFiles[i].c_str(), sel)) {
            cloudForm.formationFile = inspFormFiles[i];
            formIdx = i;
          }
        }
        ui::EndCombo();
      }


      // ── Procedural-only controls ──
      if (cloudForm.formationFile.empty()) {
        ui::SliderInt("Count##ci", &cloudForm.count, 100, 5000);
        PropLabelAbove("Spawn Radius");
        float cs[3] = { cloudForm.sizeX, cloudForm.sizeY, cloudForm.sizeZ };
        if (ui::DragFloat3("##cisz", cs, 0.1f, 0.5f, 10.f, "%.1f")) {
          cloudForm.sizeX = cs[0]; cloudForm.sizeY = cs[1]; cloudForm.sizeZ = cs[2];
        }
        ImGui::Spacing();
      } else {
        PropLabel("Scale");
        ui::DragFloat("##ci_scale", &cloudForm.scale, 0.05f, 0.1f, 20.f, "%.2fx");
        PropNote("Velocities adjusted for correct orbits");
        PropNote("(Needs Respawn to apply)");
        ImGui::Spacing();
      }

      // ── Compute method ──
      PropTitle("Physics");
      const char* methodItems[] = { "CPU", "Barnes-Hut GPU" };
      PropLabel("Method");
      if (ui::Combo("##ci_method", &cloudForm.computeMethod, methodItems, 2)) {
        cloud->computeMethod = static_cast<CloudComputeMethod>(cloudForm.computeMethod);
      }

      if (cloudForm.computeMethod == 1) {
        PropLabel("Theta");
        if (ui::SliderFloat("##Theta##ci", &cloudForm.theta, 0.1f, 1.0f, "%.2f")) {
          cloud->barnesHutTheta = cloudForm.theta;
        }
        PropNote("Lower = more accurate, slower. >1 clusters stars on a grid.");
      }

      if (PropCheckbox("Dark matter halo##ci", &cloudForm.useDarkMatterHalo))
        cloud->useDarkMatterHalo = cloudForm.useDarkMatterHalo;
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Invisible heavy particles that reproduce the rotation curve, so the\n"
                          "galaxy stays bound and two galaxies collide/merge realistically.\n"
                          "Drawn as gray dots in this debug view only; hidden in the pretty view.\n"
                          "On by default; turn off for a plain cloud that needs no halo. (GPU physics)");


      // ── Appearance ──
      PropTitle("Appearance");

      const char* renderModeItems[] = { "Points", "Nebula" };
      PropLabel("Render as");
      if (ui::Combo("##ci_rendermode", &cloudForm.renderMode, renderModeItems, 2)) {
        cloud->renderMode = cloudForm.renderMode;
      }

      if (cloudForm.renderMode == 1) {
        PropLabel("Density");
        if (ui::SliderFloat("##ci_nebula", &cloudForm.nebulaScatterScale, 0.001f, 2.0f, "%.3f")) {
          cloud->nebulaScatterScale = cloudForm.nebulaScatterScale;
        }
        PropLabel("Clumpiness");
        if (ui::SliderFloat("##ci_spread", &cloudForm.particleSizeSpread, 0.0f, 1.0f, "%.2f")) {
          cloud->particleSizeSpread = cloudForm.particleSizeSpread;
          rtDirty = true;
        }
      }

      PropLabel("Temperature");
      ImGui::SetNextItemWidth(-(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x));
      if (ui::SliderFloat("##ci_temp", &cloudForm.temperature, 1000.f, 30000.f, "%.0f K")) {
        cloud->temperature = cloudForm.temperature;
      }
      float cr, cg, cb_;
      BlackbodyColor(cloudForm.temperature, cr, cg, cb_);
      ImGui::SameLine();
      ImGui::ColorButton("##ci_bb", ImVec4(cr, cg, cb_, 1.f), ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));

      // ── How this cloud is drawn ──
      // Plain settings of the cloud, like its temperature. There is no project
      // -wide copy of these any more; each cloud has its own. (A cloud that
      // has never been touched still reads the values its project was saved
      // with, which is what keeps older projects looking as they did.)
      {
        CloudLook& lk = cloud->renderedObject.look;
        int nRows = 0;
        const CloudLookRow* rowsL = CloudLookRows(nRows);
        for (int ri = 0; ri < nRows; ++ri) {
          const CloudLookRow& r = rowsL[ri];
          if (r.head) PropHeading(r.head);
          ImGui::PushID(r.key);
          PropLabel(r.label);
          float val = LookValue(cloud->renderedObject, r.key);
          bool changed = false;
          if (r.fmt == 0) {
            float n = std::clamp((val - r.lo) / (r.hi - r.lo), 0.0f, 1.0f);
            if (ui::SliderFloat("##v", &n, 0.0f, 1.0f, "%.2f")) { val = r.lo + n * (r.hi - r.lo); changed = true; }
          } else {
            changed = ui::SliderFloat("##v", &val, r.lo, r.hi, r.key == CloudLook::StarFieldOffset ? "%+.1f stops" : "%.1f stops");
          }
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", r.tip);
          if (changed) { lk.set(r.key, std::clamp(val, r.lo, r.hi)); rtDirty = true; }
          ImGui::PopID();
        }
      }

      PropDivider();

      if (ImGui::Button("Respawn", ImVec2(-FLT_MIN, 0))) {
        cloudForm.enabled = true;
        if (cb.respawnCloud) cb.respawnCloud(cloudIdx, cloudForm);
        lastCloudIdx = -99; // force re-sync after respawn
      }
      ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.55f, 0.10f, 0.10f, 1.00f)));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.75f, 0.20f, 0.20f, 1.00f)));
      ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.90f, 0.15f, 0.15f, 1.00f)));
      if (ImGui::Button("Remove", ImVec2(-FLT_MIN, 0))) {
        if (cb.deleteCloud) cb.deleteCloud(cloudIdx);
        selectedIdx = -1;
        lastCloudIdx = -99;
      }
      ImGui::PopStyleColor(3);
    }
  }

  // ── Nothing selected ──
  else {
    PropNote("Select an object to inspect.");
  }

  EndPanel(kPanRight);
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawQuitDialog — "Save before quitting?" modal
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DrawQuitDialog(const SceneCallbacks& cb) {
  if (!showQuitDialog) return;

  ImGuiIO& io = ImGui::GetIO();
  ImVec2 centre(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
  ImGui::SetNextWindowPos(centre, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize
                         | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings;
  // As large as what is in it: the question, and three equal buttons under it.
  const float pad = std::floor(Em(16.0f)), gap = std::floor(Em(8.0f));
  const ImVec2 bs(std::floor(Em(108.0f)), std::floor(Em(34.0f)));
  const float row = bs.x * 3.0f + gap * 2.0f;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
  ImGui::Begin("##quitdialog", nullptr, flags);
  ImGui::PopStyleVar();
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, pad));

  {
    const char* q = "Save before quitting?";
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 17.0f / 14.0f);
    ImGui::SetCursorPosX(std::floor(pad + (row - ImGui::CalcTextSize(q).x) * 0.5f));
    ImGui::TextUnformatted(q);
    ImGui::PopFont();
  }

  if (ImGui::Button("Save & Quit", bs)) {
    if (cb.saveProject) cb.saveProject();
    quitConfirmed = true;
    showQuitDialog = false;
  }
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.55f, 0.10f, 0.10f, 1.00f)));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.75f, 0.20f, 0.20f, 1.00f)));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.90f, 0.15f, 0.15f, 1.00f)));
  if (ImGui::Button("Quit", bs)) {
    quitConfirmed = true;
    showQuitDialog = false;
  }
  ImGui::PopStyleColor(3);
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(0.93f, 0.74f, 0.20f, 1.00f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.00f, 0.82f, 0.32f, 1.00f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive,  ImVec4(0.82f, 0.63f, 0.12f, 1.00f));
  ImGui::PushStyleColor(ImGuiCol_Text,          ImVec4(0.10f, 0.08f, 0.02f, 1.00f));
  if (ImGui::Button("Cancel", bs)) showQuitDialog = false;
  ImGui::PopStyleColor(4);
  ImGui::PopStyleVar();

  ImGui::End();
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawGhostObject — overlaid text hint while in drag-place mode
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DrawGhostObject() {
  ImGuiIO& io = ImGui::GetIO();
  ImDrawList* dl = SceneDrawList();

  // Draw a circle at mouse position as visual ghost indicator
  ImVec2 mp = io.MousePos;
  dl->AddCircle(mp, 18.f, IM_COL32(100, 200, 255, 200), 32, 2.0f);
  dl->AddCircleFilled(mp, 6.f, IM_COL32(100, 200, 255, 120));

  // Label
  dl->AddText(ImVec2(mp.x + 22, mp.y - 8),
              IM_COL32(200, 240, 255, 220),
              spawnForm.name);
}

// ─────────────────────────────────────────────────────────────────────────────
// UpdateGhostDrag — returns true when object is placed (left-click in viewport)
// ─────────────────────────────────────────────────────────────────────────────
bool Renderer::UpdateGhostDrag(SpawnFormState& form) {
  if (!ghostDragActive) return false;

  ImGuiIO& io = ImGui::GetIO();

  // Cancel with Escape
  if (glfwGetKey(window, GLFW_KEY_ESCAPE) == GLFW_PRESS) {
    ghostDragActive = false;
    return false;
  }

  // Map screen mouse pos → approximate world XY on a fixed Z plane (Z = -3)
  // NDC: [-1,1] range
  float ndcX = (io.MousePos.x / io.DisplaySize.x) * 2.f - 1.f;
  float ndcY = 1.f - (io.MousePos.y / io.DisplaySize.y) * 2.f;

  // Rough inverse: scale by frustum half-size at z plane using current FOV
  float zPlane    = (float)(gCamAnchor[2] - cameraTranslate[2]) + (-3.f);
  float halfH     = std::tan(zoom * 0.5f * 3.14159265f / 180.0f) * std::abs(zPlane);
  float aspect    = (fbHeight > 0) ? (float)fbWidth / (float)fbHeight : 1.f;

  ghostX = (float)(gCamAnchor[0] - cameraTranslate[0]) + ndcX * halfH * aspect;
  ghostY = (float)(gCamAnchor[1] - cameraTranslate[1]) + ndcY * halfH;
  ghostZ = -3.f;  // fixed depth plane

  // Place on left click (when the click lands on the 3D scene)
  bool sceneClickable = editorViewport ? viewportHovered : !io.WantCaptureMouse;
  if (sceneClickable && ImGui::IsMouseClicked(0)) {
    form.posX = ghostX;
    form.posY = ghostY;
    form.posZ = ghostZ;
    form.placeInFront = false;   // dragging IS the placement
    ghostDragActive = false;
    return true; // signal: spawn the object
  }
  return false;
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawObjectHighlight — white outline + name/distance label for one object
// ─────────────────────────────────────────────────────────────────────────────
// Convex hull (Andrew's monotone chain) of the cloud's particles projected to
// the screen — subsampled to ~400 points, pure CPU. Hugs the cloud's actual
// silhouette (a tilted galaxy yields its ellipse), and doubles as an exact
// pick region so clicks on empty sky near the cloud don't select it.
static std::vector<ImVec2> ScreenHull(std::vector<ImVec2>& pts);

std::vector<ImVec2> Renderer::CloudScreenHull(CloudObject& c) {
  std::vector<ImVec2> pts;

  if (c.renderedObject.isStarfield && !c.renderedObject.starChunks.empty()) {
    // Starfields keep no CPU particle copy — hull the projected corners of
    // each chunk's cube instead (rotated with the cloud, differenced in
    // double inside WorldToScreen). Coarser than a particle silhouette but
    // an honest pick region, and it makes galaxies clickable at all.
    double Rd[9];
    bool rot = (c.rotationDeg.x != 0.0f || c.rotationDeg.y != 0.0f || c.rotationDeg.z != 0.0f);
    if (rot) EulerDegToMat3d(c.rotationDeg, Rd);
    pts.reserve(c.renderedObject.starChunks.size() * 8);
    for (const auto& sc : c.renderedObject.starChunks) {
      for (int k = 0; k < 8; ++k) {
        double x = sc.center.x + ((k & 1) ? sc.extent : -sc.extent);
        double y = sc.center.y + ((k & 2) ? sc.extent : -sc.extent);
        double z = sc.center.z + ((k & 4) ? sc.extent : -sc.extent);
        if (rot) {
          double rx = Rd[0]*x + Rd[1]*y + Rd[2]*z;
          double ry = Rd[3]*x + Rd[4]*y + Rd[5]*z;
          double rz = Rd[6]*x + Rd[7]*y + Rd[8]*z;
          x = rx; y = ry; z = rz;
        }
        float sx, sy;
        if (WorldToScreen({c.position.x + x, c.position.y + y, c.position.z + z}, sx, sy))
          pts.push_back(ImVec2(sx, sy));
      }
    }
    if (pts.size() < 3) { pts.clear(); return pts; }
  } else {
  const std::vector<float>& P = c.renderedObject.cloudLocalPositions();
  size_t n = P.size() / 3;
  if (n < 3) return pts;

  bool rot = (c.rotationDeg.x != 0.0f || c.rotationDeg.y != 0.0f || c.rotationDeg.z != 0.0f);
  const float d2r = 0.01745329252f;
  float ca=std::cos(c.rotationDeg.x*d2r), sa=std::sin(c.rotationDeg.x*d2r);
  float cb=std::cos(c.rotationDeg.y*d2r), sb=std::sin(c.rotationDeg.y*d2r);
  float cc=std::cos(c.rotationDeg.z*d2r), sc=std::sin(c.rotationDeg.z*d2r);
  float R[9] = { cc*cb, cc*sb*sa-sc*ca, cc*sb*ca+sc*sa,
                 sc*cb, sc*sb*sa+cc*ca, sc*sb*ca-cc*sa,
                 -sb,   cb*sa,          cb*ca };

  size_t step = std::max<size_t>(n / 400, 1);
  pts.reserve(n / step + 1);
  for (size_t i = 0; i < n; i += step) {
    float x = P[i*3], y = P[i*3+1], z = P[i*3+2];
    if (rot) {
      float ox = R[0]*x + R[1]*y + R[2]*z;
      float oy = R[3]*x + R[4]*y + R[5]*z;
      float oz = R[6]*x + R[7]*y + R[8]*z;
      x = ox; y = oy; z = oz;
    }
    float sx, sy;
    if (WorldToScreen({c.position.x + x, c.position.y + y, c.position.z + z}, sx, sy))
      pts.push_back(ImVec2(sx, sy));
  }
  if (pts.size() < 3) { pts.clear(); return pts; }
  }

  return ScreenHull(pts);
}

// Convex hull of points on screen (monotone chain).
static std::vector<ImVec2> ScreenHull(std::vector<ImVec2>& pts) {
  std::sort(pts.begin(), pts.end(), [](const ImVec2& a, const ImVec2& b) {
    return a.x < b.x || (a.x == b.x && a.y < b.y);
  });
  auto cross = [](const ImVec2& o, const ImVec2& a, const ImVec2& b) {
    return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
  };
  std::vector<ImVec2> hull(2 * pts.size());
  size_t k = 0;
  for (size_t i = 0; i < pts.size(); ++i) {                     // lower
    while (k >= 2 && cross(hull[k-2], hull[k-1], pts[i]) <= 0) k--;
    hull[k++] = pts[i];
  }
  for (size_t i = pts.size() - 1, t = k + 1; i-- > 0; ) {       // upper
    while (k >= t && cross(hull[k-2], hull[k-1], pts[i]) <= 0) k--;
    hull[k++] = pts[i];
  }
  hull.resize(k > 1 ? k - 1 : 0);
  return hull;
}

void Renderer::DrawCloudHighlight(CloudObject& c) {
  std::vector<ImVec2> hull = CloudScreenHull(c);
  if (hull.size() < 3) return;
  ImDrawList* dl = SceneDrawList();
  dl->AddPolyline(hull.data(), (int)hull.size(), IM_COL32(255, 255, 255, 170),
                  ImDrawFlags_Closed, 1.5f);
}

bool Renderer::PiecesOutline(const PhysicsObject& obj, std::vector<ImVec2>& out, float& cx, float& cy, float& rad, float pad) {
  out.clear();
  if (!InPieces(obj.renderedObject)) return false;
  static std::vector<dvec3> off;
  if (!collision::Outline(obj, exploreLockObj, off)) return false;
  const dvec3 rel = CameraRelative(obj.data.position, obj.localOffset);
  std::vector<ImVec2> pts; pts.reserve(off.size());
  for (const dvec3& d : off) { float sx, sy; if (RelToScreen(rel + d, sx, sy)) pts.push_back(ImVec2(sx, sy)); }
  if (pts.size() < 3) return false;
  out = ScreenHull(pts);
  if (out.size() < 3) return false;
  cx = cy = 0.0f;
  for (const ImVec2& p : out) { cx += p.x; cy += p.y; }
  cx /= (float)out.size(); cy /= (float)out.size();
  rad = 0.0f;
  for (ImVec2& p : out) {          // a few pixels out from the matter, as the circle stood off a whole planet
    const float dx = p.x - cx, dy = p.y - cy, d = std::sqrt(dx * dx + dy * dy);
    if (d > 1e-3f) { p.x += dx / d * pad; p.y += dy / d * pad; }
    rad = std::max(rad, d + pad);
  }
  return true;
}

void Renderer::DrawObjectHighlight(PhysicsObject& obj, bool frame) {
  // The BODY, not its frame origin: a planet's origin is its star, so reading
  // data.position drew the planet's name and selection ring on top of the star
  // and reported the distance to the star.
  const dvec3 rel = CameraRelative(obj.data.position, obj.localOffset);
  float bx, by;
  if (!RelToScreen(rel, bx, by)) return;

  ImDrawList* dl = SceneDrawList();

  float effR = obj.renderRadius() * activeSizeExag();
  if (obj.shaderType == ObjectType::BlackHole)
    effR = std::max(effR, obj.schwarzschildRadius * 2.6f);

  // A planet in pieces: round its matter as it is now, not the sphere it was.
  static std::vector<ImVec2> hull;
  float hx, hy, hr;
  const bool pieces = PiecesOutline(obj, hull, hx, hy, hr, 6.0f);
  // Screen radius: project a point one visual radius along camera-right
  float circR = 14.0f;
  float esx, esy;
  if (RelToScreen({rel.x + camMatrix[0]*effR,
                   rel.y + camMatrix[1]*effR,
                   rel.z + camMatrix[2]*effR}, esx, esy)) {
    float dx = esx - bx, dy = esy - by;
    circR = std::max(std::sqrt(dx*dx + dy*dy) + 6.0f, 14.0f);
  }
  if (pieces) {
    bx = hx; by = hy; circR = std::max(hr, 14.0f);     // no ring round a planet in pieces: its name over its matter
  } else
    dl->AddCircle({bx, by}, circR, IM_COL32(255, 255, 255, 200), 48, 1.5f);

  // Live camera distance (display scale: 1 world unit = 200,000 km,
  // which makes the default Earth ~5,600 km in radius)
  const double au = std::sqrt(rel.x*rel.x + rel.y*rel.y + rel.z*rel.z);

  char label[160];
  snprintf(label, sizeof(label), "%s · %s", obj.name.c_str(),
           units::FormatDistanceAU(au).c_str());

  ImVec2 ts = ImGui::CalcTextSize(label);
  ImVec2 tp = {bx - ts.x * 0.5f, by - circR - ts.y - 6.0f};
  dl->AddText({tp.x + 1, tp.y + 1}, IM_COL32(0, 0, 0, 200), label);
  dl->AddText(tp, IM_COL32(255, 255, 255, 235), label);
  if (frame) FrameDot(dl, ImVec2(tp.x - Em(9), tp.y + ts.y * 0.5f), Em(4));
}

// ─────────────────────────────────────────────────────────────────────────────
// LocateCamera — teleport in front of a target, facing it.
// Approaches along the current camera→target line so context is kept.
// ─────────────────────────────────────────────────────────────────────────────
dvec3 Renderer::CameraFramingPosition(double radius) const {
  // True camera position = anchor - local translate (see renderedObject.h).
  const dvec3 camPos{ gCamAnchor[0] - cameraTranslate[0],
                      gCamAnchor[1] - cameraTranslate[1],
                      gCamAnchor[2] - cameraTranslate[2] };
  const vec3 f = CameraForward();
  // Same framing LocateCamera uses. The floor is an absolute one, NOT the
  // current near plane: in a universe the near plane sits at its 0.05 AU cap
  // (nothing planet-sized is nearby yet), and flooring on that would park a
  // true-scale planet 0.05 AU away, i.e. 0.03 degrees wide — invisible, the
  // very problem this is meant to solve. The scene-scale rule re-derives the
  // near plane from whatever is nearest, so any distance settles correctly.
  const double dist = std::max(radius * 5.7, 1.0e-5);
  // ANCHOR-RELATIVE. Adding the standoff to an absolute camera position rounds
  // it away entirely out in a universe (0.5 AU per double step at 2e15 AU), so
  // the caller gets the small local part and pairs it with gCamAnchor.
  (void)camPos;
  return dvec3{ -cameraTranslate[0] + (double)f.x * dist,
                -cameraTranslate[1] + (double)f.y * dist,
                -cameraTranslate[2] + (double)f.z * dist };
}

void Renderer::BringToCamera(PhysicsObject* obj, CloudObject* cloud) {
  exploreLockHasLast = false;          // if it is the reference frame, it comes here without taking the camera along
  if (obj) {
    float effR = obj->renderRadius() * activeSizeExag();
    if (obj->shaderType == ObjectType::BlackHole)
      effR = std::max(effR, obj->schwarzschildRadius * 2.6f);
    // Put it in the CAMERA's frame: origin at the anchor, the exact standoff in
    // the offset. Collapsing the two into one absolute double would quantise it
    // to half an AU out in a universe — twelve thousand planet radii.
    const dvec3 local = CameraFramingPosition(effR);
    obj->data.position = dvec3{gCamAnchor[0], gCamAnchor[1], gCamAnchor[2]};
    obj->localOffset   = local;
    obj->renderedObject.coordinates = obj->data.position;
    obj->renderedObject.localOffset = obj->localOffset;
    ClampNearPlaneFor(effR);
  } else if (cloud) {
    // A cloud's origin is not necessarily its visual centre, so frame the
    // CENTRE and move the origin by the same delta.
    dvec3 cen; double rad = 1.0;
    cloud->boundsEstimate(cen, rad);
    // CameraFramingPosition is anchor-relative, so rebuild the absolute target
    // here. A cloud is millions of AU across; half an AU of rounding on its
    // origin is nothing, unlike a planet.
    const dvec3 local = CameraFramingPosition(rad);
    const dvec3 target{ gCamAnchor[0] + local.x,
                        gCamAnchor[1] + local.y,
                        gCamAnchor[2] + local.z };
    cloud->position = dvec3{ cloud->position.x + (target.x - cen.x),
                             cloud->position.y + (target.y - cen.y),
                             cloud->position.z + (target.z - cen.z) };
    cloud->renderedObject.coordinates = cloud->position;
    ClampNearPlaneFor(rad);
  }
}

// The object arrives THIS frame, but the near plane was computed from the
// scene as it was BEFORE it moved — so pull it in now, or the thing you just
// summoned is clipped for a frame.
void Renderer::UseFixedUiState(const char* iniPath) {
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;                  // never write the layout back
  if (iniPath) ImGui::LoadIniSettingsFromDisk(iniPath);
}

void Renderer::ClampNearPlaneFor(double radius) {
  const double dist = std::max(radius * 5.7, 1.0e-8);
  RenderedObject::sZNear = (float)std::clamp((dist - radius) * 0.1, 1e-9, 0.05);
}

void Renderer::LocateCamera(dvec3 target, float effRadius) {
  LocateCameraOn(target, dvec3{0.0, 0.0, 0.0}, effRadius);
}

// Frame a body given as frame ORIGIN + exact local offset, never collapsed.
//
// Collapsing them into one absolute position is what made locating a planet
// show empty space. `origin + offset` at 2e15 AU rounds to the nearest 0.5 AU,
// so anchoring the camera on that value left the planet up to half an AU from
// where the camera thought it was — two thousand times further than the
// standoff — and it rendered off-screen. A star survived it only because it is
// a hundred times larger than its own standoff.
//
// Everything below stays in small, exact quantities: the anchor lands on the
// origin (a stored double, exact), and the offset plus the standoff go into the
// local translate, where they keep full precision at any distance.
void Renderer::LocateCameraOn(dvec3 origin, dvec3 offset, float effRadius) {
  invalidateZoomAnchor();   // camera teleported → re-anchor the reversible zoom
  LocatePose p;
  ComputeLocatePose(origin, offset, effRadius, p);
  gCamAnchor[0] = p.anchor[0]; gCamAnchor[1] = p.anchor[1]; gCamAnchor[2] = p.anchor[2];
  cameraTranslate[0] = p.translate[0];
  cameraTranslate[1] = p.translate[1];
  cameraTranslate[2] = p.translate[2];
  rotation = p.rotation;
  pitch    = p.pitch;
  roll     = 0.0f;
  syncMatrixFromEuler();
  zoom = p.zoom;
  rtDirty = true;
}

// The pose LocateCameraOn applies, computed without touching the camera, so the
// Explore search can render "what Travel would show" from it.
void Renderer::ComputeLocatePose(dvec3 origin, dvec3 offset, float effRadius, LocatePose& out) const {
  // The floor was 1e-4 AU (15 000 km), which left a small moon a dot in the
  // middle of the frame. 1e-8 only guards against a zero radius.
  double dist = std::max((double)effRadius * 5.7, 1e-8);

  // Vector from the body to the camera, built without ever forming an absolute
  // position: (anchor - origin) is a difference of two nearby large doubles,
  // which is exact; everything else is small.
  dvec3 back{ (gCamAnchor[0] - origin.x) - cameraTranslate[0] - offset.x,
              (gCamAnchor[1] - origin.y) - cameraTranslate[1] - offset.y,
              (gCamAnchor[2] - origin.z) - cameraTranslate[2] - offset.z };
  double blen = getLength(back);
  dvec3 b = (blen > 1e-9) ? dvec3{back.x/blen, back.y/blen, back.z/blen}
                          : dvec3{0, 0, 1};

  // Anchor on the ORIGIN, and put the offset plus the standoff in the local
  // part. The camera is then at origin + offset + b*dist, exactly, and every
  // world->camera difference the renderer forms stays small.
  out.anchor[0] = origin.x; out.anchor[1] = origin.y; out.anchor[2] = origin.z;
  out.translate[0] = -(offset.x + b.x * dist);
  out.translate[1] = -(offset.y + b.y * dist);
  out.translate[2] = -(offset.z + b.z * dist);
  out.dist = dist;

  // Invert this codebase's Euler convention (backward row with roll = 0 is
  // (-sin y, cos y·sin p, cos y·cos p)). Pick the branch with cos y matching
  // sign(b.z) so the camera comes out right side up (cos p > 0).
  double s = (b.z >= 0.0) ? 1.0 : -1.0;
  out.rotation = (float)std::atan2(-b.x, s * std::sqrt(b.y*b.y + b.z*b.z));
  out.pitch    = (float)std::atan2(s * b.y, s * b.z);

  // Target fills ~40% of the view; small objects get a zoomed-in FOV instead
  float angDeg = (float)(2.0 * std::atan((double)effRadius / dist) * 180.0 / M_PI);
  out.zoom = std::clamp(angDeg / 0.4f, 5.0f, 45.0f);
}

// ─────────────────────────────────────────────────────────────────────────────
// Inspector planet preview — sphere rendered with the scene's planet shader
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::RenderPlanetPreview(PhysicsObject& obj) {
  constexpr int   PREVIEW_SIZE = 256;
  constexpr float CAM_DIST     = 3.2f;

  if (!previewInit) {
    glGenFramebuffers(1, &previewFBO);
    glBindFramebuffer(GL_FRAMEBUFFER, previewFBO);

    glGenTextures(1, &previewColorTex);
    glBindTexture(GL_TEXTURE_2D, previewColorTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, PREVIEW_SIZE, PREVIEW_SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, previewColorTex, 0);

    glGenRenderbuffers(1, &previewDepthRBO);
    glBindRenderbuffer(GL_RENDERBUFFER, previewDepthRBO);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, PREVIEW_SIZE, PREVIEW_SIZE);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, previewDepthRBO);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    previewSphere.GenerateMeshSphere(1.0f, 48, 48);
    previewSphere.setupShaders("src/shaders/defaultVert.glsl", "src/shaders/defaultFrag.glsl");
    previewInit = true;
  }

  // Free object → preview its actual mesh instead of the sphere.
  bool useMesh = !obj.meshPath.empty();
  if (useMesh) {
    if (!previewMeshReady) {
      previewMesh.setupShaders("src/shaders/defaultVert.glsl", "src/shaders/defaultFrag.glsl");
      previewMeshReady = true;
    }
    if (obj.meshPath != previewMeshPath) {
      if (!previewMesh.LoadMeshFromOBJ(obj.meshPath, 1.0f))
        useMesh = false;          // load failed → fall back to sphere
      previewMeshPath = obj.meshPath;
    }
  }
  RenderedObject& preview = useMesh ? previewMesh : previewSphere;

  // A procedural planet: bake its recipe onto the preview sphere too (half
  // resolution is plenty at this size). Leaving procedural forces a reload.
  const uint64_t wantHash = (!useMesh && obj.surface.enabled && obj.shaderType == ObjectType::Planet)
                              ? SurfaceHash(obj.surface) : 0;
  if (wantHash != previewSurfaceHash) {
    if (wantHash) BakeSurface(obj.surface, previewSphere, false, 1.0f, 512);
    else { previewSphere.clearTexture(); previewSphere.clearNormalMap(); previewTexPath = "\x01reload"; }
    previewSurfaceHash = wantHash;
  }
  // Sync texture with the inspected object (reload only on change)
  if (!wantHash && !useMesh && obj.texturePath != previewTexPath) {
    if (obj.texturePath.empty())
      previewSphere.clearTexture();
    else
      previewSphere.loadTexture(obj.texturePath, true);
    previewTexPath = obj.texturePath;
  }
  preview.uploadPlanetColor(obj.data.color);

  // Slowly orbiting look-at camera (light stays fixed → planet appears to spin)
  previewYaw += ImGui::GetIO().DeltaTime * 0.5f;
  float cx = CAM_DIST * std::sin(previewYaw);
  float cz = CAM_DIST * std::cos(previewYaw);
  float cy = 0.9f;

  // One fixed white light — same shader lighting model as in the scene.
  // Uploaded in camera-relative space (world light + camT = light - camPos).
  // Placed ~2 units out so the sphere's near face sits ~1 unit from the
  // light — full brightness under the 1/d² (1 at 1 AU) attenuation.
  {
    std::vector<vec3> lpos{{1.15f - cx, 0.86f - cy, 1.43f - cz}};
    std::vector<vec3> lcol{{1.0f, 1.0f, 1.0f}};
    preview.uploadStarLighting(lpos, lcol);
  }

  vec3 b = normalize(vec3{cx, cy, cz});              // backward
  vec3 r = normalize(vec3{b.z, 0.0f, -b.x});         // right = up_world × b
  vec3 u = vec3{b.y*r.z - b.z*r.y, b.z*r.x - b.x*r.z, b.x*r.y - b.y*r.x}; // up = b × r
  float viewRot[9] = { r.x, r.y, r.z,  u.x, u.y, u.z,  b.x, b.y, b.z };
  double camT[3]   = { -cx, -cy, -cz };              // uCamera = -camPos

  GLint prevFbo = 0, vp[4];
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
  glGetIntegerv(GL_VIEWPORT, vp);

  glBindFramebuffer(GL_FRAMEBUFFER, previewFBO);
  glViewport(0, 0, PREVIEW_SIZE, PREVIEW_SIZE);
  glClearColor(0.02f, 0.02f, 0.04f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glEnable(GL_DEPTH_TEST);

  preview.coordinates = {0, 0, 0};
  preview.renderMesh(camT, viewRot, 45.0f, PREVIEW_SIZE, PREVIEW_SIZE);

  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
}

// ─────────────────────────────────────────────────────────────────────────────
// PiP FBO management
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::EnsurePipFBO(int w, int h) {
  if (w == pipWidth && h == pipHeight && pipFBO != 0) return; // already right size

  DestroyPipFBO();

  pipWidth = w;
  pipHeight = h;

  glGenFramebuffers(1, &pipFBO);
  glBindFramebuffer(GL_FRAMEBUFFER, pipFBO);

  // Colour attachment (texture — we'll display this in ImGui)
  glGenTextures(1, &pipColorTex);
  glBindTexture(GL_TEXTURE_2D, pipColorTex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, pipColorTex, 0);

  // Depth attachment (renderbuffer)
  glGenRenderbuffers(1, &pipDepthRBO);
  glBindRenderbuffer(GL_RENDERBUFFER, pipDepthRBO);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, w, h);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, pipDepthRBO);

  GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (status != GL_FRAMEBUFFER_COMPLETE) {
    std::cerr << "[PiP] Framebuffer incomplete: 0x" << std::hex << status << std::dec << "\n";
  }

  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Renderer::DestroyPipFBO() {
  if (pipFBO)       { glDeleteFramebuffers(1, &pipFBO);     pipFBO = 0; }
  if (pipColorTex)  { glDeleteTextures(1, &pipColorTex);    pipColorTex = 0; }
  if (pipDepthRBO)  { glDeleteRenderbuffers(1, &pipDepthRBO); pipDepthRBO = 0; }
  pipWidth = pipHeight = 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// Editor viewport FBO
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::EnsureViewportFBO(int w, int h) {
  if (w == vpFboW && h == vpFboH && vpFBO != 0) return;

  DestroyViewportFBO();

  vpFboW = w; vpFboH = h;

  glGenFramebuffers(1, &vpFBO);
  glBindFramebuffer(GL_FRAMEBUFFER, vpFBO);

  glGenTextures(1, &vpColorTex);
  glBindTexture(GL_TEXTURE_2D, vpColorTex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, vpColorTex, 0);

  glGenRenderbuffers(1, &vpDepthRBO);
  glBindRenderbuffer(GL_RENDERBUFFER, vpDepthRBO);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, w, h);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, vpDepthRBO);

  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Renderer::DestroyViewportFBO() {
  if (vpFBO)       { glDeleteFramebuffers(1, &vpFBO);       vpFBO = 0; }
  if (vpColorTex)  { glDeleteTextures(1, &vpColorTex);      vpColorTex = 0; }
  if (vpDepthRBO)  { glDeleteRenderbuffers(1, &vpDepthRBO); vpDepthRBO = 0; }
  vpFboW = vpFboH = 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// Cinematic HDR pass — RGBA16F scene buffer routed through bloom + ACES post
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::EnsureCineFBO(int w, int h) {
  if (w == cineFboW && h == cineFboH && cineFBO != 0) return;
  if (cineFBO)      { glDeleteFramebuffers(1, &cineFBO);     cineFBO = 0; }
  if (cineColorTex) { glDeleteTextures(1, &cineColorTex);    cineColorTex = 0; }
  if (cineDepthRBO) { glDeleteRenderbuffers(1, &cineDepthRBO); cineDepthRBO = 0; }
  if (cineDepthTex) { glDeleteTextures(1, &cineDepthTex);    cineDepthTex = 0; }

  cineFboW = w; cineFboH = h;

  glGenFramebuffers(1, &cineFBO);
  glBindFramebuffer(GL_FRAMEBUFFER, cineFBO);

  glGenTextures(1, &cineColorTex);
  glBindTexture(GL_TEXTURE_2D, cineColorTex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, cineColorTex, 0);

  // Depth as a TEXTURE (not an RBO) so the lens pass can sample it to keep the
  // scene where something solid is in front of the hole. Sampling-transparent to
  // the scene render and the nebula depth blit.
  glGenTextures(1, &cineDepthTex);
  glBindTexture(GL_TEXTURE_2D, cineDepthTex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, w, h, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, cineDepthTex, 0);

  GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (status != GL_FRAMEBUFFER_COMPLETE)
    std::cerr << "[Cine] Framebuffer incomplete: 0x" << std::hex << status << std::dec << "\n";

  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// Decide what a pass renders. A "cinematic slot" pass shows the Cinematic View
// content: RT (Realistic) or the new HDR rasterizer (Performant). A non-cinematic
// slot is always the plain nav rasterizer.
void Renderer::SetPassView(bool cinematicSlot) {
  rayTracerView = false; realisticRasterView = false; cinematicBlank = false;
  if (!cinematicSlot) return;                 // Viewport → plain nav rasterizer
  if (!cinematicViewEnabled) { cinematicBlank = true; return; } // view off → black
  if (cinematicRaster) realisticRasterView = true;  // Performant → HDR rasterizer
  else                 rayTracerView = true;        // Realistic → raytracer
}

void Renderer::ClearSceneTarget(bool starFieldSky) {
  // The empty sky is part of the star field: in the cinematic raster it is
  // dimmed by the same stops as the stars, so auto exposure's rise brings BOTH
  // back to their old look, and a planet on screen darkens both. Doing it here,
  // at the source, keeps bloom, dust over the sky and night sides consistent.
  vec3 bg = backgroundRGB();
  if (starFieldSky) {
    const float g = StarScaleGain();
    bg = vec3{bg.x * g, bg.y * g, bg.z * g};
  }
  glClearColor(bg.x, bg.y, bg.z, 1.0f);
  // A scene drawn into a texture is read back by the post passes, so its
  // colour is cleared by writing it (ClearColorInParts). The window itself is
  // never read and keeps the plain clear.
  GLint fb = 0; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fb);
  if (fb != 0) {
    GLint vp[4]; glGetIntegerv(GL_VIEWPORT, vp);
    if (vp[0] == 0 && vp[1] == 0 && ClearColorInParts(4, vp[2], vp[3])) { glClear(GL_DEPTH_BUFFER_BIT); return; }
  }
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

// Clear the currently-bound target to black. Used for the cinematic slot when the
// Cinematic View is off, so it shows black rather than a copy of the nav scene.
void Renderer::CineBlankIfNeeded() {
  if (!cinematicBlank) return;
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

// Resolution the raster cinematic image is computed at for a target of (w,h).
// The preset height is the quality; the width follows the target's aspect so a
// 16:9 preset in a non-16:9 window cannot stretch the image (the raytracer's
// dispatch does the same, for the same reason).
void Renderer::RasterRenderSize(int w, int h, int& outW, int& outH) const {
  outW = std::max(1, w);
  outH = std::max(1, h);
  if (exploring()) {
    // Exploration has its own height, capped by the window: never more pixels
    // than are shown. The project's Raster Resolution is for Creative.
    if (exploreResolutionH <= 0 || w <= 0 || h <= exploreResolutionH) return;
    outH = exploreResolutionH;
    outW = std::max(16, (int)std::lround((double)outH * w / h));
    return;
  }
  if (rasterLiveHeight <= 0 || w <= 0 || h <= 0) return;
  outH = rasterLiveHeight;
  outW = std::max(16, (int)std::lround((double)outH * w / h));
}

// Redirect the rasterized scene into the HDR buffer for this pass (only when the
// pass renders the realistic HDR rasterizer). No-op otherwise — leaves GL state
// untouched so the nav rasterizer and RT paths behave exactly as before.
void Renderer::CineBeginIfActive(GLuint realTargetFBO, int w, int h) {
  cineActive = false;
  if (!realisticRasterView) return;
  if (w <= 0 || h <= 0) return;
  // Supersample: draw the scene into a larger buffer; the tonemap composite in
  // CineResolveIfActive downsamples it to (w,h), averaging out sub-pixel flicker.
  int rw = 0, rh = 0;
  RasterRenderSize(w, h, rw, rh);      // chosen quality; SSAA multiplies it
  float ss  = std::clamp(cineSSAA, 1.0f, 2.0f);
  int   ssW = std::max(1, (int)std::lround(rw * ss));
  int   ssH = std::max(1, (int)std::lround(rh * ss));
  EnsureCineFBO(ssW, ssH);
  if (!cineFBO) return;
  cineActive         = true;
  cineResolveTarget  = realTargetFBO;
  cineResolveW       = w;              // real (resolved) target size
  cineResolveH       = h;
  cinePostW          = rw;
  cinePostH          = rh;
  if (!explorePreviewPass) { lastMainCineW = w; lastMainCineH = h; }
  currentPixelScale  = (float)ssH / (float)h;  // keep point sprites the same apparent size
  glBindFramebuffer(GL_FRAMEBUFFER, cineFBO);
  glViewport(0, 0, ssW, ssH);
  ClearSceneTarget(true);
}

// Composite the HDR buffer (bloom + ACES) into the real target bound for this pass.
void Renderer::StartExploreRecording() {
  if (xrecPipe) return;
  xrecW = xrecH = 0;            // taken from the first frame
  xrecWritten = 0; xrecLastFrame = ~0ULL;
  const auto now = std::chrono::system_clock::now();
  const std::time_t t = std::chrono::system_clock::to_time_t(now);
  const int ms = (int)(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
  std::tm tm{};
  localtime_r(&t, &tm);
  char name[96];
  std::snprintf(name, sizeof(name), "recordings/%04d-%02d-%02d_%02d-%02d-%02d-%03d.mp4",
                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
  std::error_code ec;
  std::filesystem::create_directories("recordings", ec);
  xrecPath = name;
  xrecStartWall = glfwGetTime();
  xrecPipe = (FILE*)1;          // armed: the pipe opens once the picture's size is known
}

void Renderer::StopExploreRecording() {
  if (!xrecPipe) return;
  if (xrecPipe != (FILE*)1) {
    pclose(xrecPipe);
    xrecSavedPath = xrecPath; xrecSavedAt = ImGui::GetTime();
    std::cout << "[REC] Saved: " << xrecPath << " (" << xrecW << "x" << xrecH << ", " << xrecWritten << " frames)\n";
  }
  xrecPipe = nullptr;
}

// The finished picture of this frame, as it is about to be shown (no labels, no menus).
void Renderer::CaptureExploreRecording(int w, int h) {
  if (!xrecPipe || xrecLastFrame == aeFrameCounter) return;      // once a frame
  xrecLastFrame = aeFrameCounter;
  w &= ~1; h &= ~1;
  if (w < 16 || h < 16) return;
  if (xrecPipe == (FILE*)1) {
    xrecW = w; xrecH = h;
    char cmd[640];
    std::snprintf(cmd, sizeof(cmd),
      "ffmpeg -y -f rawvideo -pix_fmt rgba -s %dx%d -r %d -i - -vf vflip "
      "-c:v libx264 -pix_fmt yuv420p -preset veryfast -crf 17 \"%s\" 2>/dev/null",
      w, h, xrecMode == 0 ? 60 : ExploreRecordFps(), xrecPath.c_str());
    xrecPipe = popen(cmd, "w");
    if (!xrecPipe) { std::cerr << "[REC] Failed to open ffmpeg pipe\n"; return; }
    xrecStartWall = glfwGetTime();
  }
  if (w != xrecW || h != xrecH) { StopExploreRecording(); return; }      // the window changed size: the video ends here
  // Gameplay: as many copies as real time has moved on by, so the video runs at the speed you played at.
  long long copies = 1;
  if (xrecMode == 0) copies = std::clamp((long long)((glfwGetTime() - xrecStartWall) * 60.0) + 1 - xrecWritten, 0LL, 30LL);
  if (copies <= 0) return;
  xrecPixels.resize((size_t)w * (size_t)h * 4);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, xrecPixels.data());
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  for (long long i = 0; i < copies; ++i) fwrite(xrecPixels.data(), 1, xrecPixels.size(), xrecPipe);
  xrecWritten += copies;
}

void Renderer::CineResolveIfActive() {
  if (!cineActive) return;
  glBindFramebuffer(GL_FRAMEBUFFER, cineResolveTarget);
  glViewport(0, 0, cineResolveW, cineResolveH);
  // The viewport runs the two-pass lens itself (so front particles cover the hole)
  // and sets lensViewportDone; here we just tonemap. Other paths (fullscreen/PiP)
  // fall back to the single-pass lens overlay.
  GLuint hdr = cineColorTex;
  // The Explore preview is a still of somewhere else: it takes its own exposure
  // instantly and must not advance (or borrow) the live transition.
  aePostRole = explorePreviewPass ? AePostSnap : AePostLive;
  RunPostProcess(hdr, cinePostW, cinePostH);           // samples the larger HDR buffer → downsample
  if (ExploreRecording() && !explorePreviewPass) CaptureExploreRecording(cineResolveW, cineResolveH);
  cineActive = false;
  currentPixelScale = 1.0f;
}

void Renderer::BindViewportFBO() {
  rimClouds.clear();
  rimOccluders.clear();
  if (!editorViewport || vpWidth <= 0 || vpHeight <= 0) {
    // Fullscreen (no editor viewport): the primary target is the default
    // framebuffer. Redirect to the HDR buffer when Cinematic is active.
    if (!editorViewport) {
      int w = 0, h = 0; glfwGetFramebufferSize(window, &w, &h);
      CineBeginIfActive(0, w, h);
    }
    return;
  }

  // Compute the largest sub-rect of the central area that matches the full window's aspect ratio.
  // This keeps the scene proportions identical to the fullscreen view.
  int winW = 0, winH = 0;
  glfwGetFramebufferSize(window, &winW, &winH);
  if (winH <= 0) { winW = 1920; winH = 1080; }
  float windowAspect = (float)winW / (float)winH;

  int renderW, renderH;
  if ((float)vpWidth / (float)vpHeight > windowAspect) {
    renderH = vpHeight;
    renderW = std::max(1, (int)(vpHeight * windowAspect));
  } else {
    renderW = vpWidth;
    renderH = std::max(1, (int)(vpWidth  / windowAspect));
  }

  EnsureViewportFBO(renderW, renderH);
  CineBeginIfActive(vpFBO, renderW, renderH);
  if (!cineActive) {
    glBindFramebuffer(GL_FRAMEBUFFER, vpFBO);
    glViewport(0, 0, renderW, renderH);
    ClearSceneTarget();
  }
  fbWidth      = renderW;
  fbHeight     = renderH;
  sceneRenderW = renderW;
  sceneRenderH = renderH;
}

void Renderer::UnbindViewportFBO() {
  CineResolveIfActive();
  CineBlankIfNeeded();   // cinematic slot with view off → black (target still bound)
  if (!editorViewport) return;
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  int w = 0, h = 0;
  glfwGetFramebufferSize(window, &w, &h);
  fbWidth  = w;
  fbHeight = h;
  glViewport(0, 0, fbWidth, fbHeight);
}

// ─────────────────────────────────────────────────────────────────────────────
// BeginSecondaryPass / EndSecondaryPass — bracket the PiP draw pass
// ─────────────────────────────────────────────────────────────────────────────
// Swap to the secondary-view source camera for a recording frame, forcing RT
// accumulation. The scene must be re-drawn after this to fill rayTracedObjects.
void Renderer::BeginRecordCamera() {
  recSavedRayTracerView = rayTracerView;
  recSavedRealisticRasterView = realisticRasterView;
  // Performant records the rasterizer; Realistic records the raytracer.
  if (cinematicRaster) { rayTracerView = false; realisticRasterView = true;  }
  else                 { rayTracerView = true;  realisticRasterView = false; }
  cinematicBlank = false;
  recCamActive = false;
  if (secondaryCameraSource >= 0 && secondaryCameraSource < (int)sceneCameras.size()) {
    recCamActive = true;
    recSavedCamTranslate[0] = cameraTranslate[0] - gCamAnchor[0];
    recSavedCamTranslate[1] = cameraTranslate[1] - gCamAnchor[1];
    recSavedCamTranslate[2] = cameraTranslate[2] - gCamAnchor[2];
    std::memcpy(recSavedCamMatrix, camMatrix, sizeof(camMatrix));
    recSavedZoom = zoom;
    const SceneCamera& c = sceneCameras[secondaryCameraSource];
    cameraTranslate[0] = gCamAnchor[0] - c.position.x;
    cameraTranslate[1] = gCamAnchor[1] - c.position.y;
    cameraTranslate[2] = gCamAnchor[2] - c.position.z;
    CameraViewMatrix(c.rotationDeg, camMatrix);
    zoom = c.fov;
  }
  for (int i = 0; i < 9; ++i) gViewRotD[i] = (double)camMatrix[i];   // sync the double mirror the lens framing reads
}

void Renderer::EndRecordCamera() {
  rayTracerView = recSavedRayTracerView;
  realisticRasterView = recSavedRealisticRasterView;
  if (recCamActive) {
    cameraTranslate[0] = recSavedCamTranslate[0] + gCamAnchor[0];
    cameraTranslate[1] = recSavedCamTranslate[1] + gCamAnchor[1];
    cameraTranslate[2] = recSavedCamTranslate[2] + gCamAnchor[2];
    std::memcpy(camMatrix, recSavedCamMatrix, sizeof(camMatrix));
    zoom = recSavedZoom;
    recCamActive = false;
  }
  for (int i = 0; i < 9; ++i) gViewRotD[i] = (double)camMatrix[i];   // restore the mirror the lens framing reads
}

void Renderer::BeginSecondaryPass() {
  rimClouds.clear();
  rimOccluders.clear();
  // PiP is 1/4 of window size (half each dimension)
  int pw = fbWidth / 2;
  int ph = fbHeight / 2;
  if (pw < 1) pw = 1;
  if (ph < 1) ph = 1;
  EnsurePipFBO(pw, ph);

  // Switch to the OTHER slot for the secondary pass. Secondary is the cinematic
  // slot exactly when the Viewport (primary) is the nav rasterizer.
  SetPassView(!cinematicFullscreen);

  // If a spawned camera drives the secondary view, swap the freecam transform
  // to that camera's for the duration of the pass (restored in EndSecondaryPass).
  secondaryOverride = false;
  if (secondaryCameraSource >= 0 && secondaryCameraSource < (int)sceneCameras.size()) {
    secondaryOverride = true;
    savedCamTranslate[0] = cameraTranslate[0] - gCamAnchor[0];
    savedCamTranslate[1] = cameraTranslate[1] - gCamAnchor[1];
    savedCamTranslate[2] = cameraTranslate[2] - gCamAnchor[2];
    std::memcpy(savedCamMatrix, camMatrix, sizeof(camMatrix));
    savedZoom = zoom;
    const SceneCamera& c = sceneCameras[secondaryCameraSource];
    cameraTranslate[0] = gCamAnchor[0] - c.position.x;
    cameraTranslate[1] = gCamAnchor[1] - c.position.y;
    cameraTranslate[2] = gCamAnchor[2] - c.position.z;
    CameraViewMatrix(c.rotationDeg, camMatrix);
    zoom = c.fov;
  }
  for (int i = 0; i < 9; ++i) gViewRotD[i] = (double)camMatrix[i];   // sync mirror for the lens framing

  // Clear accumulated raytracer objects from the primary pass
  // (they belong to the primary view; the secondary pass will re-accumulate)
  rayTracedObjects.clear();
  rayTracedObjects.reserve(20);
  rtRings.clear();
  rtDopplerRings.clear();
  rtDopplerObjects.clear();
  rtTriangles.clear();
  rtNodes.clear();
  rtDopplerObjects.reserve(20);

  CineBeginIfActive(pipFBO, pw, ph);
  if (!cineActive) {
    glBindFramebuffer(GL_FRAMEBUFFER, pipFBO);
    glViewport(0, 0, pw, ph);
    ClearSceneTarget();
  }

  // Override fbWidth/fbHeight so Draw calls use PiP resolution
  fbWidth = pw;
  fbHeight = ph;
}

void Renderer::EndSecondaryPass() {
  // Composite the HDR buffer into the PiP FBO before unbinding (Performant only)
  CineResolveIfActive();
  CineBlankIfNeeded();   // cinematic slot with view off → black (pipFBO still bound)

  // Unbind FBO — back to default framebuffer
  glBindFramebuffer(GL_FRAMEBUFFER, 0);

  // Restore original framebuffer size
  int fbw = 0, fbh = 0;
  glfwGetFramebufferSize(window, &fbw, &fbh);
  glViewport(0, 0, fbw, fbh);
  fbWidth = fbw;
  fbHeight = fbh;

  // Restore the primary (Viewport) slot's view flags
  SetPassView(cinematicFullscreen);

  // Restore the freecam transform if a spawned camera drove this pass
  if (secondaryOverride) {
    cameraTranslate[0] = savedCamTranslate[0] + gCamAnchor[0];
    cameraTranslate[1] = savedCamTranslate[1] + gCamAnchor[1];
    cameraTranslate[2] = savedCamTranslate[2] + gCamAnchor[2];
    std::memcpy(camMatrix, savedCamMatrix, sizeof(camMatrix));
    zoom = savedZoom;
    secondaryOverride = false;
  }
  for (int i = 0; i < 9; ++i) gViewRotD[i] = (double)camMatrix[i];   // restore the mirror the lens framing reads

  // Clear secondary raytracer objects (EndFrame will clear primary ones)
  rayTracedObjects.clear();
  rayTracedObjects.reserve(20);
  rtRings.clear();
  rtDopplerRings.clear();
  rtDopplerObjects.clear();
  rtTriangles.clear();
  rtNodes.clear();
  rtDopplerObjects.reserve(20);
}

// ─────────────────────────────────────────────────────────────────────────────
// DrawPipWindow — display secondary view FBO as docked ImGui image
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DrawPipWindow() {
  if (pipColorTex == 0) return;

  ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar;
  // Hidden behind another tab or collapsed, nothing of it is on screen, and
  // the pass that fills it is skipped from the next frame on (main.cpp).
  pipVisible = BeginPanel(kPanCinematic, "Cinematic View", flags) && !PanelOfTabFolded("Cinematic View");

  // ── View source: Freecam or a spawned camera ──
  if (secondaryCameraSource >= (int)sceneCameras.size()) secondaryCameraSource = -1;
  const char* srcName = (secondaryCameraSource < 0) ? "Freecam"
                        : sceneCameras[secondaryCameraSource].name.c_str();

  // Rendering-style toggle sits right beside the source selector: Realistic
  // (HDR bloom + ACES) vs Performant (plain forward shading).
  float styleBtnW = 82.0f;
  float srcComboW = ImGui::GetContentRegionAvail().x - (styleBtnW * 2.0f)
                  - ImGui::GetStyle().ItemSpacing.x * 2.0f;
  if (srcComboW < 60.0f) srcComboW = 60.0f;
  ImGui::SetNextItemWidth(srcComboW);
  if (ui::BeginCombo("##pipsrc", srcName)) {
    if (ui::Option("Freecam", secondaryCameraSource < 0)) secondaryCameraSource = -1;
    for (int i = 0; i < (int)sceneCameras.size(); ++i) {
      bool sel = (secondaryCameraSource == i);
      if (ui::Option(sceneCameras[i].name.c_str(), sel)) secondaryCameraSource = i;
    }
    ui::EndCombo();
  }

  // Realistic = raytracer (cinematicRaster false); Performant = HDR rasterizer (true).
  // Cache the highlight state BEFORE drawing the buttons — a click mutates
  // cinematicRaster mid-row, which would otherwise unbalance the push/pop count.
  bool realisticActive  = !cinematicRaster;
  bool performantActive =  cinematicRaster;
  ImGui::SameLine();
  if (realisticActive) {
    ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.20f, 0.45f, 0.65f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.30f, 0.55f, 0.75f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.15f, 0.38f, 0.58f, 1.00f)));
  }
  if (ImGui::Button("Realistic", ImVec2(styleBtnW, 0))) cinematicRaster = false;
  if (realisticActive) ImGui::PopStyleColor(3);
  ImGui::SameLine();
  if (performantActive) {
    ImGui::PushStyleColor(ImGuiCol_Button,        SemBtn(ImVec4(0.20f, 0.50f, 0.20f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SemBtn(ImVec4(0.30f, 0.60f, 0.30f, 1.00f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  SemBtn(ImVec4(0.15f, 0.42f, 0.15f, 1.00f)));
  }
  if (ImGui::Button("Performant", ImVec2(styleBtnW, 0))) cinematicRaster = true;
  if (performantActive) ImGui::PopStyleColor(3);

  // The Cinematic View shows the secondary slot; it is the cinematic slot unless
  // the Viewport was flipped to show it (cinematicFullscreen).
  bool pipIsCinematic = !cinematicFullscreen;

  // Reserve one bottom status line, then centre the image in the remaining area
  // (both axes) so it matches the centred Viewport when docked side by side.
  float statusH = ImGui::GetTextLineHeightWithSpacing();
  ImVec2 avail = ImGui::GetContentRegionAvail();
  float boxH = std::max(1.0f, avail.y - statusH);
  float imgW = avail.x;
  float imgH = avail.x * ((float)pipHeight / (float)pipWidth);
  if (pipVisible) floatPanels[kPanCinematic].wantH = std::ceil(ImGui::GetCursorPosY() + imgH + statusH + ImGui::GetStyle().WindowPadding.y);
  if (imgH > boxH) { imgH = boxH; imgW = imgH * ((float)pipWidth / (float)pipHeight); }

  ImVec2 cur = ImGui::GetCursorPos();
  ImGui::SetCursorPos(ImVec2(cur.x + (avail.x - imgW) * 0.5f,
                             cur.y + (boxH  - imgH) * 0.5f));

  // Flip Y: OpenGL textures are bottom-up; ImGui expects top-down
  ImGui::Image((ImTextureID)(uintptr_t)pipColorTex,
               ImVec2(imgW, imgH),
               ImVec2(0, 1), ImVec2(1, 0));

  const char* pipContent;
  if (!pipIsCinematic)            pipContent = "Rasterizer";       // nav raster (flipped in)
  else if (!cinematicViewEnabled) pipContent = "Cinematic Off";
  else if (cinematicRaster)       pipContent = "Cinematic Performant";
  else                            pipContent = "Cinematic Realistic";
  ImGui::SetCursorPosY(cur.y + boxH);
  ImGui::TextDisabled("%s  %dx%d", pipContent, pipWidth, pipHeight);
  ImGui::End();
}

// ─────────────────────────────────────────────────────────────────────────────
// Compute shader: compile + init blit quad
// ─────────────────────────────────────────────────────────────────────────────
// Minimal GLSL #include: replaces  #include "file.glsl"  with the file's contents
// (resolved relative to the including file's directory). Recurses up to a small
// depth so a shared snippet can be pulled into several shaders. Lets the RT
// compute shaders share one galaxy_common.glsl instead of copy-pasting it.
static std::string readShaderWithIncludes(const std::string& path, int depth = 0) {
  std::ifstream f(path);
  if (!f) { std::cerr << "[shader] cannot open " << path << "\n"; return std::string(); }
  std::string src((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (depth > 8) return src;
  std::string dir; { auto p = path.find_last_of('/'); dir = (p == std::string::npos) ? "" : path.substr(0, p + 1); }
  std::string out; out.reserve(src.size());
  size_t i = 0;
  while (i < src.size()) {
    size_t nl = src.find('\n', i);
    std::string line = src.substr(i, (nl == std::string::npos ? src.size() : nl) - i);
    size_t inc = line.find("#include");
    size_t q1 = (inc != std::string::npos) ? line.find('"', inc) : std::string::npos;
    if (inc != std::string::npos && q1 != std::string::npos) {
      size_t q2 = line.find('"', q1 + 1);
      if (q2 != std::string::npos) {
        std::string incName = line.substr(q1 + 1, q2 - q1 - 1);
        out += readShaderWithIncludes(dir + incName, depth + 1);
        out += '\n';
        i = (nl == std::string::npos) ? src.size() : nl + 1;
        continue;
      }
    }
    out += line; out += '\n';
    i = (nl == std::string::npos) ? src.size() : nl + 1;
  }
  return out;
}

GLuint compileShaderFromFile(const std::string& path, GLenum type) {
  std::string src = readShaderWithIncludes(path);
  if (src.empty()) return 0;
  GLuint s = glCreateShader(type);
  const char* c = src.c_str();
  glShaderSource(s, 1, &c, nullptr);
  glCompileShader(s);
  GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char buf[1024]; glGetShaderInfoLog(s, 1024, nullptr, buf);
    std::cerr << "[shader] " << path << ": " << buf << "\n";
    glDeleteShader(s);
    return 0;
  }
  return s;
}

void Renderer::InitComputeShader() {
  // ── 1. Compile compute shader ──
  GLuint cs = compileShaderFromFile("src/shaders/raytracerCompute.glsl", GL_COMPUTE_SHADER);
  if (!cs) { std::cerr << "[RT] compute shader compilation failed\n"; return; }

  rtComputeProgram = glCreateProgram();
  glAttachShader(rtComputeProgram, cs);
  glLinkProgram(rtComputeProgram);
  {
    GLint ok = 0; glGetProgramiv(rtComputeProgram, GL_LINK_STATUS, &ok);
    if (!ok) {
      char buf[1024]; glGetProgramInfoLog(rtComputeProgram, 1024, nullptr, buf);
      std::cerr << "[RT] compute program link: " << buf << "\n";
      glDeleteProgram(rtComputeProgram); rtComputeProgram = 0;
    }
  }
  glDeleteShader(cs);

  // Cache uniform locations
  if (rtComputeProgram) {
    rtLocObjectCount   = glGetUniformLocation(rtComputeProgram, "uObjectCount");
    rtLocProj          = glGetUniformLocation(rtComputeProgram, "uProj");
    rtLocCamera        = glGetUniformLocation(rtComputeProgram, "uCamera");
    rtLocViewRot       = glGetUniformLocation(rtComputeProgram, "uViewRot");
    rtLocResolution    = glGetUniformLocation(rtComputeProgram, "uResolution");
    rtLocMaxBounces    = glGetUniformLocation(rtComputeProgram, "uMaxBounces");
    rtLocNebulaDetail  = glGetUniformLocation(rtComputeProgram, "uNebulaDetail");
  }

  // ── 1b. Compile geodesic compute shader ──
  GLuint gcs = compileShaderFromFile("src/shaders/geodesicCompute.glsl", GL_COMPUTE_SHADER);
  if (!gcs) { std::cerr << "[GEO] geodesic compute shader compilation failed\n"; }
  else {
    geodesicComputeProgram = glCreateProgram();
    glAttachShader(geodesicComputeProgram, gcs);
    glLinkProgram(geodesicComputeProgram);
    {
      GLint ok = 0; glGetProgramiv(geodesicComputeProgram, GL_LINK_STATUS, &ok);
      if (!ok) {
        char buf[1024]; glGetProgramInfoLog(geodesicComputeProgram, 1024, nullptr, buf);
        std::cerr << "[GEO] compute program link: " << buf << "\n";
        glDeleteProgram(geodesicComputeProgram); geodesicComputeProgram = 0;
      }
    }
    glDeleteShader(gcs);

    // Cache geodesic uniform locations
    if (geodesicComputeProgram) {
      geoLocObjectCount   = glGetUniformLocation(geodesicComputeProgram, "uObjectCount");
      geoLocProj          = glGetUniformLocation(geodesicComputeProgram, "uProj");
      geoLocCamera        = glGetUniformLocation(geodesicComputeProgram, "uCamera");
      geoLocViewRot       = glGetUniformLocation(geodesicComputeProgram, "uViewRot");
      geoLocResolution    = glGetUniformLocation(geodesicComputeProgram, "uResolution");
      geoLocMaxBounces    = glGetUniformLocation(geodesicComputeProgram, "uMaxBounces");
      geoLocMaxSteps      = glGetUniformLocation(geodesicComputeProgram, "uMaxSteps");
      geoLocBHPos         = glGetUniformLocation(geodesicComputeProgram, "uBHPos");
      geoLocBHRS          = glGetUniformLocation(geodesicComputeProgram, "uBH_RS");
      geoLocNebulaDetail  = glGetUniformLocation(geodesicComputeProgram, "uNebulaDetail");
    }
  }

  // ── 1c. Compile acyclic geodesic compute shader ──
  GLuint acs = compileShaderFromFile("src/shaders/acyclicGeodesicCompute.glsl", GL_COMPUTE_SHADER);
  if (!acs) { std::cerr << "[ACY] acyclic geodesic compute shader compilation failed\n"; }
  else {
    acyclicComputeProgram = glCreateProgram();
    glAttachShader(acyclicComputeProgram, acs);
    glLinkProgram(acyclicComputeProgram);
    {
      GLint ok = 0; glGetProgramiv(acyclicComputeProgram, GL_LINK_STATUS, &ok);
      if (!ok) {
        char buf[1024]; glGetProgramInfoLog(acyclicComputeProgram, 1024, nullptr, buf);
        std::cerr << "[ACY] compute program link: " << buf << "\n";
        glDeleteProgram(acyclicComputeProgram); acyclicComputeProgram = 0;
      }
    }
    glDeleteShader(acs);

    // Cache acyclic uniform locations
    if (acyclicComputeProgram) {
      acyLocObjectCount   = glGetUniformLocation(acyclicComputeProgram, "uObjectCount");
      acyLocProj          = glGetUniformLocation(acyclicComputeProgram, "uProj");
      acyLocCamera        = glGetUniformLocation(acyclicComputeProgram, "uCamera");
      acyLocViewRot       = glGetUniformLocation(acyclicComputeProgram, "uViewRot");
      acyLocResolution    = glGetUniformLocation(acyclicComputeProgram, "uResolution");
      acyLocMaxBounces    = glGetUniformLocation(acyclicComputeProgram, "uMaxBounces");
      acyLocMaxSteps      = glGetUniformLocation(acyclicComputeProgram, "uMaxSteps");
      acyLocBHPos         = glGetUniformLocation(acyclicComputeProgram, "uBHPos");
      acyLocBHRS          = glGetUniformLocation(acyclicComputeProgram, "uBH_RS");
      acyLocNebulaDetail  = glGetUniformLocation(acyclicComputeProgram, "uNebulaDetail");
    }
  }

  // ── 1d. Compile Doppler compute shader variants ──
  auto loadDopplerProgram = [&](const char* path, GLuint& prog,
                                GLint& locOC, GLint& locP, GLint& locC, GLint& locVR,
                                GLint& locRes, GLint& locMB,
                                GLint* locMS, GLint* locBHP, GLint* locRS,
                                GLint& locVS, GLint& locBS, GLint& locCS,
                                GLint& locND,
                                const char* tag)
  {
    GLuint s = compileShaderFromFile(path, GL_COMPUTE_SHADER);
    if (!s) { std::cerr << "[" << tag << "] compilation failed\n"; return; }
    prog = glCreateProgram();
    glAttachShader(prog, s);
    glLinkProgram(prog);
    { GLint ok = 0; glGetProgramiv(prog, GL_LINK_STATUS, &ok);
      if (!ok) { char buf[1024]; glGetProgramInfoLog(prog, 1024, nullptr, buf);
                 std::cerr << "[" << tag << "] link: " << buf << "\n";
                 glDeleteProgram(prog); prog = 0; } }
    glDeleteShader(s);
    if (!prog) return;
    locOC  = glGetUniformLocation(prog, "uObjectCount");
    locP   = glGetUniformLocation(prog, "uProj");
    locC   = glGetUniformLocation(prog, "uCamera");
    locVR  = glGetUniformLocation(prog, "uViewRot");
    locRes = glGetUniformLocation(prog, "uResolution");
    locMB  = glGetUniformLocation(prog, "uMaxBounces");
    if (locMS)  *locMS  = glGetUniformLocation(prog, "uMaxSteps");
    if (locBHP) *locBHP = glGetUniformLocation(prog, "uBHPos");
    if (locRS)  *locRS  = glGetUniformLocation(prog, "uBH_RS");
    locVS  = glGetUniformLocation(prog, "uDopplerVelScale");
    locBS  = glGetUniformLocation(prog, "uDopplerBrightnessStr");
    locCS  = glGetUniformLocation(prog, "uDopplerColorStr");
    locND  = glGetUniformLocation(prog, "uNebulaDetail");
  };

  loadDopplerProgram("src/shaders/raytracerDopplerCompute.glsl",
                     rtDopplerComputeProgram,
                     rtdLocObjectCount, rtdLocProj, rtdLocCamera, rtdLocViewRot,
                     rtdLocResolution, rtdLocMaxBounces,
                     nullptr, nullptr, nullptr,
                     rtdLocVelScale, rtdLocBrightStr, rtdLocColorStr,
                     rtdLocNebulaDetail, "RTD");

  loadDopplerProgram("src/shaders/geodesicDopplerCompute.glsl",
                     geodesicDopplerComputeProgram,
                     gdLocObjectCount, gdLocProj, gdLocCamera, gdLocViewRot,
                     gdLocResolution, gdLocMaxBounces,
                     &gdLocMaxSteps, &gdLocBHPos, &gdLocBHRS,
                     gdLocVelScale, gdLocBrightStr, gdLocColorStr,
                     gdLocNebulaDetail, "GD");

  loadDopplerProgram("src/shaders/acyclicGeodesicDopplerCompute.glsl",
                     acyclicDopplerComputeProgram,
                     adLocObjectCount, adLocProj, adLocCamera, adLocViewRot,
                     adLocResolution, adLocMaxBounces,
                     &adLocMaxSteps, &adLocBHPos, &adLocBHRS,
                     adLocVelScale, adLocBrightStr, adLocColorStr,
                     adLocNebulaDetail, "AD");

  // ── 2. Create SSBOs for raytracer objects ──
  glGenBuffers(1, &rtSSBO);
  glGenBuffers(1, &rtDopplerSSBO);
  glGenBuffers(1, &rtTriSSBO);
  glGenBuffers(1, &rtNodeSSBO);

  // ── 3. Compile blit shaders (vert + frag) ──
  GLuint bv = compileShaderFromFile("src/shaders/blitVert.glsl", GL_VERTEX_SHADER);
  GLuint bf = compileShaderFromFile("src/shaders/blitFrag.glsl", GL_FRAGMENT_SHADER);
  if (bv && bf) {
    blitProgram = glCreateProgram();
    glAttachShader(blitProgram, bv);
    glAttachShader(blitProgram, bf);
    glLinkProgram(blitProgram);
    {
      GLint ok = 0; glGetProgramiv(blitProgram, GL_LINK_STATUS, &ok);
      if (!ok) {
        char buf[1024]; glGetProgramInfoLog(blitProgram, 1024, nullptr, buf);
        std::cerr << "[blit] link: " << buf << "\n";
        glDeleteProgram(blitProgram); blitProgram = 0;
      }
    }
    if (blitProgram)
      blitLocTexture = glGetUniformLocation(blitProgram, "uTexture");
  }
  if (bv) glDeleteShader(bv);
  if (bf) glDeleteShader(bf);

  // ── 4. Create fullscreen quad VAO/VBO for blit ──
  float quadVerts[] = {
    -1.f, -1.f, 0.f,
     1.f, -1.f, 0.f,
     1.f,  1.f, 0.f,
    -1.f, -1.f, 0.f,
     1.f,  1.f, 0.f,
    -1.f,  1.f, 0.f,
  };
  glGenVertexArrays(1, &blitVAO);
  glGenBuffers(1, &blitVBO);
  glBindVertexArray(blitVAO);
  glBindBuffer(GL_ARRAY_BUFFER, blitVBO);
  glBufferData(GL_ARRAY_BUFFER, sizeof(quadVerts), quadVerts, GL_STATIC_DRAW);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
  glEnableVertexAttribArray(0);
  glBindVertexArray(0);

  // ── 5. HDR post-process (bloom + ACES tonemap) for RT views ──
  InitPostProcess();

  std::cout << "[RT] Compute shader initialised (program=" << rtComputeProgram
            << ", blit=" << blitProgram << ")\n";
}

void Renderer::EnsureRtOutputTex(int w, int h) {
  if (w == rtTexWidth && h == rtTexHeight && rtOutputTex != 0) return;

  if (rtOutputTex) { glDeleteTextures(1, &rtOutputTex); rtOutputTex = 0; }

  rtTexWidth = w;
  rtTexHeight = h;

  glGenTextures(1, &rtOutputTex);
  glBindTexture(GL_TEXTURE_2D, rtOutputTex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr); // HDR
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glBindTexture(GL_TEXTURE_2D, 0);
}

void Renderer::DestroyComputeResources() {
  if (rtComputeProgram)              { glDeleteProgram(rtComputeProgram);              rtComputeProgram = 0; }
  if (geodesicComputeProgram)        { glDeleteProgram(geodesicComputeProgram);        geodesicComputeProgram = 0; }
  if (acyclicComputeProgram)         { glDeleteProgram(acyclicComputeProgram);         acyclicComputeProgram = 0; }
  if (rtDopplerComputeProgram)       { glDeleteProgram(rtDopplerComputeProgram);       rtDopplerComputeProgram = 0; }
  if (geodesicDopplerComputeProgram) { glDeleteProgram(geodesicDopplerComputeProgram); geodesicDopplerComputeProgram = 0; }
  if (acyclicDopplerComputeProgram)  { glDeleteProgram(acyclicDopplerComputeProgram);  acyclicDopplerComputeProgram = 0; }
  if (rtOutputTex)      { glDeleteTextures(1, &rtOutputTex); rtOutputTex = 0; }
  if (rtSSBO)           { glDeleteBuffers(1, &rtSSBO);        rtSSBO = 0; }
  if (rtTriSSBO)        { glDeleteBuffers(1, &rtTriSSBO);     rtTriSSBO = 0; }
  if (rtNodeSSBO)       { glDeleteBuffers(1, &rtNodeSSBO);    rtNodeSSBO = 0; }
  if (rtDopplerSSBO)    { glDeleteBuffers(1, &rtDopplerSSBO); rtDopplerSSBO = 0; }
  if (blitProgram)      { glDeleteProgram(blitProgram);      blitProgram = 0; }
  if (blitVAO)          { glDeleteVertexArrays(1, &blitVAO); blitVAO = 0; }
  if (blitVBO)          { glDeleteBuffers(1, &blitVBO);      blitVBO = 0; }
  if (bloomPrefilterProgram) { glDeleteProgram(bloomPrefilterProgram); bloomPrefilterProgram = 0; }
  if (bloomBlurProgram)      { glDeleteProgram(bloomBlurProgram);      bloomBlurProgram = 0; }
  if (tonemapProgram)        { glDeleteProgram(tonemapProgram);        tonemapProgram = 0; }
  if (aeMeterProgram)        { glDeleteProgram(aeMeterProgram);        aeMeterProgram = 0; }
  for (GLuint t : aeMeterTex) glDeleteTextures(1, &t);
  aeMeterTex.clear(); aeMeterW.clear(); aeMeterH.clear(); aeMeterSrcW = aeMeterSrcH = 0;
  if (aeMeterFBO)            { glDeleteFramebuffers(1, &aeMeterFBO);   aeMeterFBO = 0; }
  if (aeExposureProgram)     { glDeleteProgram(aeExposureProgram);     aeExposureProgram = 0; }
  if (aeExposureTex)         { glDeleteTextures(1, &aeExposureTex);    aeExposureTex = 0; }
  if (aeExposureFBO)         { glDeleteFramebuffers(1, &aeExposureFBO); aeExposureFBO = 0; }
  if (aeSmoothProgram)       { glDeleteProgram(aeSmoothProgram);       aeSmoothProgram = 0; }
  if (aeSmoothFBO)           { glDeleteFramebuffers(1, &aeSmoothFBO);  aeSmoothFBO = 0; }
  for (AeSmoothState* st : {&aeLiveSmooth, &aeRecSmooth}) {
    for (GLuint& t : st->tex) if (t) { glDeleteTextures(1, &t); t = 0; }
    st->valid = false;
  }
  if (spikeProgram)          { glDeleteProgram(spikeProgram);          spikeProgram = 0; }
  if (spikeSourceProgram)    { glDeleteProgram(spikeSourceProgram);    spikeSourceProgram = 0; }
  if (bloomFBO)         { glDeleteFramebuffers(1, &bloomFBO); bloomFBO = 0; }
  if (bloomTex[0])      { glDeleteTextures(1, &bloomTex[0]);  bloomTex[0] = 0; }
  if (bloomTex[1])      { glDeleteTextures(1, &bloomTex[1]);  bloomTex[1] = 0; }
  if (bloomTex[2])      { glDeleteTextures(1, &bloomTex[2]);  bloomTex[2] = 0; }
  if (spikeTmp[0])      { glDeleteTextures(1, &spikeTmp[0]);  spikeTmp[0] = 0; }
  if (spikeTmp[1])      { glDeleteTextures(1, &spikeTmp[1]);  spikeTmp[1] = 0; }
  if (spikeAccumProgram) { glDeleteProgram(spikeAccumProgram); spikeAccumProgram = 0; }
  if (recLdrFBO)        { glDeleteFramebuffers(1, &recLdrFBO); recLdrFBO = 0; }
  if (recLdrTex)        { glDeleteTextures(1, &recLdrTex);     recLdrTex = 0; }
  bloomTexW = bloomTexH = recLdrW = recLdrH = 0;
  rtTexWidth = rtTexHeight = 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// DispatchRaytracer — upload SSBO + uniforms, dispatch compute, memory barrier
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DispatchRaytracer(int width, int height) {
  // Select shader program based on rendering method
  // 0 = Simple, 1 = Geodesic, 2 = Geodesic Acyclic
  bool needsBH = (raytracerMethod == 1 || raytracerMethod == 2);

  // For geodesic/acyclic mode, find the BlackHole object to get its position.
  // If no BlackHole exists, fall back to simple raytracer.
  float bhPos[3] = {0.0f, 0.0f, -3.0f}; // fallback position (unused if no BH)
  bool  hasBH = false;
  int   effectiveMethod = raytracerMethod;
  if (needsBH) {
    for (const auto& obj : rayTracedObjects) {
      int otype = (int)(obj.objectType + 0.5f);
      if (otype == 3) {
        bhPos[0] = obj.coordinates.x;
        bhPos[1] = obj.coordinates.y;
        bhPos[2] = obj.coordinates.z;
        hasBH = true;
        break;
      }
    }
    if (!hasBH) {
      // No black hole in scene — fall back to simple raytracer
      effectiveMethod = 0;
    }
  }

  // Select program and uniform locations based on effective method
  GLuint activeProgram;
  GLint locObjectCount, locProj, locCamera, locViewRot, locResolution, locMaxBounces;
  GLint locMaxSteps = -1, locBHPos = -1, locBHRS = -1;

  if (dopplerMode) {
    // Doppler variants use the extended SSBO struct with velocity
    if (effectiveMethod == 2) {
      activeProgram = acyclicDopplerComputeProgram;
      locObjectCount = adLocObjectCount; locProj = adLocProj; locCamera = adLocCamera;
      locViewRot = adLocViewRot; locResolution = adLocResolution; locMaxBounces = adLocMaxBounces;
      locMaxSteps = adLocMaxSteps; locBHPos = adLocBHPos; locBHRS = adLocBHRS;
    } else if (effectiveMethod == 1) {
      activeProgram = geodesicDopplerComputeProgram;
      locObjectCount = gdLocObjectCount; locProj = gdLocProj; locCamera = gdLocCamera;
      locViewRot = gdLocViewRot; locResolution = gdLocResolution; locMaxBounces = gdLocMaxBounces;
      locMaxSteps = gdLocMaxSteps; locBHPos = gdLocBHPos; locBHRS = gdLocBHRS;
    } else {
      activeProgram = rtDopplerComputeProgram;
      locObjectCount = rtdLocObjectCount; locProj = rtdLocProj; locCamera = rtdLocCamera;
      locViewRot = rtdLocViewRot; locResolution = rtdLocResolution; locMaxBounces = rtdLocMaxBounces;
    }
  } else {
    if (effectiveMethod == 2) {
      activeProgram    = acyclicComputeProgram;
      locObjectCount   = acyLocObjectCount;
      locProj          = acyLocProj;
      locCamera        = acyLocCamera;
      locViewRot       = acyLocViewRot;
      locResolution    = acyLocResolution;
      locMaxBounces    = acyLocMaxBounces;
      locMaxSteps      = acyLocMaxSteps;
      locBHPos         = acyLocBHPos;
      locBHRS          = acyLocBHRS;
    } else if (effectiveMethod == 1) {
      activeProgram    = geodesicComputeProgram;
      locObjectCount   = geoLocObjectCount;
      locProj          = geoLocProj;
      locCamera        = geoLocCamera;
      locViewRot       = geoLocViewRot;
      locResolution    = geoLocResolution;
      locMaxBounces    = geoLocMaxBounces;
      locMaxSteps      = geoLocMaxSteps;
      locBHPos         = geoLocBHPos;
      locBHRS          = geoLocBHRS;
    } else {
      activeProgram    = rtComputeProgram;
      locObjectCount   = rtLocObjectCount;
      locProj          = rtLocProj;
      locCamera        = rtLocCamera;
      locViewRot       = rtLocViewRot;
      locResolution    = rtLocResolution;
      locMaxBounces    = rtLocMaxBounces;
    }
  }

  if (!activeProgram) return;

  // ── Dirty check: skip dispatch if nothing changed since last frame ──
  // Always dispatch when recording (need every frame captured).
  static int   lastMethod     = -1;
  static int   lastSteps      = -1;
  static float lastBHRS       = -1.0f;
  static bool  lastDoppler    = false;
  static float lastVelScale   = -1.0f;
  static float lastBrightStr  = -1.0f;
  static float lastColorStr   = -1.0f;
  static float lastNebulaDetail = -1.0f;
  bool dirty = rtDirty;
  if (!dirty) {
    dirty = (cameraTranslate[0] - gCamAnchor[0] != rtLastCamera[0] ||
             cameraTranslate[1] - gCamAnchor[1] != rtLastCamera[1] ||
             cameraTranslate[2] - gCamAnchor[2] != rtLastCamera[2] ||
             std::memcmp(camMatrix, rtLastViewRot, sizeof(camMatrix)) != 0 ||
             zoom     != rtLastZoom     ||
             rtMaxBounces != rtLastBounces ||
             width  != rtLastWidth  ||
             height != rtLastHeight ||
             raytracerMethod != lastMethod ||
             rtMaxSteps != lastSteps ||
             bhSchwarzschildRadius != lastBHRS ||
             dopplerMode  != lastDoppler   ||
             dopplerVelScale != lastVelScale ||
             dopplerBrightnessStr != lastBrightStr ||
             dopplerColorStr != lastColorStr ||
             nebulaDetail != lastNebulaDetail ||
             rayTracedObjects.size() != rtLastObjectCount);
  }
  if (!dirty) {
    // Rings live in their own SSBO, so an edit to one leaves rayTracedObjects
    // byte-identical. Without this the RT view would never redraw for a ring.
    dirty = (rtRings.size() != rtLastRings.size()) ||
            (!rtRings.empty() &&
             std::memcmp(rtRings.data(), rtLastRings.data(),
                         rtRings.size() * sizeof(RtRing)) != 0);
  }
  if (!dirty && rayTracedObjects.size() == rtLastObjects.size()) {
    dirty = (std::memcmp(rayTracedObjects.data(), rtLastObjects.data(),
                         rayTracedObjects.size() * sizeof(RayTracerObject)) != 0);
  } else if (!dirty) {
    dirty = true; // size changed but was caught above
  }

  if (!dirty) {
    // Nothing changed — the existing rtOutputTex is still valid.
    return;
  }

  EnsureRtOutputTex(width, height);

  // Upload SSBO — Doppler mode uses a different struct (48 bytes instead of 32)
  if (dopplerMode) {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtDopplerSSBO);
    glBufferData(GL_SHADER_STORAGE_BUFFER,
                 rtDopplerObjects.size() * sizeof(RayTracerObjectDoppler),
                 rtDopplerObjects.data(),
                 GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, rtDopplerSSBO);
  } else {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtSSBO);
    glBufferData(GL_SHADER_STORAGE_BUFFER,
                 rayTracedObjects.size() * sizeof(RayTracerObject),
                 rayTracedObjects.data(),
                 GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, rtSSBO);
  }

  // Free-object triangles (binding 4) — always keep a valid buffer bound.
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtTriSSBO);
  glBufferData(GL_SHADER_STORAGE_BUFFER,
               std::max<size_t>(rtTriangles.size(), 1) * sizeof(RtTri),
               rtTriangles.empty() ? nullptr : rtTriangles.data(), GL_DYNAMIC_DRAW);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, rtTriSSBO);

  glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtNodeSSBO);
  glBufferData(GL_SHADER_STORAGE_BUFFER,
               std::max<size_t>(rtNodes.size(), 1) * sizeof(BVHNode),
               rtNodes.empty() ? nullptr : rtNodes.data(), GL_DYNAMIC_DRAW);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, rtNodeSSBO);

  // Rings (binding 6). Doppler and plain keep separate lists because a ring's
  // owner index addresses whichever object list its shader was handed.
  {
    const std::vector<RtRing>& rl = dopplerMode ? rtDopplerRings : rtRings;
    if (!rtRingSSBO) glGenBuffers(1, &rtRingSSBO);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtRingSSBO);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(rl.size() * sizeof(RtRing)),
                 rl.empty() ? nullptr : rl.data(), GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, rtRingSSBO);
  }

  // Bind output image
  glBindImageTexture(0, rtOutputTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);

  glUseProgram(activeProgram);

  int activeObjectCount = dopplerMode ? (int)rtDopplerObjects.size() : (int)rayTracedObjects.size();
  glUniform1i(locObjectCount, activeObjectCount);
  {
    GLint locRingCount = glGetUniformLocation(activeProgram, "uRingCount");
    if (locRingCount >= 0)
      glUniform1i(locRingCount,
                  (int)(dopplerMode ? rtDopplerRings.size() : rtRings.size()));
  }

  // Build projection matrix (same as transformPerspectiveMesh)
  float aspect = (height > 0) ? (float)width / (float)height : 1.0f;
  float fovy   = zoom * M_PI / 180.0f;
  float f      = 1.0f / std::tan(fovy * 0.5f);
  float zNear  = 0.1f, zFar = 100.0f;
  float proj[16] = {};
  proj[0]  = f / aspect;
  proj[5]  = f;
  proj[10] = (zFar + zNear) / (zNear - zFar);
  proj[11] = -1.0f;
  proj[14] = (2.0f * zFar * zNear) / (zNear - zFar);
  glUniformMatrix4fv(locProj, 1, GL_FALSE, proj);

  // Camera-relative space: RT object positions already have the camera
  // subtracted in double, so the shader camera sits at the origin.
  float cam[3] = { 0.0f, 0.0f, 0.0f };
  glUniform3fv(locCamera, 1, cam);
  if (locViewRot >= 0)
    glUniformMatrix3fv(locViewRot, 1, GL_TRUE, camMatrix);
  glUniform2f(locResolution, (float)width, (float)height);
  if (locMaxBounces >= 0)
    glUniform1i(locMaxBounces, rtMaxBounces);

  // Geodesic/Acyclic-only uniform: max integration steps
  if (effectiveMethod >= 1 && locMaxSteps >= 0)
    glUniform1i(locMaxSteps, rtMaxSteps);

  // Geodesic/Acyclic-only uniform: black hole world-space position
  if (effectiveMethod >= 1 && locBHPos >= 0)
    glUniform3fv(locBHPos, 1, bhPos);

  // Geodesic/Acyclic-only uniform: black hole Schwarzschild radius
  if (effectiveMethod >= 1 && locBHRS >= 0)
    glUniform1f(locBHRS, bhSchwarzschildRadius);

  // Doppler uniforms (when dopplerMode is on — all three Doppler program types use them)
  if (dopplerMode) {
    GLint locVS = glGetUniformLocation(activeProgram, "uDopplerVelScale");
    GLint locBS = glGetUniformLocation(activeProgram, "uDopplerBrightnessStr");
    GLint locCS = glGetUniformLocation(activeProgram, "uDopplerColorStr");
    if (locVS >= 0) glUniform1f(locVS, dopplerVelScale);
    if (locBS >= 0) glUniform1f(locBS, dopplerBrightnessStr);
    if (locCS >= 0) glUniform1f(locCS, dopplerColorStr);
  }

  // Nebula detail — applies to all 6 programs
  {
    GLint locND = glGetUniformLocation(activeProgram, "uNebulaDetail");
    if (locND >= 0) glUniform1f(locND, nebulaDetail);
    GLint locUS = glGetUniformLocation(activeProgram, "uUnresolvedStrength");
    if (locUS >= 0) glUniform1f(locUS, unresolvedStrength);
    GLint locUZ = glGetUniformLocation(activeProgram, "uUnresolvedSize");
    if (locUZ >= 0) glUniform1f(locUZ, unresolvedSize);
    GLint locRC = glGetUniformLocation(activeProgram, "uResolvedCut");
    if (locRC >= 0) glUniform1f(locRC, resolvedCut);
    GLint locGS = glGetUniformLocation(activeProgram, "uGasStrength");
    if (locGS >= 0) glUniform1f(locGS, gasStrength);
    GLint locDS = glGetUniformLocation(activeProgram, "uDustStrength");
    if (locDS >= 0) glUniform1f(locDS, dustStrength);
    GLint locDR = glGetUniformLocation(activeProgram, "uDustReddening");
    if (locDR >= 0) glUniform1f(locDR, dustReddening);
    GLint locDDk = glGetUniformLocation(activeProgram, "uDustDarkest");
    if (locDDk >= 0) glUniform1f(locDDk, dustDarkest);
    GLint locDK = glGetUniformLocation(activeProgram, "uDustContrast");
    if (locDK >= 0) glUniform1f(locDK, dustContrast);
    GLint locDV = glGetUniformLocation(activeProgram, "uDustCoverage");
    if (locDV >= 0) glUniform1f(locDV, dustCoverage);
    GLint locDL = glGetUniformLocation(activeProgram, "uDustClumpScale");
    if (locDL >= 0) glUniform1f(locDL, dustClumpScale);
    GLint locDG = glGetUniformLocation(activeProgram, "uDustGlow");
    if (locDG >= 0) glUniform1f(locDG, dustGlow);
    GLint locPG = glGetUniformLocation(activeProgram, "uDustPhaseG");
    if (locPG >= 0) glUniform1f(locPG, dustPhaseG);
    GLint locDF = glGetUniformLocation(activeProgram, "uDustSampleFrac");
    if (locDF >= 0) glUniform1f(locDF, dustSampleFrac);
    GLint locDI = glGetUniformLocation(activeProgram, "uDustInfluence");
    if (locDI >= 0) glUniform1f(locDI, dustInfluence);
    GLint locDC = glGetUniformLocation(activeProgram, "uDustCenter");
    if (locDC >= 0) glUniform3fv(locDC, 1, dustCenter);
  }

  // Skybox spheremap — applies to all 6 programs
  {
    bool  skyOn  = spheremapEnabled && skyboxTexID != 0;
    GLint locSE  = glGetUniformLocation(activeProgram, "uSkyboxEnabled");
    GLint locSX  = glGetUniformLocation(activeProgram, "uSkyboxExposure");
    if (locSE >= 0) glUniform1i(locSE, skyOn ? 1 : 0);
    if (locSX >= 0) glUniform1f(locSX, spheremapExposure);
    GLint locBG  = glGetUniformLocation(activeProgram, "uBackground");
    if (locBG >= 0) { const vec3 bg = backgroundRGB(); glUniform3f(locBG, bg.x, bg.y, bg.z); }
    if (skyOn) {
      glActiveTexture(GL_TEXTURE2);
      glBindTexture(GL_TEXTURE_2D, skyboxTexID);
    }
    if (rtPlanetTexArray) {
      glActiveTexture(GL_TEXTURE3);
      glBindTexture(GL_TEXTURE_2D_ARRAY, rtPlanetTexArray);
    }
    if (rtNormalTexArray) {
      glActiveTexture(GL_TEXTURE4);
      glBindTexture(GL_TEXTURE_2D_ARRAY, rtNormalTexArray);
    }
    if (rtNightTexArray) {
      glActiveTexture(GL_TEXTURE5);
      glBindTexture(GL_TEXTURE_2D_ARRAY, rtNightTexArray);
    }
    glActiveTexture(GL_TEXTURE0);
  }

  // Watchdog-safe dispatch. A single dispatch of the whole image is fine at low
  // live resolutions, but at high res (720p/1080p) it can exceed the GPU driver's
  // timeout and reset the context — the "frozen RT" the user hit. Tall images are
  // split into horizontal strips near a known-safe size; a glFinish between strips
  // resets the driver's hang timer. Small images keep the single-dispatch fast
  // path, so 80p/240p interactivity is unchanged.
  GLuint gx             = (width  + 15) / 16;
  GLint  locTileOffsetY = glGetUniformLocation(activeProgram, "uTileOffsetY");

  constexpr int STRIP_PIXELS = 160000;                    // ~480p worth per strip
  int stripRows = std::max(4, STRIP_PIXELS / std::max(width, 1));
  stripRows = ((stripRows + 3) / 4) * 4;                  // whole multiple of local_size_y (4)

  auto dispatchT0 = std::chrono::steady_clock::now();
  if (height <= stripRows) {
    if (locTileOffsetY >= 0) glUniform1i(locTileOffsetY, 0);  // full image, no row offset
    glDispatchCompute(gx, (GLuint)((height + 3) / 4), 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
  } else {
    for (int y0 = 0; y0 < height; y0 += stripRows) {
      if (locTileOffsetY >= 0) glUniform1i(locTileOffsetY, y0);
      int rows = std::min(stripRows, height - y0);
      glDispatchCompute(gx, (GLuint)((rows + 3) / 4), 1);
      glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
      glFinish(); // reset the GPU watchdog timer between strips
    }
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
  }
  bench.dispatchMs = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - dispatchT0).count();

  // ── Snapshot state for dirty check next frame ──
  rtLastCamera[0] = cameraTranslate[0] - gCamAnchor[0];
  rtLastCamera[1] = cameraTranslate[1] - gCamAnchor[1];
  rtLastCamera[2] = cameraTranslate[2] - gCamAnchor[2];
  std::memcpy(rtLastViewRot, camMatrix, sizeof(camMatrix));
  rtLastZoom      = zoom;
  rtLastBounces   = rtMaxBounces;
  rtLastWidth     = width;
  rtLastHeight    = height;
  lastMethod      = raytracerMethod;
  lastSteps       = rtMaxSteps;
  lastBHRS             = bhSchwarzschildRadius;
  lastDoppler          = dopplerMode;
  lastVelScale         = dopplerVelScale;
  lastBrightStr        = dopplerBrightnessStr;
  lastColorStr         = dopplerColorStr;
  lastNebulaDetail     = nebulaDetail;
  rtLastObjectCount    = rayTracedObjects.size();
  rtLastObjects        = rayTracedObjects;         // snapshot for memcmp
  rtLastRings          = rtRings;
  rtLastDopplerObjects = rtDopplerObjects;         // snapshot for CaptureImage
  rtLastDopplerRings   = rtDopplerRings;
  rtLastTriangles      = rtTriangles;              // triangle snapshot for recording
  rtLastNodes          = rtNodes;                  // BVH node snapshot for recording
  rtDirty              = false;
}

// ─────────────────────────────────────────────────────────────────────────────
// HDR post-process (RT views): bloom bright-pass + separable blur + ACES tonemap
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::InitPostProcess() {
  GLuint vs = compileShaderFromFile("src/shaders/blitVert.glsl", GL_VERTEX_SHADER);
  if (!vs) { std::cerr << "[post] blitVert compile failed\n"; return; }

  struct { const char* frag; GLuint* prog; } passes[] = {
    {"src/shaders/bloomPrefilterFrag.glsl", &bloomPrefilterProgram},
    {"src/shaders/bloomBlurFrag.glsl",      &bloomBlurProgram},
    {"src/shaders/tonemapFrag.glsl",        &tonemapProgram},
    {"src/shaders/spikeStreakFrag.glsl",    &spikeProgram},
    {"src/shaders/spikeSourceFrag.glsl",    &spikeSourceProgram},
    {"src/shaders/spikeAccumFrag.glsl",     &spikeAccumProgram},
    {"src/shaders/deepSkyFrag.glsl",        &deepSkyProgram},
    {"src/shaders/nebulaCompositeFrag.glsl", &nebulaCompositeProgram},
    {"src/shaders/aeMeterFrag.glsl",        &aeMeterProgram},
    {"src/shaders/aeExposureFrag.glsl",     &aeExposureProgram},
    {"src/shaders/aeSmoothFrag.glsl",       &aeSmoothProgram},
  };
  for (auto& ps : passes) {
    GLuint fs = compileShaderFromFile(ps.frag, GL_FRAGMENT_SHADER);
    if (!fs) { std::cerr << "[post] compile " << ps.frag << " failed\n"; continue; }
    GLuint p = glCreateProgram();
    glAttachShader(p, vs); glAttachShader(p, fs); glLinkProgram(p);
    GLint ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char b[1024]; glGetProgramInfoLog(p, 1024, nullptr, b);
      std::cerr << "[post] link " << ps.frag << ": " << b << "\n";
      glDeleteProgram(p); glDeleteShader(fs); continue; }
    glDeleteShader(fs);
    *ps.prog = p;
  }
  glDeleteShader(vs);

  if (bloomPrefilterProgram) {
    bloomPreLocTex       = glGetUniformLocation(bloomPrefilterProgram, "uTexture");
    bloomPreLocThreshold = glGetUniformLocation(bloomPrefilterProgram, "uThreshold");
  }
  if (bloomBlurProgram) {
    bloomBlurLocTex = glGetUniformLocation(bloomBlurProgram, "uTexture");
    bloomBlurLocDir = glGetUniformLocation(bloomBlurProgram, "uDir");
  }
  if (tonemapProgram) {
    tmLocScene    = glGetUniformLocation(tonemapProgram, "uScene");
    tmLocBloom    = glGetUniformLocation(tonemapProgram, "uBloom");
    tmLocExposure = glGetUniformLocation(tonemapProgram, "uExposure");
    tmLocBloomStr = glGetUniformLocation(tonemapProgram, "uBloomStrength");
    tmLocSpike    = glGetUniformLocation(tonemapProgram, "uSpike");
    tmLocAeExposure = glGetUniformLocation(tonemapProgram, "uAeExposure");
    tmLocAuto     = glGetUniformLocation(tonemapProgram, "uAutoExposure");
    tmLocSpikeStr = glGetUniformLocation(tonemapProgram, "uSpikeStrength");
    tmLocDustDens = glGetUniformLocation(tonemapProgram, "uDustDens");
    tmLocEdgeLight= glGetUniformLocation(tonemapProgram, "uEdgeLight");
    tmLocTexelD   = glGetUniformLocation(tonemapProgram, "uTexelD");
  }
  if (aeMeterProgram) {
    aeMtLocTex     = glGetUniformLocation(aeMeterProgram, "uTexture");
    aeMtLocFirst   = glGetUniformLocation(aeMeterProgram, "uFirst");
    aeMtLocSrcSize = glGetUniformLocation(aeMeterProgram, "uSrcSize");
    aeMtLocHiMode  = glGetUniformLocation(aeMeterProgram, "uHiMode");
    aeMtLocHiPower = glGetUniformLocation(aeMeterProgram, "uHiPower");
  }
  if (aeExposureProgram) {
    aeExLocMeter    = glGetUniformLocation(aeExposureProgram, "uMeter");
    aeExLocExposure = glGetUniformLocation(aeExposureProgram, "uExposure");
    aeExLocLimit    = glGetUniformLocation(aeExposureProgram, "uAeLimit");
    aeExLocHiLimit  = glGetUniformLocation(aeExposureProgram, "uAeHiLimit");
    aeExLocFloor    = glGetUniformLocation(aeExposureProgram, "uAeFloor");
    aeExLocCeil     = glGetUniformLocation(aeExposureProgram, "uAeCeil");
    aeExLocHiPower  = glGetUniformLocation(aeExposureProgram, "uAeHiPower");
  }
  if (aeSmoothProgram) {
    aeSmLocTarget  = glGetUniformLocation(aeSmoothProgram, "uTarget");
    aeSmLocPrev    = glGetUniformLocation(aeSmoothProgram, "uPrev");
    aeSmLocMaxStep = glGetUniformLocation(aeSmoothProgram, "uMaxStep");
    aeSmLocReset   = glGetUniformLocation(aeSmoothProgram, "uReset");
  }
  if (spikeProgram) {
    spkLocTex           = glGetUniformLocation(spikeProgram, "uTexture");
    spkLocTexel         = glGetUniformLocation(spikeProgram, "uTexel");
    spkLocDir           = glGetUniformLocation(spikeProgram, "uDir");
    spkLocStride        = glGetUniformLocation(spikeProgram, "uStride");
    spkLocTaps          = glGetUniformLocation(spikeProgram, "uTaps");
    spkLocDecayPerTexel = glGetUniformLocation(spikeProgram, "uDecayPerTexel");
    spkLocLength        = glGetUniformLocation(spikeProgram, "uLength");
    spkLocChroma        = glGetUniformLocation(spikeProgram, "uChroma");
  }
  if (nebulaCompositeProgram) nebCompLocTex = glGetUniformLocation(nebulaCompositeProgram, "uTexture");
  if (spikeAccumProgram) {
    spkAccLocStreak = glGetUniformLocation(spikeAccumProgram, "uStreak");
    spkAccLocSource = glGetUniformLocation(spikeAccumProgram, "uSource");
    spkAccLocScale  = glGetUniformLocation(spikeAccumProgram, "uScale");
  }
  if (spikeSourceProgram) {
    spkSrcLocTex = glGetUniformLocation(spikeSourceProgram, "uTexture");
  }
}

void Renderer::EnsureBloomTargets(int w, int h) {
  w = std::max(1, w); h = std::max(1, h);
  if (w == bloomTexW && h == bloomTexH && bloomFBO && bloomTex[0] && bloomTex[1] && bloomTex[2]) return;
  if (!bloomFBO) glGenFramebuffers(1, &bloomFBO);
  auto make = [&](GLuint& tex) {
    if (!tex) glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    // The streak ladder's two scratch pictures are read at six taps a pixel,
    // thirty-odd passes a frame, and what that costs is the bytes read: half
    // the size, a fifth off the spike pass, and the finished picture differs
    // by one level at most. SPIKE_FMT=0 = full size.
    static const bool smallFmt = []{ const char* e = std::getenv("SPIKE_FMT"); return !e || std::atoi(e) != 0; }();
    const bool small = smallFmt && (&tex == &spikeTmp[0] || &tex == &spikeTmp[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, small ? GL_R11F_G11F_B10F : GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  };
  for (int i = 0; i < 3; i++) make(bloomTex[i]);   // [0],[1] = bloom ping-pong; [2] = spike streaks
  make(spikeTmp[0]); make(spikeTmp[1]);            // per-direction streak ladder
  glBindTexture(GL_TEXTURE_2D, 0);
  // Clear the spike texture so a composite with spikes disabled never samples
  // uninitialised (possibly NaN) storage.
  glBindFramebuffer(GL_FRAMEBUFFER, bloomFBO);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, bloomTex[2], 0);
  glClearColor(0.f, 0.f, 0.f, 1.f);
  glClear(GL_COLOR_BUFFER_BIT);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  bloomTexW = w; bloomTexH = h;
}

void Renderer::EnsureRecLdr(int w, int h) {
  if (w == recLdrW && h == recLdrH && recLdrFBO && recLdrTex) return;
  if (!recLdrFBO) glGenFramebuffers(1, &recLdrFBO);
  if (!recLdrTex) glGenTextures(1, &recLdrTex);
  glBindTexture(GL_TEXTURE_2D, recLdrTex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glBindTexture(GL_TEXTURE_2D, 0);
  glBindFramebuffer(GL_FRAMEBUFFER, recLdrFBO);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, recLdrTex, 0);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  recLdrW = w; recLdrH = h;
}

// Composite srcHDR (bloom + ACES tonemap + exposure) into the currently bound
// framebuffer/viewport. Saves and restores the caller's FBO + viewport.
// Exact whole-frame mean luminance for auto exposure, reduced to one texel.
// Levels round their size UP and carry a pixel count, so no row or column is
// ever dropped (automatic mipmaps drop them on non-power-of-two sizes, which made
// the metering depend on where a planet sat). Size comes from the texture itself:
// the caller's srcW/srcH are the post size, while an SSAA source is larger.
GLuint Renderer::RunAeMeter(GLuint srcHDR, int role) {
  if (!aeMeterProgram || !aeExposureProgram || !srcHDR) return 0;
  // A second LIVE run in the same frame is the same view: reuse this frame's
  // value. Advancing again would double the transition speed.
  if (role == AePostLive && aeLiveSmooth.valid && aeLiveSmooth.advancedFrame == aeFrameCounter)
    return aeLiveSmooth.tex[aeLiveSmooth.idx];
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, srcHDR);
  GLint sw = 0, sh = 0;
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH,  &sw);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &sh);
  if (sw <= 0 || sh <= 0) return 0;
  if (sw != aeMeterSrcW || sh != aeMeterSrcH || aeMeterTex.empty()) {
    for (GLuint t : aeMeterTex) glDeleteTextures(1, &t);
    aeMeterTex.clear(); aeMeterW.clear(); aeMeterH.clear();
    int w = sw, h = sh;
    do {
      w = (w + 1) / 2; h = (h + 1) / 2;
      GLuint t = 0; glGenTextures(1, &t);
      glBindTexture(GL_TEXTURE_2D, t);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      aeMeterTex.push_back(t); aeMeterW.push_back(w); aeMeterH.push_back(h);
    } while (w > 1 || h > 1);
    aeMeterSrcW = sw; aeMeterSrcH = sh;
  }
  if (!aeMeterFBO) glGenFramebuffers(1, &aeMeterFBO);
  glBindFramebuffer(GL_FRAMEBUFFER, aeMeterFBO);
  // Blending off for the reduction, then put back exactly as found: RunPostProcess
  // never sets it on entry, so with spikes off the composite inherits the caller's
  // blend state, and the meter must not change that.
  const GLboolean blendWas = glIsEnabled(GL_BLEND);
  glDisable(GL_BLEND);
  glUseProgram(aeMeterProgram);
  glBindVertexArray(blitVAO);          // left bound: the rest of the post chain draws with it
  glUniform1i(aeMtLocTex, 0);
  // The brightest REGION is formed at the pass whose output texels span
  // aeHiSize of the frame height. Pass k's output texel covers 2^(k+1) pixels,
  // so an object at least that big keeps its brightness in some window while
  // stars and far dots spread out to nothing. Sized from the SOURCE height, so
  // an SSAA buffer picks a pass one deeper and the region stays the same share.
  const int lastPass = (int)aeMeterTex.size() - 1;
  const double hiPx  = std::max(2.0, (double)aeHiSize * (double)sh);
  const int hiPass   = std::clamp((int)std::lround(std::log2(hiPx)) - 1, 0, lastPass);
  glUniform1f(aeMtLocHiPower, std::clamp(aeHiPower, 1.0f, 8.0f));
  GLuint src = srcHDR; int srcW = sw, srcH = sh;
  for (int k = 0; k <= lastPass; ++k) {
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, aeMeterTex[(size_t)k], 0);
    glViewport(0, 0, aeMeterW[(size_t)k], aeMeterH[(size_t)k]);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, src);
    glUniform1i(aeMtLocFirst, k == 0 ? 1 : 0);
    glUniform2i(aeMtLocSrcSize, srcW, srcH);
    glUniform1i(aeMtLocHiMode, k < hiPass ? 0 : (k == hiPass ? 1 : 2));
    glDrawArrays(GL_TRIANGLES, 0, 6);
    src = aeMeterTex[(size_t)k]; srcW = aeMeterW[(size_t)k]; srcH = aeMeterH[(size_t)k];
  }

  // The exposure itself, once, from the finished meter.
  if (aeExposureProgram) {
    if (!aeExposureTex) {
      glGenTextures(1, &aeExposureTex);
      glBindTexture(GL_TEXTURE_2D, aeExposureTex);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, 1, 1, 0, GL_RED, GL_FLOAT, nullptr);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    if (!aeExposureFBO) glGenFramebuffers(1, &aeExposureFBO);
    glBindFramebuffer(GL_FRAMEBUFFER, aeExposureFBO);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, aeExposureTex, 0);
    glViewport(0, 0, 1, 1);
    glUseProgram(aeExposureProgram);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, aeMeterTex.back());
    glUniform1i(aeExLocMeter, 0);
    glUniform1f(aeExLocExposure, rtExposure);
    const float landDim = (landed || landApproachFade > 0.0f) ? landAeDim : 1.0f;
    glUniform1f(aeExLocLimit,    std::max(aeLimit * landDim, 1e-4f));
    // On the ground the bright thing fills the frame: it is the scene, not a highlight to hold down.
    // Under air more so: the pale band of haze along the horizon is always the brightest region.
    // It comes in with the ground view, in stops: switched on half way, the sky went from dark to bright in a moment.
    float gv = landed ? 1.0f : std::clamp(landApproachFade > 0.0f ? landApproachNear : 0.0f, 0.0f, 1.0f);
    gv = gv * gv * (3.0f - 2.0f * gv);
    const float hiSpace = std::max(aeHiLimit, 1e-6f);
    const float hiLim   = hiSpace * std::pow(std::max(hiSpace, landHasAir ? 0.21f : 0.14f) / hiSpace, gv);
    glUniform1f(aeExLocHiLimit,  std::max(hiLim * landDim, 1e-4f));
    glUniform1f(aeExLocHiPower,  std::clamp(aeHiPower, 1.0f, 8.0f));
    glUniform1f(aeExLocFloor,    std::pow(2.0f, std::min(aeMaxDarkenStops, 0.0f)));
    // A frame of stars may rise exactly far enough to undo the star field
    // dimming (stars and sky alike). The raytracer never dims, so no rise there.
    glUniform1f(aeExLocCeil, StarFieldLift() * aeBodyLift);
    glDrawArrays(GL_TRIANGLES, 0, 6);
  }

  // ── Transition ──
  // aeExposureTex now holds this image's TARGET. Live and Record step their own
  // current value toward it (aeSmoothFrag); Snap uses the target as it is.
  GLuint result = aeExposureTex;
  if (role != AePostSnap && aeSmoothProgram) {
    AeSmoothState& st = (role == AePostRecord) ? aeRecSmooth : aeLiveSmooth;
    float dt = 0.0f;
    if (role == AePostRecord) {
      dt = 1.0f / (float)std::max(recordFps, 1);          // video time, not render time
    } else {
      const auto now = std::chrono::steady_clock::now();
      if (st.valid) dt = (float)std::chrono::duration<double>(now - aeLiveLastTime).count();
      aeLiveLastTime = now;
      dt = std::clamp(dt, 0.0f, 0.25f);                    // a long hitch is one bounded step
      if (st.valid && ExploreRecording() && xrecMode != 0) dt = 1.0f / (float)ExploreRecordFps();
    }
    for (GLuint& t : st.tex) {
      if (t) continue;
      glGenTextures(1, &t);
      glBindTexture(GL_TEXTURE_2D, t);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, 1, 1, 0, GL_RED, GL_FLOAT, nullptr);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      st.valid = false;                                    // fresh storage: nothing to ease from
    }
    const int dst = 1 - st.idx;
    if (!aeSmoothFBO) glGenFramebuffers(1, &aeSmoothFBO);
    glBindFramebuffer(GL_FRAMEBUFFER, aeSmoothFBO);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, st.tex[dst], 0);
    glViewport(0, 0, 1, 1);
    glUseProgram(aeSmoothProgram);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, aeExposureTex);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, st.tex[st.idx]);
    glUniform1i(aeSmLocTarget, 0);
    glUniform1i(aeSmLocPrev, 1);
    glUniform1f(aeSmLocMaxStep, std::max(aeSpeedStops, 0.0f) * dt);
    glUniform1i(aeSmLocReset, st.valid ? 0 : 1);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    st.idx = dst;
    st.valid = true;
    st.advancedFrame = aeFrameCounter;
    result = st.tex[st.idx];
    // Hand the value to the CPU a frame late (see exposureShownCpu). The 1x1
    // target just written is still the bound framebuffer.
    if (role == AePostLive && exploring()) {
      if (!aeReadPbo[0]) {
        glGenBuffers(2, aeReadPbo);
        for (GLuint b : aeReadPbo) {
          glBindBuffer(GL_PIXEL_PACK_BUFFER, b);
          glBufferData(GL_PIXEL_PACK_BUFFER, sizeof(float), nullptr, GL_STREAM_READ);
        }
      }
      glReadBuffer(GL_COLOR_ATTACHMENT0);
      glBindBuffer(GL_PIXEL_PACK_BUFFER, aeReadPbo[aeReadIdx]);
      glReadPixels(0, 0, 1, 1, GL_RED, GL_FLOAT, nullptr);          // queued, not waited for
      if (aeReadPrimed) {
        float v = -1.0f;
        glBindBuffer(GL_PIXEL_PACK_BUFFER, aeReadPbo[1 - aeReadIdx]);   // last frame's
        glGetBufferSubData(GL_PIXEL_PACK_BUFFER, 0, sizeof(float), &v);
        if (v > 0.0f && std::isfinite(v)) exposureShownCpu = v;
      }
      glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      aeReadIdx = 1 - aeReadIdx;
      aeReadPrimed = true;
    }
  }
  if (blendWas) glEnable(GL_BLEND);
  return result;
}

void Renderer::RunPostProcess(GLuint srcHDR, int srcW, int srcH) {
  if (!tonemapProgram || !bloomPrefilterProgram || !bloomBlurProgram) {
    // Post chain unavailable — plain passthrough so RT still shows.
    if (!blitProgram) return;
    glDisable(GL_DEPTH_TEST);
    glUseProgram(blitProgram);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, srcHDR);
    glUniform1i(blitLocTexture, 0);
    glBindVertexArray(blitVAO); glDrawArrays(GL_TRIANGLES, 0, 6); glBindVertexArray(0);
    glEnable(GL_DEPTH_TEST);
    return;
  }

  GLint dstFBO = 0; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &dstFBO);
  GLint vp[4];      glGetIntegerv(GL_VIEWPORT, vp);

  int bw = std::max(1, srcW / 2), bh = std::max(1, srcH / 2);
  EnsureBloomTargets(bw, bh);

  // ── Dust-density map (screen-space rim light) ──
  // Re-draw this frame's cloud dust sprites, additively, into a half-res
  // single-channel target. The tonemap turns its gradient + the blurred bloom
  // (the aggregated starlight field) into lit cloud edges.
  bool rimOn = edgeLightStrength > 0.0f && !rimClouds.empty();
  int  densW = bw, densH = bh;       // the part of the density map drawn into this frame
  if (rimOn) {
    PerfScope perfScope("edge light density pass");
    if (bw != dustDensW || bh != dustDensH || !dustDensFBO) {
      if (!dustDensFBO) glGenFramebuffers(1, &dustDensFBO);
      if (!dustDensTex) glGenTextures(1, &dustDensTex);
      glBindTexture(GL_TEXTURE_2D, dustDensTex);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, bw, bh, 0, GL_RGBA, GL_FLOAT, nullptr);   // R density, G x its world-lit factor, B x how much lit-body edge light its cloud takes
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glBindFramebuffer(GL_FRAMEBUFFER, dustDensFBO);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dustDensTex, 0);
      dustDensW = bw; dustDensH = bh;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, dustDensFBO);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dustDensTex, 0);
    // While the camera moves the soft layers are drawn smaller (Motion
    // Detail), and so is this map: into a corner of its texture, which the
    // tonemap then reads stretched over the view (uDensK). DENS_MOTION=0 = off.
    static const bool densMotion = []{ const char* e = std::getenv("DENS_MOTION"); return !e || std::atoi(e) != 0; }();
    if (densMotion && softPassScale < 0.999f) {
      const float dm = std::sqrt(std::clamp(softPassScale, 0.25f, 1.0f));
      densW = std::max(1, (int)std::lround((float)bw * dm));
      densH = std::max(1, (int)std::lround((float)bh * dm));
    }
    glViewport(0, 0, densW, densH);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    if (densW < bw || densH < bh) {
      glEnable(GL_SCISSOR_TEST); glScissor(0, 0, densW, densH);
      glClear(GL_COLOR_BUFFER_BIT);
      glDisable(GL_SCISSOR_TEST);
    } else
    glClear(GL_COLOR_BUFFER_BIT);
    // This pass has always drawn every cloud with whatever the dust loop left
    // on the shared program (the last cloud's values), and that is part of the
    // tuned look, so with no per-cloud looks in play it is left exactly so.
    // Once any cloud has a look of its own, that cloud writes its density with
    // its own dust, and the others are put back to what they had: the
    // project's values at the dust scale the loop ended on.
    bool anyLook = false;
    for (RenderedObject* rc : rimClouds) if (!rc->farBatched && rc->hasOwnLook()) { anyLook = true; break; }
    bool needProject = anyLook;       // the dust loop may have ended on a cloud with its own look
    // A far galaxy in the batch is a few pixels of dots: an edge light on it
    // cannot be seen, and one draw each here was the last per-galaxy cost of
    // the far field. RIM_FAR=1 draws them as before.
    static const bool rimFar = []{ const char* e = std::getenv("RIM_FAR"); return e && std::atoi(e) != 0; }();
    for (RenderedObject* rc : rimClouds) {
      if (rc->farBatched && !rimFar) continue;
      if (anyLook) {
        if (!rc->farBatched && rc->hasOwnLook()) { PrepCloudLook(*rc); UploadCloudLook(*rc); needProject = true; }
        else if (needProject) {       // once, not per cloud: there can be thousands of batched galaxies here
          gSpriteRefHeight = spriteRefHeight;
          rc->uploadDustParams(dustStrength, dustReddening, dustDarkest, dustSettle, popColour, starLumSpread,
                               starLumPivot(true), starLumPivot(false), dustCoverage, dustClumpScale,
                               dustLoopInfluence, dustContrast);
          needProject = false;
        }
      }
      rc->renderCloudDustDensity(cameraTranslate, camMatrix, zoom, bw, bh, (float)densH / (float)bh);
    }

    if (std::getenv("RIM_DEBUG")) {
      std::vector<float> px((size_t)bw * bh * 2);
      glReadPixels(0, 0, bw, bh, GL_RG, GL_FLOAT, px.data());
      FILE* f = fopen("/tmp/dens_sharp.pgm", "wb");
      if (f) {
        fprintf(f, "P5\n%d %d\n255\n", bw, bh);
        for (int y = bh - 1; y >= 0; --y)
          for (int x = 0; x < bw; ++x) {
            int v = (int)(px[((size_t)y * bw + x) * 2] * 32.0f);
            fputc(v < 0 ? 0 : (v > 255 ? 255 : v), f);
          }
        fclose(f);
      }
    }
  }

  glDisable(GL_DEPTH_TEST);
  glBindVertexArray(blitVAO);

  // Auto exposure: meter the frame and compute this frame's exposure FIRST. The
  // spike source reads it (onset is a saturation level on the exposed image),
  // and so does the tonemap. Every pass below rebinds its own target and program.
  GLuint aeTex = 0;
  { PerfScope ps("post: exposure meter"); aeTex = autoExposure ? RunAeMeter(srcHDR, aePostRole) : 0; }
  const bool aeLive = aeTex != 0;
  std::optional<PerfScope> postScope;
  postScope.emplace("post: bright pass");

  glBindFramebuffer(GL_FRAMEBUFFER, bloomFBO);
  glViewport(0, 0, bw, bh);

  // Bright-pass: srcHDR → bloomTex[0]
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, bloomTex[0], 0);
  glUseProgram(bloomPrefilterProgram);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, srcHDR);
  glUniform1i(bloomPreLocTex, 0);
  glUniform1f(bloomPreLocThreshold, bloomThreshold);
  {
    // Glare limit (see bloomPrefilterFrag). GLARE_LIMIT overrides it headlessly.
    static const float envGlare = []{ const char* e = std::getenv("GLARE_LIMIT"); return e ? (float)std::atof(e) : -1.0f; }();
    GLint l;
    if ((l = glGetUniformLocation(bloomPrefilterProgram, "uGlareLimit")) >= 0)
      glUniform1f(l, envGlare >= 0.0f ? envGlare : glareLimit);
    if ((l = glGetUniformLocation(bloomPrefilterProgram, "uExposure")) >= 0) glUniform1f(l, ManualExposure());
    if ((l = glGetUniformLocation(bloomPrefilterProgram, "uAutoExposure")) >= 0) glUniform1i(l, aeLive ? 1 : 0);
    if ((l = glGetUniformLocation(bloomPrefilterProgram, "uAeExposure")) >= 0) glUniform1i(l, 5);
    glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_2D, aeTex);
    glActiveTexture(GL_TEXTURE0);
    // Planets and moons only reflect light: where one is on screen, less of it
    // is handed to the glare. Same projection as the tonemap's discs below.
    static const float envRefl = []{ const char* e = std::getenv("REFL_GLARE"); return e ? (float)std::atof(e) : -1.0f; }();
    const float refl = envRefl >= 0.0f ? envRefl : reflGlareLimit;
    constexpr int kMaxRefl = 16;
    struct Disc { float x, y, r; };
    std::vector<Disc> cand;
    if (refl > 0.0f)
      for (const RimOccluder& oc : rimOccluders) {
        if (!oc.reflects) continue;
        float sx, sy, esx, esy, pr = 2.0f;
        if (!RelToScreen(oc.rel, sx, sy)) continue;
        const float effR = oc.radius * 1.06f;
        if (RelToScreen({oc.rel.x + camMatrix[0]*effR, oc.rel.y + camMatrix[1]*effR, oc.rel.z + camMatrix[2]*effR}, esx, esy))
          pr = std::max(std::sqrt((esx - sx) * (esx - sx) + (esy - sy) * (esy - sy)) + 1.0f, 2.0f);
        cand.push_back(Disc{ sx - sceneImageOffX, (float)sceneRenderH - (sy - sceneImageOffY), pr });
      }
    std::sort(cand.begin(), cand.end(), [](const Disc& a, const Disc& b) { return a.r > b.r; });
    const int nd = std::min((int)cand.size(), kMaxRefl);
    float discs[kMaxRefl * 4] = {0};
    for (int i = 0; i < nd; i++) { discs[i*4] = cand[i].x; discs[i*4+1] = cand[i].y; discs[i*4+2] = cand[i].r; discs[i*4+3] = 1.0f; }
    if ((l = glGetUniformLocation(bloomPrefilterProgram, "uReflCount")) >= 0) glUniform1i(l, nd);
    if (nd > 0 && (l = glGetUniformLocation(bloomPrefilterProgram, "uReflDiscs")) >= 0) glUniform4fv(l, kMaxRefl, discs);
    if ((l = glGetUniformLocation(bloomPrefilterProgram, "uReflGlare")) >= 0) glUniform1f(l, refl);
    if ((l = glGetUniformLocation(bloomPrefilterProgram, "uSceneSize")) >= 0) glUniform2f(l, (float)sceneRenderW, (float)sceneRenderH);
  }
  glDrawArrays(GL_TRIANGLES, 0, 6);
  postScope.reset(); postScope.emplace("post: spikes");

  // Diffraction spikes. Two cheap passes before the blur overwrites tex0:
  //  (1) isolate point sources (bloomTex[0] → bloomTex[1]) so only stars spike —
  //      lit planets and the far-away galaxy blob are extended, so they drop out;
  //  (2) streak those isolated points into bloomTex[2].
  bool spikesOn = spikeProgram && spikeSourceProgram && spikeAccumProgram && spikeStrength > 0.0f && spikeCount > 0;
  if (spikesOn) {
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, bloomTex[1], 0);
    glUseProgram(spikeSourceProgram);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, bloomTex[0]);
    glUniform1i(spkSrcLocTex, 0);
    // Spikes mark SATURATION, so a source must clear a level, not merely beat
    // its neighbours. The level is on the EXPOSED image — the shader divides it
    // by this frame's exposure — so exposed for Saturn only Saturn and the Sun
    // spike, and exposed for a star field the bright stars do.
    { GLint l = glGetUniformLocation(spikeSourceProgram, "uSpikeFloor");
      if (l >= 0) glUniform1f(l, spikeThreshold); }
    { GLint l = glGetUniformLocation(spikeSourceProgram, "uExposure");
      if (l >= 0) glUniform1f(l, ManualExposure()); }
    { GLint l = glGetUniformLocation(spikeSourceProgram, "uAutoExposure");
      if (l >= 0) glUniform1i(l, aeLive ? 1 : 0); }
    { GLint l = glGetUniformLocation(spikeSourceProgram, "uAeExposure");
      if (l >= 0) glUniform1i(l, 5); }
    glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_2D, aeTex);
    glActiveTexture(GL_TEXTURE0);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    // Streak the isolated sources: per direction, an à-trous ladder of three
    // passes with strides 1, K, K^2 (K = cbrt of the reach), then add the
    // finished streak into bloomTex[2]. Continuous at any resolution, and the
    // tap count barely grows with it (see spikeStreakFrag).
    const float len = spikeLength * 0.5f * (float)std::min(bw, bh);   // reach in texels
    const int   K   = std::clamp((int)std::ceil(std::cbrt((double)len)), 2, 16);
    const float decayPerTexel = spikeDecay * 3.0f / std::max(len, 1.0f);   // == old exp(-decay*t*3), t = D/len
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, bloomTex[2], 0);
    glClearColor(0.f, 0.f, 0.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    struct Fan { int count; float base; float lenScale; float weight; };
    const Fan fans[2] = { { std::clamp(spikeCount, 1, 8), spikeAngle, 1.0f, 1.0f },
                          { 2, spikeAngle + 1.5707963f, 0.8f, spikeSecondary } };
    for (const Fan& f : fans) {
      if (f.weight <= 0.0f) continue;
      const float fLen = len * f.lenScale;
      for (int d = 0; d < f.count; d++) {
        const float a = f.base + 6.28318530718f * (float)d / (float)f.count;
        const float dx = std::cos(a), dy = std::sin(a);
        GLuint src = bloomTex[1];
        float stride = 1.0f;
        glUseProgram(spikeProgram);
        glUniform2f(spkLocTexel, 1.0f / (float)bw, 1.0f / (float)bh);
        glUniform2f(spkLocDir, dx, dy);
        glUniform1i(spkLocTaps, K);
        glUniform1f(spkLocDecayPerTexel, decayPerTexel * (len / std::max(fLen, 1.0f)));
        glUniform1f(spkLocLength, fLen);
        glUniform1f(spkLocChroma, spikeChroma);
        glUniform1f(glGetUniformLocation(spikeProgram, "uEdgeVary"), ppSpikeVary);
        glUniform1i(spkLocTex, 0);
        for (int pass = 0; pass < 3; pass++) {
          GLuint dst = spikeTmp[pass & 1];
          glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
          glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, src);
          glUniform1f(spkLocStride, stride);
          {
            float tw[16 * 3];
            const float dec = decayPerTexel * (len / std::max(fLen, 1.0f));
            for (int i = 0; i < 16; ++i) {
              const float D = (float)i * stride;
              const float w = std::exp(-dec * D);
              const float t = std::clamp(D / std::max(fLen, 1.0f), 0.0f, 1.0f);
              for (int c = 0; c < 3; ++c) {
                const float spec = 0.5f + 0.5f * std::cos(6.28318530718f * (t + (c == 0 ? 0.0f : c == 1 ? 0.33f : 0.67f)));
                tw[i * 3 + c] = w * (1.0f + (spec - 1.0f) * spikeChroma * t);
              }
            }
            glUniform3fv(glGetUniformLocation(spikeProgram, "uTapW"), 16, tw);
          }
          glDrawArrays(GL_TRIANGLES, 0, 6);
          src = dst;
          stride *= (float)K;
        }
        // Accumulate (streak - source) * weight / length into the spike texture.
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, bloomTex[2], 0);
        glUseProgram(spikeAccumProgram);
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, src);         glUniform1i(spkAccLocStreak, 0);
        glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, bloomTex[1]); glUniform1i(spkAccLocSource, 1);
        glUniform1f(spkAccLocScale, f.weight / std::max(fLen, 1.0f));
        glUniform2f(glGetUniformLocation(spikeAccumProgram, "uDir"), dx, dy);
        glUniform1f(glGetUniformLocation(spikeAccumProgram, "uTexture"), ppSpikeTexture);
        glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glDisable(GL_BLEND);
        glActiveTexture(GL_TEXTURE0);
      }
    }
  }

  postScope.reset(); postScope.emplace("post: bloom blur");
  // Separable Gaussian: H (tex0→tex1) then V (tex1→tex0)
  glUseProgram(bloomBlurProgram);
  glUniform1i(bloomBlurLocTex, 0);

  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, bloomTex[1], 0);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, bloomTex[0]);
  glUniform2f(bloomBlurLocDir, 1.0f / (float)bw, 0.0f);
  glDrawArrays(GL_TRIANGLES, 0, 6);

  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, bloomTex[0], 0);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, bloomTex[1]);
  glUniform2f(bloomBlurLocDir, 0.0f, 1.0f / (float)bh);
  glDrawArrays(GL_TRIANGLES, 0, 6);

  // The frame's light, added up once: scene + bloom (+ spikes), at the
  // scene's size. The tonemap reads it at up to eleven points a pixel and
  // each read was three lookups (tonemapFrag, uLight). TM_COMBINE: 0 = as
  // before, 1 = scene + bloom, 2 = spikes too.
  static const int combEnv = []{ const char* e = std::getenv("TM_COMBINE"); return e ? std::atoi(e) : 2; }();
  static GLuint combFbo = 0, combTex = 0, combProg = 0;
  static int    combW = 0, combH = 0;
  int comb = (ppAberration > 0.0f || ppEdgeSoft > 0.0f || ppPointSoft > 0.0f) ? combEnv : 0;   // one read a pixel: nothing to save
  if (comb != 0) {
    postScope.reset(); postScope.emplace("post: add up light");
    if (!combProg) {
      const char* vs = "#version 430 core\nout vec2 uv;\nvoid main(){ vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); uv = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
      const char* fs = "#version 430 core\nin vec2 uv; out vec4 o; uniform sampler2D uScene; uniform sampler2D uBloom; uniform sampler2D uSpike; uniform vec2 uK;\n"
                       "void main(){ vec3 l = texture(uScene, uv).rgb + texture(uBloom, uv).rgb * uK.x; if (uK.y > 0.0) l += texture(uSpike, uv).rgb * uK.y; o = vec4(l, 1.0); }\n";
      const GLuint v = glCreateShader(GL_VERTEX_SHADER);   glShaderSource(v, 1, &vs, nullptr); glCompileShader(v);
      const GLuint f = glCreateShader(GL_FRAGMENT_SHADER); glShaderSource(f, 1, &fs, nullptr); glCompileShader(f);
      combProg = glCreateProgram(); glAttachShader(combProg, v); glAttachShader(combProg, f); glLinkProgram(combProg);
      glDeleteShader(v); glDeleteShader(f);
      GLint ok = 0; glGetProgramiv(combProg, GL_LINK_STATUS, &ok);
      if (!ok) { glDeleteProgram(combProg); combProg = 0; }
    }
    if (!combProg) comb = 0;
    else {
      if (!combFbo) { glGenFramebuffers(1, &combFbo); glGenTextures(1, &combTex); }
      if (combW != srcW || combH != srcH) {
        glBindTexture(GL_TEXTURE_2D, combTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, srcW, srcH, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        combW = srcW; combH = srcH;
      }
      glBindFramebuffer(GL_FRAMEBUFFER, combFbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, combTex, 0);
      glViewport(0, 0, srcW, srcH);
      glUseProgram(combProg);
      glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, srcHDR);      glUniform1i(glGetUniformLocation(combProg, "uScene"), 0);
      glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, bloomTex[0]); glUniform1i(glGetUniformLocation(combProg, "uBloom"), 1);
      glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, bloomTex[2]); glUniform1i(glGetUniformLocation(combProg, "uSpike"), 2);
      const float sg = spikesOn ? spikeStrength * (rayTracerView ? 1.3f : 1.0f) : 0.0f;
      glUniform2f(glGetUniformLocation(combProg, "uK"), bloomStrength, comb == 2 ? sg : 0.0f);
      glDrawArrays(GL_TRIANGLES, 0, 3);
    }
  }
  postScope.reset(); postScope.emplace("post: tonemap");
  // Composite → the caller's framebuffer/viewport
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)dstFBO);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  glUseProgram(tonemapProgram);
  glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_2D, comb != 0 ? combTex : 0);
  glUniform1i(glGetUniformLocation(tonemapProgram, "uLight"), 6);
  glUniform1i(glGetUniformLocation(tonemapProgram, "uCombined"), comb);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, srcHDR);     glUniform1i(tmLocScene, 0);
  glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, bloomTex[0]); glUniform1i(tmLocBloom, 1);
  glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, bloomTex[2]); glUniform1i(tmLocSpike, 2);
  glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, rimOn ? dustDensTex : 0); glUniform1i(tmLocDustDens, 3);
  {
    // The ground hides the dust behind it (landingMode.cpp sets this per pass).
    const bool cover = rimOn && landCoverTex != 0 && landCoverFade > 0.0f;
    glActiveTexture(GL_TEXTURE7); glBindTexture(GL_TEXTURE_2D, cover ? landCoverTex : 0);
    glUniform1i(glGetUniformLocation(tonemapProgram, "uLandCover"), 7);
    glUniform1f(glGetUniformLocation(tonemapProgram, "uLandCoverOn"), cover ? landCoverFade : 0.0f);
    glActiveTexture(GL_TEXTURE8); glBindTexture(GL_TEXTURE_2D, cover ? landSkyCoverTex : 0);
    glUniform1i(glGetUniformLocation(tonemapProgram, "uLandSky"), 8);
    glUniform1f(glGetUniformLocation(tonemapProgram, "uLandSkyOn"), (cover && landSkyCoverTex != 0) ? 1.0f : 0.0f);
  }
  glUniform4f(glGetUniformLocation(tonemapProgram, "uDensK"), (float)densW / (float)bw, (float)densH / (float)bh,
              ((float)densW - 0.5f) / (float)bw, ((float)densH - 0.5f) / (float)bh);
  softPassScale = 1.0f;
  glUniform1f(tmLocEdgeLight, rimOn ? edgeLightStrength : 0.0f);
  {
    // Dust lit as a body (tonemapFrag, uEdgeVol). EDGE_VOL=0 = the outline alone, as before.
    static const int volEnv = []{ const char* e = std::getenv("EDGE_VOL"); return e ? std::atoi(e) : -1; }();
    const GLint l = glGetUniformLocation(tonemapProgram, "uEdgeVol");
    if (l >= 0) glUniform3f(l, (volEnv >= 0 ? volEnv != 0 : edgeBody) ? 1.0f : 0.0f, edgeReach, edgeShadow);
  }
  glUniform2f(tmLocTexelD, 1.0f / (float)bw, 1.0f / (float)bh);
  // Solid-body screen discs (planets + their atmosphere shells): the tonemap
  // suppresses dust glow inside them so nothing shines THROUGH a planet.
  // Projected with the same RelToScreen the selection UI uses — proven math.
  {
    struct Disc { float x, y, r; };
    constexpr int kMaxDiscs = 8;        // must match uOccDiscs[] in tonemapFrag
    // Every body in front of the camera is a candidate. This list used to
    // stop at 64 in list order, so in a scene with more bodies than that the
    // planet in front of you could be left out however large it was.
    static std::vector<Disc> cand;
    cand.clear();
    int  nc = 0, overflow = 0;
    static std::vector<Disc> holes;     // black holes' shadows, as drawn: see uSolid in the tonemap
    holes.clear();
    for (const RimOccluder& oc : rimOccluders) {
      float sx, sy;
      if (!RelToScreen(oc.rel, sx, sy)) continue;    // behind the camera
      if (oc.holeR > 0.0f) {
        float hx, hy;
        const float hr = oc.holeR * 1.15f;
        if (RelToScreen({oc.rel.x + camMatrix[0]*hr, oc.rel.y + camMatrix[1]*hr, oc.rel.z + camMatrix[2]*hr}, hx, hy))
          holes.push_back(Disc{ sx - sceneImageOffX, (float)sceneRenderH - (sy - sceneImageOffY),
                                std::sqrt((hx - sx) * (hx - sx) + (hy - sy) * (hy - sy)) + 2.0f });
      }
      // radius already carries the size exaggeration: the mesh was generated at
      // visualRadius * activeSizeExag(). Applying it again here scaled the disc
      // by up to 750x and would have blanked the rim across the whole frame.
      const float effR = oc.radius * 1.12f;          // pad to the atmosphere shell
      float esx, esy, pr = 4.0f;
      if (RelToScreen({oc.rel.x + camMatrix[0]*effR,
                       oc.rel.y + camMatrix[1]*effR,
                       oc.rel.z + camMatrix[2]*effR}, esx, esy)) {
        const float ddx = esx - sx, ddy = esy - sy;
        pr = std::max(std::sqrt(ddx*ddx + ddy*ddy), 2.0f);
      }
      // RelToScreen yields overlay coords (top-down, incl. image offset);
      // map into the render target's pixel space the tonemap runs over.
      cand.push_back(Disc{ sx - sceneImageOffX,
                           (float)sceneRenderH - (sy - sceneImageOffY),  // flip to GL bottom-up
                           pr });
      ++nc;
    }
    // Keep the LARGEST discs. The cap is a shader array bound, and filling it in
    // list order let a big near planet leak while a distant speck held a slot.
    std::sort(cand.begin(), cand.end(), [](const Disc& a, const Disc& b) { return a.r > b.r; });
    const int nd = std::min(nc, kMaxDiscs);
    float discs[kMaxDiscs * 4] = {0};
    for (int i = 0; i < nd; i++) {
      discs[i*4+0] = cand[i].x;
      discs[i*4+1] = cand[i].y;
      discs[i*4+2] = cand[i].r;
      discs[i*4+3] = 1.0f;
    }
    // Never drop coverage silently — but only say so when the count changes,
    // this runs every frame.
    if (int over = (nc - nd) + overflow; over > 0) {
      static int lastReported = -1;
      if (over != lastReported) {
        lastReported = over;
        std::cerr << "[rim] " << over << " solid body(ies) past the " << kMaxDiscs
                  << "-disc cap keep their dust glow\n";
      }
    }
    glUniform1i(glGetUniformLocation(tonemapProgram, "uOccCount"), rimOn ? nd : 0);
    if (nd > 0) glUniform4fv(glGetUniformLocation(tonemapProgram, "uOccDiscs"), 8, discs);
    glUniform2f(glGetUniformLocation(tonemapProgram, "uSceneSize"),
                (float)sceneRenderW, (float)sceneRenderH);
    // What is solid, to the pixel: the scene's own depth. A disc is a guess
    // (a circle for what perspective draws as an ellipse, too small from
    // close by, none at all for a body whose middle is behind the camera)
    // and dust behind a planet glowed on it wherever the guess fell short.
    // Not inside a black hole's shadow, which keeps the disc rule it had.
    const GLuint solid = !rimOn ? 0 : srcHDR == cineColorTex ? cineDepthTex : srcHDR == recRasterColorTex ? recRasterDepthTex : 0;
    glActiveTexture(GL_TEXTURE9); glBindTexture(GL_TEXTURE_2D, solid);
    glUniform1i(glGetUniformLocation(tonemapProgram, "uSolidDepth"), 9);
    glUniform1f(glGetUniformLocation(tonemapProgram, "uSolidOn"), solid ? 1.0f : 0.0f);
    std::sort(holes.begin(), holes.end(), [](const Disc& a, const Disc& b) { return a.r > b.r; });      // the four largest
    const int nh = std::min((int)holes.size(), 4);
    float hd[16] = {0};
    for (int i = 0; i < nh; ++i) { hd[i*4] = holes[i].x; hd[i*4+1] = holes[i].y; hd[i*4+2] = holes[i].r; hd[i*4+3] = 1.0f; }
    glUniform1i(glGetUniformLocation(tonemapProgram, "uHoleCount"), nh);
    glUniform4fv(glGetUniformLocation(tonemapProgram, "uHoleDiscs"), 4, hd);
    glActiveTexture(GL_TEXTURE0);
  }
  glUniform1f(tmLocExposure, ManualExposure());
  // ── Auto exposure ── (computed by RunAeMeter before the bright-pass)
  glUniform1i(tmLocAeExposure, 4);
  glUniform1i(tmLocAuto, aeLive ? 1 : 0);
  if (aeLive) { glActiveTexture(GL_TEXTURE4); glBindTexture(GL_TEXTURE_2D, aeTex); }
  glUniform1f(tmLocBloomStr, bloomStrength);
  glUniform1f(glGetUniformLocation(tonemapProgram, "uGrain"),      ppGrain);
  {
    static const char* e = std::getenv("PP_TEST");   // "clip,soft,floor,shadow" for an A/B
    float t[6] = {ppClip, ppPointSoft, ppFloor, ppShadow, ppColour, ppContrast};
    if (e) std::sscanf(e, "%f,%f,%f,%f,%f,%f", &t[0], &t[1], &t[2], &t[3], &t[4], &t[5]);
    glUniform1f(glGetUniformLocation(tonemapProgram, "uColour"),    t[4]);
    glUniform1f(glGetUniformLocation(tonemapProgram, "uContrast"),  t[5]);
    glUniform1f(glGetUniformLocation(tonemapProgram, "uShadow"),    t[3]);
    glUniform1f(glGetUniformLocation(tonemapProgram, "uClip"),      t[0]);
    glUniform1f(glGetUniformLocation(tonemapProgram, "uPointSoft"), t[1]);
    glUniform1f(glGetUniformLocation(tonemapProgram, "uFloor"),     t[2]);
  }
  glUniform1f(glGetUniformLocation(tonemapProgram, "uSkyGlow"),    ppSkyGlow);
  glUniform1f(glGetUniformLocation(tonemapProgram, "uVignette"),   ppVignette);
  glUniform1f(glGetUniformLocation(tonemapProgram, "uAberration"), ppAberration);
  glUniform1f(glGetUniformLocation(tonemapProgram, "uEdgeSoft"),   ppEdgeSoft);
  glUniform1f(glGetUniformLocation(tonemapProgram, "uGrainSeed"),  (float)(aeFrameCounter % 1024ull));
  // RT star cores feed the (shared) spike source less energy than the raster's
  // larger sprites, so RT gets a fixed boost to read as the same population.
  float spikeGain = spikeStrength * (rayTracerView ? 1.3f : 1.0f);
  glUniform1f(tmLocSpikeStr, spikesOn ? spikeGain : 0.0f);
  {
    // A view larger than the scene (exploration drawn at a set height and
    // scaled up): the lens effects and the edge light, up to nineteen lookups
    // a pixel into pictures of the scene's size or smaller, are worked out at
    // the scene's size and the view's pixels read the result with one.
    // TM_SPLIT=0 = one pass, as before.
    static const bool splitEnv = []{ const char* e = std::getenv("TM_SPLIT"); return !e || std::atoi(e) != 0; }();
    static GLuint lensFbo = 0, lensTex = 0;
    static int    lensW = 0, lensH = 0;
    const bool split = splitEnv && comb != 0 && (double)vp[2] * (double)vp[3] > 1.3 * (double)srcW * (double)srcH;
    const GLint lStage = glGetUniformLocation(tonemapProgram, "uStage");
    if (split) {
      if (!lensFbo) { glGenFramebuffers(1, &lensFbo); glGenTextures(1, &lensTex); }
      if (lensW != srcW || lensH != srcH) {
        glActiveTexture(GL_TEXTURE7);
        glBindTexture(GL_TEXTURE_2D, lensTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, srcW, srcH, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
        lensW = srcW; lensH = srcH;
      }
      glBindFramebuffer(GL_FRAMEBUFFER, lensFbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, lensTex, 0);
      glViewport(0, 0, srcW, srcH);
      glUniform1i(lStage, 1);
      glDrawArrays(GL_TRIANGLES, 0, 6);
      postScope.reset(); postScope.emplace("post: tonemap, view size");
      glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)dstFBO);
      glViewport(vp[0], vp[1], vp[2], vp[3]);
      glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_2D, lensTex);
      glUniform1i(lStage, 2);
    } else glUniform1i(lStage, 0);
  }
  glDrawArrays(GL_TRIANGLES, 0, 6);

  if (autoExposure) {
    glActiveTexture(GL_TEXTURE4); glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_2D, 0);
  }
  glActiveTexture(GL_TEXTURE0);
  glBindVertexArray(0);
  glEnable(GL_DEPTH_TEST);
}

// ─────────────────────────────────────────────────────────────────────────────
// BlitRaytracerToScreen — HDR bloom + ACES tonemap of rtOutputTex to the screen
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::BlitRaytracerToScreen() {
  if (!rtOutputTex) return;
  aePostRole = AePostLive;
  RunPostProcess(rtOutputTex, rtTexWidth, rtTexHeight);
}

// ─────────────────────────────────────────────────────────────────────────────
// Recording: Start / Stop / CaptureFrame
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::StartRecording() {
  if (recording) return;

  // Performant cinematic records at the resolution the live view renders at, so
  // the video can never come out smaller than what was previewed.
  if (cinematicRaster && sceneRenderW > 0 && sceneRenderH > 0)
    RasterRenderSize(sceneRenderW, sceneRenderH, recordWidth, recordHeight);

  // Ensure even dimensions (x264 requires it)
  int w = recordWidth  & ~1;
  int h = recordHeight & ~1;
  if (w < 16) w = 16;
  if (h < 16) h = 16;
  recordWidth = w;
  recordHeight = h;

  // Recording captures the compute-shader raytracer into its own FBO, so the
  // raytracer must be enabled — but we do NOT touch which view is on screen
  // (no surprise main/PiP flip). Both are restored in StopRecording.
  recSavedRtEnabled = cinematicViewEnabled;
  cinematicViewEnabled  = true;

  char cmd[512];
  snprintf(cmd, sizeof(cmd),
    "ffmpeg -y -f rawvideo -pix_fmt rgba -s %dx%d -r %d -i - "
    "-c:v libx264 -pix_fmt yuv420p -preset fast \"%s\" 2>/dev/null",
    w, h, recordFps, recordPathBuf);

  ffmpegPipe = popen(cmd, "w");
  if (!ffmpegPipe) {
    std::cerr << "[REC] Failed to open ffmpeg pipe\n";
    return;
  }
  recording = true;
  recordedFrames = 0;
  pixelBuffer.resize((size_t)w * h * 4);
  recFrameStripY = -1;
  recFrameActive = false;

  // RT assembles each frame over many ticks (one strip/tick), so vsync would add
  // huge per-tick waits — disable it. The raster path captures a whole frame per
  // tick, so keep vsync to cap the capture rate (avoids an uncapped, fast video).
  if (!cinematicRaster) glfwSwapInterval(0);

  // Reset bench recording accumulators
  bench.recDispatchTotal = 0.0;
  bench.recLastFrameMs   = 0.0;
  bench.recWallStart     = std::chrono::steady_clock::now();

  std::cout << "[REC] Recording started: " << recordPathBuf
            << " (" << w << "x" << h << " @ " << recordFps << " fps)\n";
}

void Renderer::StopRecording() {
  if (!recording) return;
  if (ffmpegPipe) {
    pclose(ffmpegPipe);
    ffmpegPipe = nullptr;
  }
  recording = false;
  recFrameStripY = -1;
  recFrameActive = false;

  // Restore the raytracer-enabled state we forced on in StartRecording.
  cinematicViewEnabled = recSavedRtEnabled;

  // Restore vsync
  glfwSwapInterval(1);

  // Finalise bench summary
  double wallSecs = std::chrono::duration<double>(
      std::chrono::steady_clock::now() - bench.recWallStart).count();
  bench.sumFrames          = recordedFrames;
  bench.sumWallSecs        = wallSecs;
  bench.sumAvgDispatchMs   = (recordedFrames > 0)
                              ? bench.recDispatchTotal / recordedFrames : 0.0;
  bench.sumAvgFps          = (wallSecs > 0.0) ? recordedFrames / wallSecs : 0.0;
  bench.sumWidth           = recordWidth;
  bench.sumHeight          = recordHeight;
  bench.sumMethod          = raytracerMethod;
  bench.sumObjects         = (int)rtLastObjectCount;
  std::snprintf(bench.sumFile, sizeof(bench.sumFile), "%s", recordPathBuf);
  bench.showSummary        = true;

  const char* methodName[] = { "Simple", "Geodesic", "Geodesic Acyclic" };
  const char* mName = (raytracerMethod >= 0 && raytracerMethod <= 2)
                       ? methodName[raytracerMethod] : "?";
  std::cout << "[BENCH] Recording complete\n"
            << "  File:         " << recordPathBuf << "\n"
            << "  Resolution:   " << recordWidth << "x" << recordHeight << "\n"
            << "  Method:       " << mName << "\n"
            << "  Objects (RT): " << rtLastObjectCount << "\n"
            << "  Frames:       " << recordedFrames
                                  << "  (" << (recordedFrames / (double)recordFps) << "s @ "
                                  << recordFps << " fps)\n"
            << "  Wall time:    " << wallSecs << "s\n"
            << "  Avg dispatch: " << bench.sumAvgDispatchMs << " ms/frame\n"
            << "  Avg fps:      " << bench.sumAvgFps << "\n";

  recordedFrames = 0;
}

void Renderer::CaptureFrame(int w, int h) {
  if (!recording || !ffmpegPipe || !recOutputTex) return;
  if ((int)pixelBuffer.size() != w * h * 4) pixelBuffer.resize((size_t)w * h * 4);

  // Ensure all GPU work (compute shader writes) is complete before CPU readback.
  // glMemoryBarrier alone only guarantees visibility for subsequent shader reads,
  // not for CPU-side glGetTexImage — glFinish blocks until the GPU is done.
  glFinish();

  // HDR recording output → bloom + ACES tonemap into an 8-bit target, then read.
  EnsureRecLdr(w, h);
  glBindFramebuffer(GL_FRAMEBUFFER, recLdrFBO);
  glViewport(0, 0, w, h);
  aePostRole = AePostRecord;   // see AePostRole
  RunPostProcess(recOutputTex, w, h);
  aePostRole = AePostLive;
  glFinish();
  glBindTexture(GL_TEXTURE_2D, recLdrTex);
  glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixelBuffer.data());
  glBindFramebuffer(GL_FRAMEBUFFER, 0);

  // Flip rows (OpenGL is bottom-up, ffmpeg expects top-down)
  int rowBytes = w * 4;
  std::vector<uint8_t> rowTemp((size_t)rowBytes);
  for (int y = 0; y < h / 2; y++) {
    uint8_t* top = pixelBuffer.data() + y * rowBytes;
    uint8_t* bot = pixelBuffer.data() + (h - 1 - y) * rowBytes;
    std::memcpy(rowTemp.data(), top, rowBytes);
    std::memcpy(top, bot, rowBytes);
    std::memcpy(bot, rowTemp.data(), rowBytes);
  }

  fwrite(pixelBuffer.data(), 1, pixelBuffer.size(), ffmpegPipe);
  recordedFrames++;
}

// ─────────────────────────────────────────────────────────────────────────────
// Performant-cinematic capture: screenshots + video of the rasterized view
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::EnsureRecRasterFBO(int w, int h) {
  if (w == recRasterW && h == recRasterH && recRasterFBO) return;
  if (recRasterFBO)      { glDeleteFramebuffers(1, &recRasterFBO);      recRasterFBO = 0; }
  if (recRasterColorTex) { glDeleteTextures(1, &recRasterColorTex);     recRasterColorTex = 0; }
  if (recRasterDepthRBO) { glDeleteRenderbuffers(1, &recRasterDepthRBO); recRasterDepthRBO = 0; }
  if (recRasterDepthTex) { glDeleteTextures(1, &recRasterDepthTex);     recRasterDepthTex = 0; }
  recRasterW = w; recRasterH = h;
  glGenFramebuffers(1, &recRasterFBO);
  glBindFramebuffer(GL_FRAMEBUFFER, recRasterFBO);
  glGenTextures(1, &recRasterColorTex);
  glBindTexture(GL_TEXTURE_2D, recRasterColorTex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, recRasterColorTex, 0);
  // Depth as a TEXTURE (not an RBO) so the lens foreground gate can sample it.
  glGenTextures(1, &recRasterDepthTex);
  glBindTexture(GL_TEXTURE_2D, recRasterDepthTex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, w, h, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, recRasterDepthTex, 0);
  GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (st != GL_FRAMEBUFFER_COMPLETE)
    std::cerr << "[recRaster] FBO incomplete: 0x" << std::hex << st << std::dec << "\n";
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Renderer::BeginRecordRaster(int w, int h) {
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &recSavedDrawFBO);
  glGetIntegerv(GL_VIEWPORT, recSavedVp);
  // This is a NESTED pass: it re-draws the whole scene, possibly from another
  // camera, and refills the rim lists. It has to start empty and hand the outer
  // pass its own back — sharing them put two copies of every cloud in the
  // density pass (doubling the edge light in a snap AND in the live frame that
  // took it) and left the outer pass holding discs projected with the record
  // camera. The outer pass's resolve runs after this one returns.
  recSavedRimClouds.swap(rimClouds);
  recSavedRimOccluders.swap(rimOccluders);
  rimClouds.clear();
  rimOccluders.clear();
  EnsureRecRasterFBO(w, h);
  glBindFramebuffer(GL_FRAMEBUFFER, recRasterFBO);
  glViewport(0, 0, w, h);
  fbWidth = w; fbHeight = h;                 // projection aspect for the record draw
  currentPixelScale = 1.0f;                  // record FBO is not supersampled
  ClearSceneTarget(true);
}

void Renderer::EndRecordRaster() {
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)recSavedDrawFBO);
  glViewport(recSavedVp[0], recSavedVp[1], recSavedVp[2], recSavedVp[3]);
  fbWidth = recSavedVp[2]; fbHeight = recSavedVp[3];
  rimClouds.swap(recSavedRimClouds);
  rimOccluders.swap(recSavedRimOccluders);
  recSavedRimClouds.clear();      // never hold this pass's stale cloud pointers
  recSavedRimOccluders.clear();
}

// The deflection table, built once by integrating the SAME null geodesic the
// ray tracer marches (src/lensForward.cpp). Costs ~150 ms, and only the first
// time a hole is actually resolvable — a scene with no black hole never pays it.
void Renderer::EnsureLensLut() {
  if (lensLutTex) return;
  const std::vector<float>& rg = lensfwd::DeflectionLutRG();
  glGenTextures(1, &lensLutTex);
  glBindTexture(GL_TEXTURE_2D, (GLuint)lensLutTex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RG32F, lensfwd::kLutSize, 1, 0, GL_RG, GL_FLOAT, rg.data());
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glBindTexture(GL_TEXTURE_2D, 0);
  gLfLutTex = lensLutTex;
  if (std::getenv("LENS_LUT_TEST")) { lensfwd::SelfTest(); lensfwd::SolverTest(); }
}

// Shared: post-process recRasterColorTex to LDR and read it back (flipped) into dst.
static void flipRows(uint8_t* p, int w, int h) {
  int rb = w * 4; std::vector<uint8_t> tmp((size_t)rb);
  for (int y = 0; y < h / 2; y++) {
    uint8_t* t = p + (size_t)y * rb;
    uint8_t* b = p + (size_t)(h - 1 - y) * rb;
    std::memcpy(tmp.data(), t, rb); std::memcpy(t, b, rb); std::memcpy(b, tmp.data(), rb);
  }
}

void Renderer::CaptureRecordRasterVideo(int w, int h) {
  if (!recording || !ffmpegPipe) return;
  if ((int)pixelBuffer.size() != w * h * 4) pixelBuffer.resize((size_t)w * h * 4);
  glFinish();
  EnsureRecLdr(w, h);
  glBindFramebuffer(GL_FRAMEBUFFER, recLdrFBO);
  glViewport(0, 0, w, h);
  aePostRole = AePostRecord;   // see AePostRole
  RunPostProcess(recRasterColorTex, w, h);   // bloom + ACES
  aePostRole = AePostLive;
  glFinish();
  glBindTexture(GL_TEXTURE_2D, recLdrTex);
  glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixelBuffer.data());
  flipRows(pixelBuffer.data(), w, h);
  fwrite(pixelBuffer.data(), 1, pixelBuffer.size(), ffmpegPipe);
  recordedFrames++;
}

void Renderer::CaptureRecordRasterImage(int w, int h) {
  glFinish();
  std::vector<uint8_t> pixels((size_t)w * h * 4);
  EnsureRecLdr(w, h);
  glBindFramebuffer(GL_FRAMEBUFFER, recLdrFBO);
  glViewport(0, 0, w, h);
  aePostRole = AePostSnap;   // see AePostRole
  RunPostProcess(recRasterColorTex, w, h);
  aePostRole = AePostLive;
  glFinish();
  glBindTexture(GL_TEXTURE_2D, recLdrTex);
  glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
  flipRows(pixels.data(), w, h);

  char cmd[512];
  std::snprintf(cmd, sizeof(cmd),
    "ffmpeg -y -f rawvideo -pix_fmt rgba -s %dx%d -i - "
    "-frames:v 1 -update 1 \"%s\" 2>/dev/null", w, h, imagePathBuf);
  FILE* pipe = popen(cmd, "w");
  if (!pipe) { std::cerr << "[IMG] Failed to open ffmpeg pipe\n"; return; }
  fwrite(pixels.data(), 1, pixels.size(), pipe);
  pclose(pipe);
  std::cout << "[IMG] Saved: " << imagePathBuf << " (" << w << "x" << h << ")\n";

  if (projectImageBuf[0] == '\0') {
    std::strncpy(projectImageBuf, imagePathBuf, sizeof(projectImageBuf) - 1);
    projectImageBuf[sizeof(projectImageBuf) - 1] = '\0';
  }
  showImgSavedDialog = true;
  std::snprintf(imgSavedPath, sizeof(imgSavedPath), "%s (%dx%d)", imagePathBuf, w, h);
}

// ─────────────────────────────────────────────────────────────────────────────
// CaptureImage — render one frame with the raytracer at recording resolution
//                and pipe through ffmpeg to produce an image file
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::CaptureImage() {
  if (!rtComputeProgram) {
    std::cerr << "[IMG] Raytracer compute program not available\n";
    return;
  }

  int w = recordWidth;
  int h = recordHeight;
  if (w <= 0 || h <= 0) return;

  // Select shader based on current rendering method (same logic as DispatchRaytracer)
  bool needsBH_cap = (raytracerMethod == 1 || raytracerMethod == 2);
  float bhPos[3] = {0.0f, 0.0f, -3.0f};
  bool  hasBH = false;
  int   effectiveMethod = raytracerMethod;
  if (needsBH_cap) {
    for (const auto& obj : rtLastObjects) {
      int otype = (int)(obj.objectType + 0.5f);
      if (otype == 3) {
        bhPos[0] = obj.coordinates.x;
        bhPos[1] = obj.coordinates.y;
        bhPos[2] = obj.coordinates.z;
        hasBH = true;
        break;
      }
    }
    if (!hasBH) effectiveMethod = 0;
  }

  GLuint activeProgram;
  GLint locObjectCount, locProj, locCamera, locViewRot, locResolution, locMaxBounces;
  GLint locMaxSteps = -1, locBHPos = -1, locBHRS = -1;

  if (dopplerMode) {
    if (effectiveMethod == 2) {
      activeProgram = acyclicDopplerComputeProgram;
      locObjectCount = adLocObjectCount; locProj = adLocProj; locCamera = adLocCamera;
      locViewRot = adLocViewRot; locResolution = adLocResolution; locMaxBounces = adLocMaxBounces;
      locMaxSteps = adLocMaxSteps; locBHPos = adLocBHPos; locBHRS = adLocBHRS;
    } else if (effectiveMethod == 1) {
      activeProgram = geodesicDopplerComputeProgram;
      locObjectCount = gdLocObjectCount; locProj = gdLocProj; locCamera = gdLocCamera;
      locViewRot = gdLocViewRot; locResolution = gdLocResolution; locMaxBounces = gdLocMaxBounces;
      locMaxSteps = gdLocMaxSteps; locBHPos = gdLocBHPos; locBHRS = gdLocBHRS;
    } else {
      activeProgram = rtDopplerComputeProgram;
      locObjectCount = rtdLocObjectCount; locProj = rtdLocProj; locCamera = rtdLocCamera;
      locViewRot = rtdLocViewRot; locResolution = rtdLocResolution; locMaxBounces = rtdLocMaxBounces;
    }
  } else {
    if (effectiveMethod == 2) {
      activeProgram    = acyclicComputeProgram;
      locObjectCount   = acyLocObjectCount; locProj = acyLocProj; locCamera = acyLocCamera;
      locViewRot = acyLocViewRot; locResolution = acyLocResolution; locMaxBounces = acyLocMaxBounces;
      locMaxSteps = acyLocMaxSteps; locBHPos = acyLocBHPos; locBHRS = acyLocBHRS;
    } else if (effectiveMethod == 1) {
      activeProgram    = geodesicComputeProgram;
      locObjectCount   = geoLocObjectCount; locProj = geoLocProj; locCamera = geoLocCamera;
      locViewRot = geoLocViewRot; locResolution = geoLocResolution; locMaxBounces = geoLocMaxBounces;
      locMaxSteps = geoLocMaxSteps; locBHPos = geoLocBHPos; locBHRS = geoLocBHRS;
    } else {
      activeProgram    = rtComputeProgram;
      locObjectCount   = rtLocObjectCount; locProj = rtLocProj; locCamera = rtLocCamera;
      locViewRot = rtLocViewRot; locResolution = rtLocResolution; locMaxBounces = rtLocMaxBounces;
    }
  }
  if (!activeProgram) return;

  // Dispatch raytracer at recording resolution into recOutputTex
  EnsureRecOutputTex(w, h);
  glBindImageTexture(0, recOutputTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);

  // Upload SSBO — use snapshot from last DispatchRaytracer call
  if (dopplerMode) {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtDopplerSSBO);
    glBufferData(GL_SHADER_STORAGE_BUFFER,
                 rtLastDopplerObjects.size() * sizeof(RayTracerObjectDoppler),
                 rtLastDopplerObjects.data(),
                 GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, rtDopplerSSBO);
  } else {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtSSBO);
    glBufferData(GL_SHADER_STORAGE_BUFFER,
                 rtLastObjects.size() * sizeof(RayTracerObject),
                 rtLastObjects.data(),
                 GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, rtSSBO);
  }

  glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtTriSSBO);
  glBufferData(GL_SHADER_STORAGE_BUFFER,
               std::max<size_t>(rtLastTriangles.size(), 1) * sizeof(RtTri),
               rtLastTriangles.empty() ? nullptr : rtLastTriangles.data(), GL_DYNAMIC_DRAW);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, rtTriSSBO);

  glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtNodeSSBO);
  glBufferData(GL_SHADER_STORAGE_BUFFER,
               std::max<size_t>(rtLastNodes.size(), 1) * sizeof(BVHNode),
               rtLastNodes.empty() ? nullptr : rtLastNodes.data(), GL_DYNAMIC_DRAW);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, rtNodeSSBO);

  // Rings (binding 6). Doppler and plain keep separate lists because a ring's
  // owner index addresses whichever object list its shader was handed.
  {
    const std::vector<RtRing>& rl = dopplerMode ? rtLastDopplerRings : rtLastRings;
    if (!rtRingSSBO) glGenBuffers(1, &rtRingSSBO);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtRingSSBO);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(rl.size() * sizeof(RtRing)),
                 rl.empty() ? nullptr : rl.data(), GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, rtRingSSBO);
  }
  glUseProgram(activeProgram);
  int capObjCount = dopplerMode ? (int)rtLastDopplerObjects.size() : (int)rtLastObjects.size();
  glUniform1i(locObjectCount, capObjCount);
  {
    // Must be the SAME snapshot the SSBO above was filled from, or the count and
    // the buffer disagree and the rings silently vanish.
    GLint locRingCount = glGetUniformLocation(activeProgram, "uRingCount");
    if (locRingCount >= 0)
      glUniform1i(locRingCount,
                  (int)(dopplerMode ? rtLastDopplerRings.size() : rtLastRings.size()));
  }

  float aspect = (h > 0) ? (float)w / (float)h : 1.0f;
  float fovy   = zoom * M_PI / 180.0f;
  float f      = 1.0f / std::tan(fovy * 0.5f);
  float zNear  = 0.1f, zFar = 100.0f;
  float proj[16] = {};
  proj[0]  = f / aspect;
  proj[5]  = f;
  proj[10] = (zFar + zNear) / (zNear - zFar);
  proj[11] = -1.0f;
  proj[14] = (2.0f * zFar * zNear) / (zNear - zFar);
  glUniformMatrix4fv(locProj, 1, GL_FALSE, proj);

  // Camera-relative space: RT object positions already have the camera
  // subtracted in double, so the shader camera sits at the origin.
  float cam[3] = { 0.0f, 0.0f, 0.0f };
  glUniform3fv(locCamera, 1, cam);
  if (locViewRot >= 0)
    glUniformMatrix3fv(locViewRot, 1, GL_TRUE, camMatrix);
  glUniform2f(locResolution, (float)w, (float)h);
  if (locMaxBounces >= 0)
    glUniform1i(locMaxBounces, rtMaxBounces);

  if (effectiveMethod >= 1 && locMaxSteps >= 0)
    glUniform1i(locMaxSteps, rtMaxSteps);
  if (effectiveMethod >= 1 && locBHPos >= 0)
    glUniform3fv(locBHPos, 1, bhPos);
  if (effectiveMethod >= 1 && locBHRS >= 0)
    glUniform1f(locBHRS, bhSchwarzschildRadius);

  if (dopplerMode) {
    GLint locVS = glGetUniformLocation(activeProgram, "uDopplerVelScale");
    GLint locBS = glGetUniformLocation(activeProgram, "uDopplerBrightnessStr");
    GLint locCS = glGetUniformLocation(activeProgram, "uDopplerColorStr");
    if (locVS >= 0) glUniform1f(locVS, dopplerVelScale);
    if (locBS >= 0) glUniform1f(locBS, dopplerBrightnessStr);
    if (locCS >= 0) glUniform1f(locCS, dopplerColorStr);
  }
  {
    GLint locND = glGetUniformLocation(activeProgram, "uNebulaDetail");
    if (locND >= 0) glUniform1f(locND, nebulaDetail);
    GLint locUS = glGetUniformLocation(activeProgram, "uUnresolvedStrength");
    if (locUS >= 0) glUniform1f(locUS, unresolvedStrength);
    GLint locUZ = glGetUniformLocation(activeProgram, "uUnresolvedSize");
    if (locUZ >= 0) glUniform1f(locUZ, unresolvedSize);
    GLint locRC = glGetUniformLocation(activeProgram, "uResolvedCut");
    if (locRC >= 0) glUniform1f(locRC, resolvedCut);
    GLint locGS = glGetUniformLocation(activeProgram, "uGasStrength");
    if (locGS >= 0) glUniform1f(locGS, gasStrength);
    GLint locDS = glGetUniformLocation(activeProgram, "uDustStrength");
    if (locDS >= 0) glUniform1f(locDS, dustStrength);
    GLint locDR = glGetUniformLocation(activeProgram, "uDustReddening");
    if (locDR >= 0) glUniform1f(locDR, dustReddening);
    GLint locDDk = glGetUniformLocation(activeProgram, "uDustDarkest");
    if (locDDk >= 0) glUniform1f(locDDk, dustDarkest);
    GLint locDK = glGetUniformLocation(activeProgram, "uDustContrast");
    if (locDK >= 0) glUniform1f(locDK, dustContrast);
    GLint locDV = glGetUniformLocation(activeProgram, "uDustCoverage");
    if (locDV >= 0) glUniform1f(locDV, dustCoverage);
    GLint locDL = glGetUniformLocation(activeProgram, "uDustClumpScale");
    if (locDL >= 0) glUniform1f(locDL, dustClumpScale);
    GLint locDG = glGetUniformLocation(activeProgram, "uDustGlow");
    if (locDG >= 0) glUniform1f(locDG, dustGlow);
    GLint locPG = glGetUniformLocation(activeProgram, "uDustPhaseG");
    if (locPG >= 0) glUniform1f(locPG, dustPhaseG);
    GLint locDF = glGetUniformLocation(activeProgram, "uDustSampleFrac");
    if (locDF >= 0) glUniform1f(locDF, dustSampleFrac);
    GLint locDI = glGetUniformLocation(activeProgram, "uDustInfluence");
    if (locDI >= 0) glUniform1f(locDI, dustInfluence);
    GLint locDC = glGetUniformLocation(activeProgram, "uDustCenter");
    if (locDC >= 0) glUniform3fv(locDC, 1, dustCenter);
  }

  // Skybox spheremap — applies to all 6 programs
  {
    bool  skyOn  = spheremapEnabled && skyboxTexID != 0;
    GLint locSE  = glGetUniformLocation(activeProgram, "uSkyboxEnabled");
    GLint locSX  = glGetUniformLocation(activeProgram, "uSkyboxExposure");
    if (locSE >= 0) glUniform1i(locSE, skyOn ? 1 : 0);
    if (locSX >= 0) glUniform1f(locSX, spheremapExposure);
    GLint locBG  = glGetUniformLocation(activeProgram, "uBackground");
    if (locBG >= 0) { const vec3 bg = backgroundRGB(); glUniform3f(locBG, bg.x, bg.y, bg.z); }
    if (skyOn) {
      glActiveTexture(GL_TEXTURE2);
      glBindTexture(GL_TEXTURE_2D, skyboxTexID);
    }
    if (rtPlanetTexArray) {
      glActiveTexture(GL_TEXTURE3);
      glBindTexture(GL_TEXTURE_2D_ARRAY, rtPlanetTexArray);
    }
    if (rtNormalTexArray) {
      glActiveTexture(GL_TEXTURE4);
      glBindTexture(GL_TEXTURE_2D_ARRAY, rtNormalTexArray);
    }
    if (rtNightTexArray) {
      glActiveTexture(GL_TEXTURE5);
      glBindTexture(GL_TEXTURE_2D_ARRAY, rtNightTexArray);
    }
    glActiveTexture(GL_TEXTURE0);
  }

  // Split dispatch into horizontal strips (same watchdog fix as DispatchRaytracer)
  GLuint gx_rec         = (w + 15) / 16;
  GLint  locTileOffY_rec = glGetUniformLocation(activeProgram, "uTileOffsetY");
  constexpr int REC_STRIP_H = 4;

  for (int y0 = 0; y0 < h; y0 += REC_STRIP_H) {
    if (locTileOffY_rec >= 0) glUniform1i(locTileOffY_rec, y0);
    int    rows     = std::min(REC_STRIP_H, h - y0);
    GLuint gy_strip = (rows + 3) / 4;
    glDispatchCompute(gx_rec, gy_strip, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    glFinish(); // block CPU until GPU is truly idle — resets the watchdog timer between strips
  }

  glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);

  // Ensure compute shader is done before CPU readback
  glFinish();

  // HDR recording output → bloom + ACES tonemap into an 8-bit target, then read.
  std::vector<uint8_t> pixels((size_t)w * h * 4);
  EnsureRecLdr(w, h);
  glBindFramebuffer(GL_FRAMEBUFFER, recLdrFBO);
  glViewport(0, 0, w, h);
  aePostRole = AePostSnap;   // see AePostRole
  RunPostProcess(recOutputTex, w, h);
  aePostRole = AePostLive;
  glFinish();
  glBindTexture(GL_TEXTURE_2D, recLdrTex);
  glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
  glBindFramebuffer(GL_FRAMEBUFFER, 0);

  // Flip vertically (OpenGL is bottom-up, ffmpeg expects top-down)
  int rowBytes = w * 4;
  std::vector<uint8_t> rowTemp((size_t)rowBytes);
  for (int y = 0; y < h / 2; y++) {
    uint8_t* top = pixels.data() + y * rowBytes;
    uint8_t* bot = pixels.data() + (h - 1 - y) * rowBytes;
    std::memcpy(rowTemp.data(), top, rowBytes);
    std::memcpy(top, bot, rowBytes);
    std::memcpy(bot, rowTemp.data(), rowBytes);
  }

  // Pipe through ffmpeg — format determined by file extension
  char cmd[512];
  std::snprintf(cmd, sizeof(cmd),
    "ffmpeg -y -f rawvideo -pix_fmt rgba -s %dx%d -i - "
    "-frames:v 1 -update 1 \"%s\" 2>/dev/null",
    w, h, imagePathBuf);
  FILE* pipe = popen(cmd, "w");
  if (!pipe) {
    std::cerr << "[IMG] Failed to open ffmpeg pipe\n";
    return;
  }
  fwrite(pixels.data(), 1, pixels.size(), pipe);
  pclose(pipe);
  std::cout << "[IMG] Saved: " << imagePathBuf << " (" << w << "x" << h << ")\n";

  // First screenshot of a project becomes its thumbnail image.
  // Persist it into the project file right away so the project browser
  // picks it up without requiring a full scene save.
  if (projectImageBuf[0] == '\0') {
    std::strncpy(projectImageBuf, imagePathBuf, sizeof(projectImageBuf) - 1);
    projectImageBuf[sizeof(projectImageBuf) - 1] = '\0';
    if (projectFileBuf[0] != '\0') {
      try {
        std::ifstream fi(projectFileBuf);
        if (fi.is_open()) {
          nlohmann::json root;
          fi >> root;
          fi.close();
          root["imagePath"] = std::string(projectImageBuf);
          std::ofstream fo(projectFileBuf);
          fo << root.dump(2);
          projectsScanned = false;
          std::cout << "[IMG] Set as project image in " << projectFileBuf << "\n";
        }
      } catch (...) {
        std::cerr << "[IMG] Could not update project image in " << projectFileBuf << "\n";
      }
    }
  }

  // Trigger "Saved" dialog
  showImgSavedDialog = true;
  std::snprintf(imgSavedPath, sizeof(imgSavedPath), "%s (%dx%d)", imagePathBuf, w, h);
}

// ─────────────────────────────────────────────────────────────────────────────
// Recording output texture (separate from display rtOutputTex)
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::EnsureRecOutputTex(int w, int h) {
  if (w == recTexWidth && h == recTexHeight && recOutputTex != 0) return;

  DestroyRecOutputTex();

  recTexWidth = w;
  recTexHeight = h;

  glGenTextures(1, &recOutputTex);
  glBindTexture(GL_TEXTURE_2D, recOutputTex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr); // HDR
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glBindTexture(GL_TEXTURE_2D, 0);
}

void Renderer::DestroyRecOutputTex() {
  if (recOutputTex) { glDeleteTextures(1, &recOutputTex); recOutputTex = 0; }
  recTexWidth = recTexHeight = 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// DispatchAndCaptureRecordingFrame — dispatch compute at recording resolution,
// capture to ffmpeg, then restore display texture binding
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::DispatchAndCaptureRecordingFrame() {
  if (!recording || !rtComputeProgram) return;

  int rw = recordWidth;
  int rh = recordHeight;
  EnsureRecOutputTex(rw, rh);

  // Select shader based on current rendering method (same logic as DispatchRaytracer)
  bool needsBH_rec = (raytracerMethod == 1 || raytracerMethod == 2);
  float bhPos[3] = {0.0f, 0.0f, -3.0f};
  bool  hasBH = false;
  int   effectiveMethod = raytracerMethod;
  if (needsBH_rec) {
    for (const auto& obj : rayTracedObjects) {
      int otype = (int)(obj.objectType + 0.5f);
      if (otype == 3) {
        bhPos[0] = obj.coordinates.x;
        bhPos[1] = obj.coordinates.y;
        bhPos[2] = obj.coordinates.z;
        hasBH = true;
        break;
      }
    }
    if (!hasBH) effectiveMethod = 0;
  }

  GLuint activeProgram;
  GLint locObjectCount, locProj, locCamera, locViewRot, locResolution, locMaxBounces;
  GLint locMaxSteps = -1, locBHPos = -1, locBHRS = -1;

  if (dopplerMode) {
    if (effectiveMethod == 2) {
      activeProgram = acyclicDopplerComputeProgram;
      locObjectCount = adLocObjectCount; locProj = adLocProj; locCamera = adLocCamera;
      locViewRot = adLocViewRot; locResolution = adLocResolution; locMaxBounces = adLocMaxBounces;
      locMaxSteps = adLocMaxSteps; locBHPos = adLocBHPos; locBHRS = adLocBHRS;
    } else if (effectiveMethod == 1) {
      activeProgram = geodesicDopplerComputeProgram;
      locObjectCount = gdLocObjectCount; locProj = gdLocProj; locCamera = gdLocCamera;
      locViewRot = gdLocViewRot; locResolution = gdLocResolution; locMaxBounces = gdLocMaxBounces;
      locMaxSteps = gdLocMaxSteps; locBHPos = gdLocBHPos; locBHRS = gdLocBHRS;
    } else {
      activeProgram = rtDopplerComputeProgram;
      locObjectCount = rtdLocObjectCount; locProj = rtdLocProj; locCamera = rtdLocCamera;
      locViewRot = rtdLocViewRot; locResolution = rtdLocResolution; locMaxBounces = rtdLocMaxBounces;
    }
  } else {
    if (effectiveMethod == 2) {
      activeProgram    = acyclicComputeProgram;
      locObjectCount   = acyLocObjectCount; locProj = acyLocProj; locCamera = acyLocCamera;
      locViewRot = acyLocViewRot; locResolution = acyLocResolution; locMaxBounces = acyLocMaxBounces;
      locMaxSteps = acyLocMaxSteps; locBHPos = acyLocBHPos; locBHRS = acyLocBHRS;
    } else if (effectiveMethod == 1) {
      activeProgram    = geodesicComputeProgram;
      locObjectCount   = geoLocObjectCount; locProj = geoLocProj; locCamera = geoLocCamera;
      locViewRot = geoLocViewRot; locResolution = geoLocResolution; locMaxBounces = geoLocMaxBounces;
      locMaxSteps = geoLocMaxSteps; locBHPos = geoLocBHPos; locBHRS = geoLocBHRS;
    } else {
      activeProgram  = rtComputeProgram;
      locObjectCount = rtLocObjectCount; locProj = rtLocProj; locCamera = rtLocCamera;
      locViewRot = rtLocViewRot; locResolution = rtLocResolution; locMaxBounces = rtLocMaxBounces;
    }
  }
  if (!activeProgram) return;

  // Bind the RECORDING texture as the compute output (not the display texture)
  glBindImageTexture(0, recOutputTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);

  // Upload the SSBO from the current object lists so recording honours an
  // overridden camera (objects are camera-relative — re-accumulated per frame).
  if (dopplerMode) {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtDopplerSSBO);
    glBufferData(GL_SHADER_STORAGE_BUFFER,
                 rtDopplerObjects.size() * sizeof(RayTracerObjectDoppler),
                 rtDopplerObjects.data(),
                 GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, rtDopplerSSBO);
  } else {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtSSBO);
    glBufferData(GL_SHADER_STORAGE_BUFFER,
                 rayTracedObjects.size() * sizeof(RayTracerObject),
                 rayTracedObjects.data(),
                 GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, rtSSBO);
  }

  // Fresh mesh buffers — re-accumulated this tick for the record camera so free
  // meshes match the freshly-drawn objects (not the stale main-view snapshot).
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtTriSSBO);
  glBufferData(GL_SHADER_STORAGE_BUFFER,
               std::max<size_t>(rtTriangles.size(), 1) * sizeof(RtTri),
               rtTriangles.empty() ? nullptr : rtTriangles.data(), GL_DYNAMIC_DRAW);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, rtTriSSBO);

  glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtNodeSSBO);
  glBufferData(GL_SHADER_STORAGE_BUFFER,
               std::max<size_t>(rtNodes.size(), 1) * sizeof(BVHNode),
               rtNodes.empty() ? nullptr : rtNodes.data(), GL_DYNAMIC_DRAW);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, rtNodeSSBO);

  // Rings (binding 6). Doppler and plain keep separate lists because a ring's
  // owner index addresses whichever object list its shader was handed.
  {
    const std::vector<RtRing>& rl = dopplerMode ? rtDopplerRings : rtRings;
    if (!rtRingSSBO) glGenBuffers(1, &rtRingSSBO);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, rtRingSSBO);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(rl.size() * sizeof(RtRing)),
                 rl.empty() ? nullptr : rl.data(), GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, rtRingSSBO);
  }
  glUseProgram(activeProgram);

  int recObjCount = dopplerMode ? (int)rtDopplerObjects.size() : (int)rayTracedObjects.size();
  glUniform1i(locObjectCount, recObjCount);
  {
    GLint locRingCount = glGetUniformLocation(activeProgram, "uRingCount");
    if (locRingCount >= 0)
      glUniform1i(locRingCount,
                  (int)(dopplerMode ? rtDopplerRings.size() : rtRings.size()));
  }
  if (locMaxBounces >= 0)
    glUniform1i(locMaxBounces, rtMaxBounces);

  float aspect = (rh > 0) ? (float)rw / (float)rh : 1.0f;
  float fovy   = zoom * M_PI / 180.0f;
  float f      = 1.0f / std::tan(fovy * 0.5f);
  float zNear  = 0.1f, zFar = 100.0f;
  float proj[16] = {};
  proj[0]  = f / aspect;
  proj[5]  = f;
  proj[10] = (zFar + zNear) / (zNear - zFar);
  proj[11] = -1.0f;
  proj[14] = (2.0f * zFar * zNear) / (zNear - zFar);
  glUniformMatrix4fv(locProj, 1, GL_FALSE, proj);

  // Camera-relative space: RT object positions already have the camera
  // subtracted in double, so the shader camera sits at the origin.
  float cam[3] = { 0.0f, 0.0f, 0.0f };
  glUniform3fv(locCamera, 1, cam);
  if (locViewRot >= 0)
    glUniformMatrix3fv(locViewRot, 1, GL_TRUE, camMatrix);
  glUniform2f(locResolution, (float)rw, (float)rh);

  if (effectiveMethod >= 1 && locMaxSteps >= 0)
    glUniform1i(locMaxSteps, rtMaxSteps);
  if (effectiveMethod >= 1 && locBHPos >= 0)
    glUniform3fv(locBHPos, 1, bhPos);
  if (effectiveMethod >= 1 && locBHRS >= 0)
    glUniform1f(locBHRS, bhSchwarzschildRadius);

  if (dopplerMode) {
    GLint locVS = glGetUniformLocation(activeProgram, "uDopplerVelScale");
    GLint locBS = glGetUniformLocation(activeProgram, "uDopplerBrightnessStr");
    GLint locCS = glGetUniformLocation(activeProgram, "uDopplerColorStr");
    if (locVS >= 0) glUniform1f(locVS, dopplerVelScale);
    if (locBS >= 0) glUniform1f(locBS, dopplerBrightnessStr);
    if (locCS >= 0) glUniform1f(locCS, dopplerColorStr);
  }
  {
    GLint locND = glGetUniformLocation(activeProgram, "uNebulaDetail");
    if (locND >= 0) glUniform1f(locND, nebulaDetail);
    GLint locUS = glGetUniformLocation(activeProgram, "uUnresolvedStrength");
    if (locUS >= 0) glUniform1f(locUS, unresolvedStrength);
    GLint locUZ = glGetUniformLocation(activeProgram, "uUnresolvedSize");
    if (locUZ >= 0) glUniform1f(locUZ, unresolvedSize);
    GLint locRC = glGetUniformLocation(activeProgram, "uResolvedCut");
    if (locRC >= 0) glUniform1f(locRC, resolvedCut);
    GLint locGS = glGetUniformLocation(activeProgram, "uGasStrength");
    if (locGS >= 0) glUniform1f(locGS, gasStrength);
    GLint locDS = glGetUniformLocation(activeProgram, "uDustStrength");
    if (locDS >= 0) glUniform1f(locDS, dustStrength);
    GLint locDR = glGetUniformLocation(activeProgram, "uDustReddening");
    if (locDR >= 0) glUniform1f(locDR, dustReddening);
    GLint locDDk = glGetUniformLocation(activeProgram, "uDustDarkest");
    if (locDDk >= 0) glUniform1f(locDDk, dustDarkest);
    GLint locDK = glGetUniformLocation(activeProgram, "uDustContrast");
    if (locDK >= 0) glUniform1f(locDK, dustContrast);
    GLint locDV = glGetUniformLocation(activeProgram, "uDustCoverage");
    if (locDV >= 0) glUniform1f(locDV, dustCoverage);
    GLint locDL = glGetUniformLocation(activeProgram, "uDustClumpScale");
    if (locDL >= 0) glUniform1f(locDL, dustClumpScale);
    GLint locDG = glGetUniformLocation(activeProgram, "uDustGlow");
    if (locDG >= 0) glUniform1f(locDG, dustGlow);
    GLint locPG = glGetUniformLocation(activeProgram, "uDustPhaseG");
    if (locPG >= 0) glUniform1f(locPG, dustPhaseG);
    GLint locDF = glGetUniformLocation(activeProgram, "uDustSampleFrac");
    if (locDF >= 0) glUniform1f(locDF, dustSampleFrac);
    GLint locDI = glGetUniformLocation(activeProgram, "uDustInfluence");
    if (locDI >= 0) glUniform1f(locDI, dustInfluence);
    GLint locDC = glGetUniformLocation(activeProgram, "uDustCenter");
    if (locDC >= 0) glUniform3fv(locDC, 1, dustCenter);
  }

  // Skybox spheremap — applies to all 6 programs
  {
    bool  skyOn  = spheremapEnabled && skyboxTexID != 0;
    GLint locSE  = glGetUniformLocation(activeProgram, "uSkyboxEnabled");
    GLint locSX  = glGetUniformLocation(activeProgram, "uSkyboxExposure");
    if (locSE >= 0) glUniform1i(locSE, skyOn ? 1 : 0);
    if (locSX >= 0) glUniform1f(locSX, spheremapExposure);
    GLint locBG  = glGetUniformLocation(activeProgram, "uBackground");
    if (locBG >= 0) { const vec3 bg = backgroundRGB(); glUniform3f(locBG, bg.x, bg.y, bg.z); }
    if (skyOn) {
      glActiveTexture(GL_TEXTURE2);
      glBindTexture(GL_TEXTURE_2D, skyboxTexID);
    }
    if (rtPlanetTexArray) {
      glActiveTexture(GL_TEXTURE3);
      glBindTexture(GL_TEXTURE_2D_ARRAY, rtPlanetTexArray);
    }
    if (rtNormalTexArray) {
      glActiveTexture(GL_TEXTURE4);
      glBindTexture(GL_TEXTURE_2D_ARRAY, rtNormalTexArray);
    }
    if (rtNightTexArray) {
      glActiveTexture(GL_TEXTURE5);
      glBindTexture(GL_TEXTURE_2D_ARRAY, rtNightTexArray);
    }
    glActiveTexture(GL_TEXTURE0);
  }

  GLuint gx_rec2          = (rw + 15) / 16;
  GLint  locTileOffY_rec2 = glGetUniformLocation(activeProgram, "uTileOffsetY");
  constexpr int REC2_STRIP_H = 4;

  // Start a new frame assembly if not already in progress
  if (recFrameStripY < 0) {
    recFrameStripY = 0;
    recFrameActive = true;
    bench.recLastFrameMs = 0.0;
  }

  // Dispatch ONE strip this app tick
  if (locTileOffY_rec2 >= 0) glUniform1i(locTileOffY_rec2, recFrameStripY);
  int    rows     = std::min(REC2_STRIP_H, rh - recFrameStripY);
  GLuint gy_strip = (rows + 3) / 4;
  auto t0 = std::chrono::steady_clock::now();
  glDispatchCompute(gx_rec2, gy_strip, 1);
  glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  glFinish();
  bench.recLastFrameMs += std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - t0).count();

  recFrameStripY += REC2_STRIP_H;

  // Frame complete — all strips rendered
  if (recFrameStripY >= rh) {
    bench.recDispatchTotal += bench.recLastFrameMs;
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    CaptureFrame(rw, rh);
    recFrameStripY = -1;
    recFrameActive = false;
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// Camera keyframe helpers
// ─────────────────────────────────────────────────────────────────────────────
void Renderer::InsertCameraKeyframe(unsigned int frame, const std::vector<PhysicsObject>& physicsObjects, const std::vector<std::unique_ptr<CloudObject>>& clouds) {
  CameraKeyframe kf;
  kf.frame   = frame;
  kf.pos[0]  = cameraTranslate[0] - gCamAnchor[0];
  kf.pos[1]  = cameraTranslate[1] - gCamAnchor[1];
  kf.pos[2]  = cameraTranslate[2] - gCamAnchor[2];
  kf.rotation = rotation;
  kf.pitch    = pitch;
  kf.roll     = roll;
  kf.zoom     = zoom;
  for (int i = 0; i < 9; ++i) kf.m[i] = camMatrix[i];   // exact aim, no Euler round-trip
  kf.mValid = true;
  TieKeyframe(kf, physicsObjects, clouds, dvec3{gCamAnchor[0], gCamAnchor[1], gCamAnchor[2]},
              dvec3{-cameraTranslate[0], -cameraTranslate[1], -cameraTranslate[2]}, camMatrix);
  for (auto& k : cameraKeyframes)
    if (k.frame == frame) { kf.smooth = k.smooth; k = kf; return; }   // re-capture keeps the tuned smoothness
  // Otherwise insert, keeping the vector sorted by frame
  auto it = cameraKeyframes.begin();
  while (it != cameraKeyframes.end() && it->frame < frame) ++it;
  cameraKeyframes.insert(it, kf);
}

void Renderer::RemoveCameraKeyframe(unsigned int frame) {
  if (cameraKeyframes.empty()) return;
  // Find the keyframe nearest to the given frame
  int bestIdx = 0;
  unsigned int bestDist = (frame > cameraKeyframes[0].frame)
    ? (frame - cameraKeyframes[0].frame)
    : (cameraKeyframes[0].frame - frame);
  for (int i = 1; i < (int)cameraKeyframes.size(); ++i) {
    unsigned int d = (frame > cameraKeyframes[i].frame)
      ? (frame - cameraKeyframes[i].frame)
      : (cameraKeyframes[i].frame - frame);
    if (d < bestDist) { bestDist = d; bestIdx = i; }
  }
  cameraKeyframes.erase(cameraKeyframes.begin() + bestIdx);
}

// ── Per-spawned-camera keyframes ─────────────────────────────────────────────
// A camera keyframe stores the camera's OWN transform (position, Euler degrees,
// FOV) at a frame; playback interpolates these to animate the camera.
void Renderer::InsertSceneCameraKeyframe(int camIdx, unsigned int frame, const std::vector<PhysicsObject>& physicsObjects, const std::vector<std::unique_ptr<CloudObject>>& clouds) {
  if (camIdx < 0 || camIdx >= (int)sceneCameras.size()) return;
  SceneCamera& cam = sceneCameras[camIdx];
  CameraKeyframe kf;
  kf.frame    = frame;
  kf.pos[0]   = cam.position.x; kf.pos[1] = cam.position.y; kf.pos[2] = cam.position.z;
  kf.pitch    = cam.rotationDeg.x;   // stored in DEGREES for camera objects
  kf.rotation = cam.rotationDeg.y;
  kf.roll     = cam.rotationDeg.z;
  kf.zoom     = cam.fov;
  float viewM[9];
  CameraViewMatrix(cam.rotationDeg, viewM);
  TieKeyframe(kf, physicsObjects, clouds, cam.position, dvec3{0.0, 0.0, 0.0}, viewM);
  for (auto& k : cam.keyframes)
    if (k.frame == frame) { kf.smooth = k.smooth; k = kf; return; }   // re-capture keeps the tuned smoothness
  auto it = cam.keyframes.begin();
  while (it != cam.keyframes.end() && it->frame < frame) ++it;
  cam.keyframes.insert(it, kf);
}

void Renderer::RemoveSceneCameraKeyframe(int camIdx, unsigned int frame) {
  if (camIdx < 0 || camIdx >= (int)sceneCameras.size()) return;
  auto& kfs = sceneCameras[camIdx].keyframes;
  if (kfs.empty()) return;
  int best = 0;
  unsigned int bestD = (frame > kfs[0].frame) ? frame - kfs[0].frame : kfs[0].frame - frame;
  for (int i = 1; i < (int)kfs.size(); ++i) {
    unsigned int d = (frame > kfs[i].frame) ? frame - kfs[i].frame : kfs[i].frame - frame;
    if (d < bestD) { bestD = d; best = i; }
  }
  kfs.erase(kfs.begin() + best);
}

void Renderer::UpdateSceneCameraKeyframes(unsigned int frame, const std::vector<PhysicsObject>& physicsObjects,
                                          const std::vector<std::unique_ptr<CloudObject>>& clouds) {
  for (auto& cam : sceneCameras) {
    if (cam.keyframes.empty()) continue;
    KeyOrigin org;
    KeyframePose p;
    if (!EvalKeyframes(ResolveKeyframes(cam.keyframes, physicsObjects, clouds, (double)frame, 1.0, org), frame, p)) continue;
    cam.position    = org.at + (org.off + dvec3(p.pos[0], p.pos[1], p.pos[2]));
    cam.rotationDeg = { p.pitch, p.rotation, p.roll };
    cam.fov         = p.zoom;
  }
}

// ── Keys that belong to something that moves ─────────────────────────────────
void Renderer::TieKeyframe(CameraKeyframe& kf, const std::vector<PhysicsObject>& physicsObjects,
                           const std::vector<std::unique_ptr<CloudObject>>& clouds,
                           const dvec3& camOrigin, const dvec3& camLocal, const float viewM[9]) const {
  // the camera from a place: the big parts first
  auto from = [&](const dvec3& at, const dvec3& off) { return ((camOrigin - at) + camLocal) - off; };
  kf.tie = 0;
  int body = exploreLockObj;
  if (body >= (int)physicsObjects.size() || (body >= 0 && physicsObjects[(size_t)body].inertSlot())) body = -1;
  const int ci = FrameCloud();
  if (body < 0 && ci >= 0 && ci < (int)clouds.size() && clouds[(size_t)ci]) {
    const CloudObject& c = *clouds[(size_t)ci];
    kf.tie = 2; kf.tieName = c.name; kf.tieId = c.editId; kf.tieNth = 0;
    for (int i = 0; i < ci; ++i) if (clouds[(size_t)i] && clouds[(size_t)i]->name == c.name) ++kf.tieNth;
    const dvec3 d = from(c.position, dvec3{0.0, 0.0, 0.0});
    kf.rel[0] = d.x; kf.rel[1] = d.y; kf.rel[2] = d.z;
    return;
  }
  if (body < 0) {
    // No reference frame: the moving body that is largest in the sky here, if
    // the camera is within twenty of its radii.
    double best = 1.0 / 20.0;
    for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      const PhysicsObject& o = physicsObjects[(size_t)i];
      if (o.inertSlot() || o.shaderType == ObjectType::Nebula) continue;
      if (!o.simulatePhysics && o.keyframes.empty() && !o.isUniverseSlot()) continue;
      const dvec3 d = from(o.data.position, o.localOffset);
      const double s = (double)o.renderRadius() * activeSizeExag() / std::max(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z), 1e-300);
      if (s > best) { best = s; body = i; }
    }
    if (body < 0) return;
  }
  const PhysicsObject& o = physicsObjects[(size_t)body];
  kf.tie = 1; kf.tieName = o.name; kf.tieId = o.editId; kf.tieNth = 0;
  for (int i = 0; i < body; ++i) if (!physicsObjects[(size_t)i].inertSlot() && physicsObjects[(size_t)i].name == o.name) ++kf.tieNth;
  dvec3 d = from(o.data.position, o.localOffset);
  kf.grounded = GroundShare(o, d) >= 0.5;
  if (kf.grounded) {
    double B[9];
    EulerDegToMat3d(o.renderedObject.rotationDeg, B);
    d = dvec3{ B[0] * d.x + B[3] * d.y + B[6] * d.z, B[1] * d.x + B[4] * d.y + B[7] * d.z, B[2] * d.x + B[5] * d.y + B[8] * d.z };
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j)      // each row of a view is an axis in the scene
      kf.relM[i * 3 + j] = (float)(viewM[i * 3] * B[j] + viewM[i * 3 + 1] * B[3 + j] + viewM[i * 3 + 2] * B[6 + j]);
  }
  kf.rel[0] = d.x; kf.rel[1] = d.y; kf.rel[2] = d.z;
}

int Renderer::KeyTieIndex(const CameraKeyframe& kf, const std::vector<PhysicsObject>& physicsObjects,
                          const std::vector<std::unique_ptr<CloudObject>>& clouds) const {
  int first = -1, nth = kf.tieNth;
  if (kf.tie == 1) {
    for (int i = 0; i < (int)physicsObjects.size(); ++i) {
      const PhysicsObject& o = physicsObjects[(size_t)i];
      if (o.inertSlot()) continue;
      if (kf.tieId) { if (o.editId == kf.tieId) return i; continue; }
      if (o.name != kf.tieName) continue;
      if (first < 0) first = i;
      if (nth-- == 0) return i;
    }
  } else if (kf.tie == 2) {
    for (int i = 0; i < (int)clouds.size(); ++i) {
      if (!clouds[(size_t)i]) continue;
      if (kf.tieId) { if (clouds[(size_t)i]->editId == kf.tieId) return i; continue; }
      if (clouds[(size_t)i]->name != kf.tieName) continue;
      if (first < 0) first = i;
      if (nth-- == 0) return i;
    }
  }
  return first;
}

// The thing `sel` is about to be called `name`: its keys go on finding it.
void Renderer::RenameKeyTies(const std::vector<PhysicsObject>& physicsObjects, const std::vector<std::unique_ptr<CloudObject>>& clouds,
                             int sel, const std::string& name) {
  const int tie = sel >= 0 ? 1 : 2, idx = sel >= 0 ? sel : -(sel + 2);
  int nth = 0;
  if (tie == 1) { for (int i = 0; i < idx; ++i) if (!physicsObjects[(size_t)i].inertSlot() && physicsObjects[(size_t)i].name == name) ++nth; }
  else            for (int i = 0; i < idx; ++i) if (clouds[(size_t)i] && clouds[(size_t)i]->name == name) ++nth;
  auto lane = [&](std::vector<CameraKeyframe>& kfs) {
    for (auto& k : kfs)
      if (k.tie == tie && KeyTieIndex(k, physicsObjects, clouds) == idx) { k.tieName = name; k.tieNth = nth; }
  };
  lane(cameraKeyframes);
  for (auto& c : sceneCameras) lane(c.keyframes);
}

std::vector<CameraKeyframe> Renderer::ResolveKeyframes(const std::vector<CameraKeyframe>& kfs, const std::vector<PhysicsObject>& physicsObjects,
                                                       const std::vector<std::unique_ptr<CloudObject>>& clouds, double frame, double sign, KeyOrigin& org) const {
  org = KeyOrigin{};
  std::vector<CameraKeyframe> out = kfs;
  std::vector<int> idx(kfs.size(), -1);
  bool any = false;
  for (size_t i = 0; i < kfs.size(); ++i)
    if (kfs[i].tie) { idx[i] = KeyTieIndex(kfs[i], physicsObjects, clouds); any = any || idx[i] >= 0; }
  if (!any) { for (auto& k : out) k.tie = 0; return out; }
  auto place = [&](size_t i) {
    KeyOrigin o;
    if (kfs[i].tie == 2) o.at = clouds[(size_t)idx[i]]->position;
    else { o.at = physicsObjects[(size_t)idx[i]].data.position; o.off = physicsObjects[(size_t)idx[i]].localOffset; }
    return o;
  };
  // Everything is measured from the thing the path is beside at this frame, so
  // a short way off it is not rounded away far from the middle of the scene.
  double bestD = 1e300;
  for (size_t i = 0; i < kfs.size(); ++i) {
    const double d = std::fabs((double)kfs[i].frame - frame);
    if (idx[i] >= 0 && d < bestD) { bestD = d; org = place(i); }
  }
  bool turned = false;
  for (size_t i = 0; i < out.size(); ++i) {
    CameraKeyframe& k = out[i];
    dvec3 p;
    if (idx[i] < 0) {
      k.tie = 0;
      p = (dvec3{ k.pos[0] * sign, k.pos[1] * sign, k.pos[2] * sign } - org.at) - org.off;
    } else {
      dvec3 d{ k.rel[0], k.rel[1], k.rel[2] };
      if (k.tie == 1 && k.grounded) {
        double B[9];
        EulerDegToMat3d(physicsObjects[(size_t)idx[i]].renderedObject.rotationDeg, B);
        d = dvec3{ B[0] * d.x + B[1] * d.y + B[2] * d.z, B[3] * d.x + B[4] * d.y + B[5] * d.z, B[6] * d.x + B[7] * d.y + B[8] * d.z };
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c)
          k.m[r * 3 + c] = (float)(k.relM[r * 3] * B[c * 3] + k.relM[r * 3 + 1] * B[c * 3 + 1] + k.relM[r * 3 + 2] * B[c * 3 + 2]);
        if (sign > 0.0) {                              // a scene camera is played by its angles
          const double r2d = 57.29577951308232;
          k.pitch    = (float)(std::asin(std::clamp(-(double)k.m[5], -1.0, 1.0)) * r2d);
          k.rotation = (float)(std::atan2((double)k.m[2], (double)k.m[8]) * r2d);
          k.roll     = (float)(std::atan2((double)k.m[3], (double)k.m[4]) * r2d);
          turned = true;
        }
      }
      const KeyOrigin o = place(i);
      p = d + ((o.at - org.at) + (o.off - org.off));
    }
    k.pos[0] = p.x * sign; k.pos[1] = p.y * sign; k.pos[2] = p.z * sign;
  }
  if (turned)                                          // the short way round from one key to the next
    for (size_t i = 1; i < out.size(); ++i) {
      auto near = [](float& a, float b) { a -= 360.0f * std::round((a - b) / 360.0f); };
      near(out[i].pitch, out[i - 1].pitch); near(out[i].rotation, out[i - 1].rotation); near(out[i].roll, out[i - 1].roll);
    }
  return out;
}

void Renderer::PoseKeyedCamera(std::vector<PhysicsObject>& physicsObjects, std::vector<std::unique_ptr<CloudObject>>& clouds,
                               double frame, bool stepped) {
  if (!stepped) {
    // The camera goes along with what its keys belong to, past the last one too.
    bool ties = false;
    const CameraKeyframe* nearest = nullptr;
    for (const auto& k : cameraKeyframes) {
      ties = ties || k.tie != 0;
      if (!nearest || std::fabs((double)k.frame - frame) < std::fabs((double)nearest->frame - frame)) nearest = &k;
    }
    if (ties) {
      const int i = nearest->tie ? KeyTieIndex(*nearest, physicsObjects, clouds) : -1;
      const int sel = nearest->tie == 2 ? -(i + 2) : i;
      if (i < 0) { if (!nearest->tie) ClearReferenceFrame(); }
      else if (!IsFrame(sel)) SetReferenceFrame(physicsObjects, clouds, sel, true);
    }
  }
  KeyOrigin org;
  KeyframePose p;
  if (!EvalKeyframesAt(ResolveKeyframes(cameraKeyframes, physicsObjects, clouds, frame, -1.0, org), frame, p)) return;
  cameraTranslate[0] = (gCamAnchor[0] - org.at.x) - org.off.x + p.pos[0];
  cameraTranslate[1] = (gCamAnchor[1] - org.at.y) - org.off.y + p.pos[1];
  cameraTranslate[2] = (gCamAnchor[2] - org.at.z) - org.off.z + p.pos[2];
  rotation = p.rotation;
  pitch    = p.pitch;
  roll     = p.roll;
  zoom     = p.zoom;
  if (p.mdValid)     SetCameraMatrixD(p.md);  // exact aim in DOUBLE → deep-zoom smooth
  else if (p.mValid) SetCameraMatrix(p.m);    // float aim (older path)
  else               syncMatrixFromEuler();   // old keyframes without a matrix
  frameCamKeyed = true;
  invalidateZoomAnchor();   // playback moved the camera → next scroll re-anchors
}

// ── The keyframe evaluator ───────────────────────────────────────────────────
// Cubic Hermite between the two bracketing keys. Each end's tangent blends, by
// that key's own `smooth`, between
//   the segment's CHORD  (P1 - P0)             — smooth 0
//   the Catmull-Rom estimate through its neighbours — smooth 1
// A Hermite segment whose two tangents both equal the chord IS the straight
// line at constant speed, so a project whose keys all load at 0 plays back
// bit-for-bit as the old lerp did. (A zero tangent would NOT do that: it gives
// an ease-in/ease-out S-curve — same endpoints, different timing — which was
// the first version of this and is why the standalone check exists.) At 1 the
// path curves through the key with continuous velocity, so the camera flies
// through instead of stopping to turn.
// Neighbour tangents are scaled by the segment length (non-uniform
// parameterisation), so a short segment next to a long one does not overshoot.
// Every channel — position, the three angles, zoom — rides the same
// interpolant; the angles are already unwrapped for continuity, so no
// shortest-path fixups are needed.
namespace {

constexpr int kKfN = 8;
struct KfChannels { double v[kKfN]; };   // pos xyz, rotation, pitch, roll, zoom, distance from the origin (see EvalKeyframesAt)

KfChannels kfChannels(const CameraKeyframe& k) {
  // Zoom (FOV) is carried in LOG space so it interpolates GEOMETRICALLY between
  // keys — a captured zoom replays at a constant magnification rate (like manual
  // zooming) instead of hugging the wide FOV then rushing through the deep end
  // (which read as a teleport). Unpacked with exp() in writePose.
  return { { k.pos[0], k.pos[1], k.pos[2], k.rotation, k.pitch, k.roll,
             std::log((double)std::max(k.zoom, 1e-9f)),
             std::sqrt(k.pos[0]*k.pos[0] + k.pos[1]*k.pos[1] + k.pos[2]*k.pos[2]) } };
}

// Tangent at key i for the segment [i0, i0+1] of duration `segDur`, in units of
// "change per segment" so the Hermite basis can use it directly.
KfChannels kfTangent(const std::vector<CameraKeyframe>& kfs, int i, int i0, double segDur) {
  const KfChannels p0 = kfChannels(kfs[i0]);
  const KfChannels p1 = kfChannels(kfs[i0 + 1]);
  KfChannels chord{};
  for (int c = 0; c < kKfN; c++) chord.v[c] = p1.v[c] - p0.v[c];

  const double sm = std::clamp((double)kfs[i].smooth, 0.0, 1.0);
  if (sm <= 0.0) return chord;

  const int n  = (int)kfs.size();
  const int ip = std::max(i - 1, 0);
  const int in = std::min(i + 1, n - 1);
  const double span = (double)kfs[in].frame - (double)kfs[ip].frame;
  KfChannels cr = chord;
  if (span > 0.0) {
    const KfChannels a = kfChannels(kfs[ip]);
    const KfChannels b = kfChannels(kfs[in]);
    const double s = segDur / span;
    for (int c = 0; c < kKfN; c++) cr.v[c] = (b.v[c] - a.v[c]) * s;
    // coming down to the ground and going on along it: level at the key, not under it
    const double at = kfChannels(kfs[i]).v[7];
    if ((at - a.v[7]) * (b.v[7] - at) <= 0.0) cr.v[7] = 0.0;
  }
  KfChannels t{};
  for (int c = 0; c < kKfN; c++) t.v[c] = chord.v[c] + (cr.v[c] - chord.v[c]) * sm;
  return t;
}

// Orientation matrix (row-major 3x3) ⇄ quaternion, and shortest-path nlerp, so a
// keyframe's EXACT aim matrix can be interpolated without the lossy Euler
// round-trip that made deep-zoom playback miss the target.
void kfMatToQuat(const float m[9], double q[4]) {
  const double tr = (double)m[0] + m[4] + m[8];
  if (tr > 0.0) { double s = std::sqrt(tr + 1.0) * 2.0; q[3] = 0.25*s; q[0] = (m[7]-m[5])/s; q[1] = (m[2]-m[6])/s; q[2] = (m[3]-m[1])/s; }
  else if (m[0] > m[4] && m[0] > m[8]) { double s = std::sqrt(1.0 + m[0]-m[4]-m[8]) * 2.0; q[3] = (m[7]-m[5])/s; q[0] = 0.25*s; q[1] = (m[1]+m[3])/s; q[2] = (m[2]+m[6])/s; }
  else if (m[4] > m[8]) { double s = std::sqrt(1.0 + m[4]-m[0]-m[8]) * 2.0; q[3] = (m[2]-m[6])/s; q[0] = (m[1]+m[3])/s; q[1] = 0.25*s; q[2] = (m[5]+m[7])/s; }
  else { double s = std::sqrt(1.0 + m[8]-m[0]-m[4]) * 2.0; q[3] = (m[3]-m[1])/s; q[0] = (m[2]+m[6])/s; q[1] = (m[5]+m[7])/s; q[2] = 0.25*s; }
}
void kfQuatToMat(const double q[4], float m[9]) {
  double x=q[0], y=q[1], z=q[2], w=q[3];
  const double n = std::sqrt(x*x+y*y+z*z+w*w); if (n > 0) { x/=n; y/=n; z/=n; w/=n; }
  m[0]=(float)(1-2*(y*y+z*z)); m[1]=(float)(2*(x*y-w*z));   m[2]=(float)(2*(x*z+w*y));
  m[3]=(float)(2*(x*y+w*z));   m[4]=(float)(1-2*(x*x+z*z)); m[5]=(float)(2*(y*z-w*x));
  m[6]=(float)(2*(x*z-w*y));   m[7]=(float)(2*(y*z+w*x));   m[8]=(float)(1-2*(x*x+y*y));
}
void kfQuatToMatD(const double q[4], double m[9]) {
  double x=q[0], y=q[1], z=q[2], w=q[3];
  const double n = std::sqrt(x*x+y*y+z*z+w*w); if (n > 0) { x/=n; y/=n; z/=n; w/=n; }
  m[0]=1-2*(y*y+z*z); m[1]=2*(x*y-w*z);   m[2]=2*(x*z+w*y);
  m[3]=2*(x*y+w*z);   m[4]=1-2*(x*x+z*z); m[5]=2*(y*z-w*x);
  m[6]=2*(x*z-w*y);   m[7]=2*(y*z+w*x);   m[8]=1-2*(x*x+y*y);
}
// Same nlerp, DOUBLE output — the endpoints are float keyframe matrices, but the
// interpolation runs and STAYS in double, so its per-frame change is smooth
// (no float quantisation) and the deep-zoom CPU view transform doesn't jitter.
void kfNlerpMatD(const float a[9], const float b[9], double t, double out[9]) {
  double qa[4], qb[4]; kfMatToQuat(a, qa); kfMatToQuat(b, qb);
  double d = qa[0]*qb[0]+qa[1]*qb[1]+qa[2]*qb[2]+qa[3]*qb[3];
  const double s = (d < 0.0) ? -1.0 : 1.0;   // shortest arc
  double q[4]; for (int i = 0; i < 4; ++i) q[i] = qa[i]*(1.0-t) + qb[i]*s*t;
  kfQuatToMatD(q, out);
}
void kfNlerpMat(const float a[9], const float b[9], double t, float out[9]) {
  double qa[4], qb[4]; kfMatToQuat(a, qa); kfMatToQuat(b, qb);
  double d = qa[0]*qb[0]+qa[1]*qb[1]+qa[2]*qb[2]+qa[3]*qb[3];
  const double s = (d < 0.0) ? -1.0 : 1.0;   // shortest arc
  double q[4]; for (int i = 0; i < 4; ++i) q[i] = qa[i]*(1.0-t) + qb[i]*s*t;
  kfQuatToMat(q, out);
}

}  // namespace

bool Renderer::EvalKeyframes(const std::vector<CameraKeyframe>& kfs,
                             unsigned int frame, KeyframePose& out) {
  return EvalKeyframesAt(kfs, (double)frame, out);
}

bool Renderer::EvalKeyframesAt(const std::vector<CameraKeyframe>& kfs,
                               double frame, KeyframePose& out) {
  if (kfs.empty()) return false;
  const int n = (int)kfs.size();

  auto writePose = [&](const KfChannels& c) {
    out.pos[0]   = c.v[0]; out.pos[1] = c.v[1]; out.pos[2] = c.v[2];
    out.rotation = (float)c.v[3];
    out.pitch    = (float)c.v[4];
    out.roll     = (float)c.v[5];
    out.zoom     = (float)std::exp(c.v[6]);   // carried in log space (see kfChannels)
  };

  auto copyMat = [&](const CameraKeyframe& k) {
    out.mValid = k.mValid;
    for (int j = 0; j < 9; ++j) out.m[j] = k.m[j];
    out.mdValid = k.mValid;
    for (int j = 0; j < 9; ++j) out.md[j] = (double)k.m[j];   // held end: float-precise, but constant → no jitter
  };
  if (frame <= (double)kfs[0].frame)     { writePose(kfChannels(kfs[0]));     copyMat(kfs[0]);     return true; }
  if (frame >= (double)kfs[n - 1].frame) { writePose(kfChannels(kfs[n - 1])); copyMat(kfs[n - 1]); return true; }

  int i = 0;
  while (i + 1 < n && (double)kfs[i + 1].frame <= frame) ++i;
  const CameraKeyframe& k0 = kfs[i];
  const CameraKeyframe& k1 = kfs[i + 1];
  if (k1.frame == k0.frame) { writePose(kfChannels(k0)); copyMat(k0); return true; }   // duplicate frames

  const double dur = (double)k1.frame - (double)k0.frame;
  const double t   = (frame - (double)k0.frame) / dur;
  const double t2  = t * t, t3 = t2 * t;
  const double h00 =  2.0*t3 - 3.0*t2 + 1.0;
  const double h10 =        t3 - 2.0*t2 + t;
  const double h01 = -2.0*t3 + 3.0*t2;
  const double h11 =        t3 -     t2;

  const KfChannels p0 = kfChannels(k0), p1 = kfChannels(k1);
  const KfChannels m0 = kfTangent(kfs, i, i, dur), m1 = kfTangent(kfs, i + 1, i, dur);
  KfChannels r{};
  for (int c = 0; c < kKfN; c++)
    r.v[c] = h00*p0.v[c] + h10*m0.v[c] + h01*p1.v[c] + h11*m1.v[c];
  // Between two places at one world, one of them low over its ground, the path
  // goes round it: a straight line from one to the other would go through it.
  // (The keys are measured from that world's middle here: ResolveKeyframes.)
  if (k0.tie == 1 && k1.tie == 1 && (k0.grounded || k1.grounded) && k0.tieName == k1.tieName && k0.tieNth == k1.tieNth) {
    const double l = std::sqrt(r.v[0]*r.v[0] + r.v[1]*r.v[1] + r.v[2]*r.v[2]);
    const double d = std::clamp(r.v[7], std::min(p0.v[7], p1.v[7]), std::max(p0.v[7], p1.v[7]));
    if (l > 0.0) for (int c = 0; c < 3; c++) r.v[c] *= d / l;
  }
  writePose(r);
  // Hold the position EXACTLY constant across a segment whose two keys share it
  // to within the double ULP. At 2.6e15 AU that ULP is ~0.5 AU; interpolating it
  // micro-shifts the camera every frame, which is invisible normally but jitters
  // the whole view at extreme zoom. (A real move stays interpolated.)
  {
    const double dx = k1.pos[0]-k0.pos[0], dy = k1.pos[1]-k0.pos[1], dz = k1.pos[2]-k0.pos[2];
    const double m2 = k0.pos[0]*k0.pos[0] + k0.pos[1]*k0.pos[1] + k0.pos[2]*k0.pos[2];
    if (dx*dx + dy*dy + dz*dz <= 1e-18 * (k0.tie ? m2 : std::max(1.0, m2))) {
      out.pos[0] = k0.pos[0]; out.pos[1] = k0.pos[1]; out.pos[2] = k0.pos[2];
    }
  }
  // Orientation via the exact matrices (shortest-arc nlerp), not the Euler
  // channels — so the aim stays precise enough to hit a target at extreme zoom.
  if (k0.mValid && k1.mValid) {
    kfNlerpMat(k0.m, k1.m, t, out.m);   out.mValid  = true;
    kfNlerpMatD(k0.m, k1.m, t, out.md); out.mdValid = true;   // double copy for the deep-zoom view transform
  } else { out.mValid = false; out.mdValid = false; }
  return true;
}

// ── Generic transform-keyframe helpers (cameras + non-simulated bodies) ──────
void Renderer::InterpolateKeyframeTransform(const std::vector<CameraKeyframe>& kfs,
                                            unsigned int frame,
                                            dvec3& pos, vec3& rotDeg) {
  KeyframePose p;
  if (!EvalKeyframes(kfs, frame, p)) return;
  pos    = dvec3(p.pos[0], p.pos[1], p.pos[2]);
  rotDeg = { p.pitch, p.rotation, p.roll };
}

void Renderer::InsertTransformKeyframe(std::vector<CameraKeyframe>& kfs,
                                       unsigned int frame,
                                       const dvec3& pos, const vec3& rotDeg) {
  CameraKeyframe kf;
  kf.frame    = frame;
  kf.pos[0]   = pos.x; kf.pos[1] = pos.y; kf.pos[2] = pos.z;
  kf.pitch    = rotDeg.x;   // Euler stored in degrees (pitch=x, rotation=y, roll=z)
  kf.rotation = rotDeg.y;
  kf.roll     = rotDeg.z;
  kf.zoom     = 0.0f;       // unused for objects/clouds
  for (auto& k : kfs)
    if (k.frame == frame) { kf.smooth = k.smooth; k = kf; return; }
  auto it = kfs.begin();
  while (it != kfs.end() && it->frame < frame) ++it;
  kfs.insert(it, kf);
}

void Renderer::RemoveNearestKeyframe(std::vector<CameraKeyframe>& kfs,
                                     unsigned int frame) {
  if (kfs.empty()) return;
  int best = 0;
  unsigned int bestD = (frame > kfs[0].frame) ? frame - kfs[0].frame : kfs[0].frame - frame;
  for (int i = 1; i < (int)kfs.size(); ++i) {
    unsigned int d = (frame > kfs[i].frame) ? frame - kfs[i].frame : kfs[i].frame - frame;
    if (d < bestD) { bestD = d; best = i; }
  }
  kfs.erase(kfs.begin() + best);
}

// ─────────────────────────────────────────────────────────────────────────────
// Destructor
// ─────────────────────────────────────────────────────────────────────────────
Renderer::~Renderer() {
  StopRecording();
  DestroyComputeResources();
  DestroyRecOutputTex();
  DestroyPipFBO();
  DestroyViewportFBO();
  if (initialised) {
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
  }
  glfwDestroyWindow(window);
  glfwTerminate();
}
