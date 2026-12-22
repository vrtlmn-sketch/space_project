// The music player's look (audio.h). Exploration: a faint note and the song's
// name in the bottom-right corner. Editor: a small round play button there that
// opens into a player while the mouse is over it.
#include "audio.h"
#include "uiScale.h"
#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>
#include <cstdlib>

namespace audio {
namespace {

std::string Clock(double s) {
  const int t = (int)std::max(s, 0.0);
  char b[16];
  std::snprintf(b, sizeof(b), "%d:%02d", t / 60, t % 60);
  return b;
}

ImU32 Col(float v, float a) { return ImGui::ColorConvertFloat4ToU32(ImVec4(v, v, v, a)); }
ImU32 Themed(ImGuiCol c, float a = 1.0f) { ImVec4 v = ImGui::GetStyleColorVec4(c); v.w *= a; return ImGui::ColorConvertFloat4ToU32(v); }

void Note(ImDrawList* dl, ImVec2 p, float h, ImU32 c) {   // an eighth note, its head's middle at p
  const float r = h * 0.22f;
  dl->AddCircleFilled(p, r, c, 12);
  const ImVec2 top(p.x + r * 0.85f, p.y - h);
  dl->AddLine(ImVec2(p.x + r * 0.85f, p.y), top, c, std::max(1.0f, h * 0.09f));
  dl->AddBezierQuadratic(top, ImVec2(top.x + h * 0.42f, top.y + h * 0.25f), ImVec2(top.x + h * 0.30f, top.y + h * 0.62f),
                         c, std::max(1.0f, h * 0.09f));
}

// A triangle pointing right (dir 1) or left (-1) whose back edge is at x0: w long, 2h tall.
void TriFrom(ImDrawList* dl, float x0, float cy, float w, float h, float dir, ImU32 col) {
  dl->AddTriangleFilled(ImVec2(x0 + dir * w, cy), ImVec2(x0, cy - h), ImVec2(x0, cy + h), col);
}
// The same, with its centroid on c: a play sign that LOOKS centred in its circle.
void TriAt(ImDrawList* dl, ImVec2 c, float w, float h, ImU32 col) { TriFrom(dl, c.x - w / 3.0f, c.y, w, h, 1.0f, col); }
// Two triangles tip to back, the pair centred on c: previous / next.
void TwinAt(ImDrawList* dl, ImVec2 c, float w, float h, float dir, ImU32 col) {
  TriFrom(dl, c.x - dir * w, c.y, w, h, dir, col);
  TriFrom(dl, c.x, c.y, w, h, dir, col);
}
// Two bars, whole pixels, mirror images about c.x (c is on a pixel corner).
void PauseAt(ImDrawList* dl, ImVec2 c, float bar, float gap, float h, ImU32 col) {
  const float b = std::round(bar), g = 2.0f * std::round(gap * 0.5f), hh = std::round(h * 0.5f);
  dl->AddRectFilled(ImVec2(c.x - g * 0.5f - b, c.y - hh), ImVec2(c.x - g * 0.5f, c.y + hh), col);
  dl->AddRectFilled(ImVec2(c.x + g * 0.5f, c.y - hh), ImVec2(c.x + g * 0.5f + b, c.y + hh), col);
}
ImVec2 Snap(ImVec2 p) { return ImVec2(std::round(p.x), std::round(p.y)); }

void DrawCorner() {
  if (!Playing()) return;
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const Song s = Current();
  const std::string text = s.artist.empty() ? s.title : s.title + "  ·  " + s.artist;
  const float fs = ImGui::GetFontSize() * 0.85f;
  const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, 1e9f, 0.0f, text.c_str());
  const float m = Em(14.0f);
  const ImVec2 tp = Snap(ImVec2(vp->Pos.x + vp->Size.x - m - ts.x, vp->Pos.y + vp->Size.y - m - ts.y));
  const ImU32 c = Col(0.85f, 0.28f);
  dl->AddText(ImGui::GetFont(), fs, tp, c, text.c_str());
  Note(dl, ImVec2(tp.x - Em(10.0f), tp.y + ts.y * 0.78f), ts.y * 0.8f, c);
}

void DrawEditor() {
  static float open = 0.0f;              // 0 = the round button, 1 = the whole player
  static bool  seeking = false;
  static ImRect last;                    // where it was last frame, for the hover test
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const ImGuiIO& io = ImGui::GetIO();
  const ImGuiStyle& st = ImGui::GetStyle();
  ImFont* f = ImGui::GetFont();
  const float fs = ImGui::GetFontSize(), fsSmall = std::round(fs * 0.86f);

  // Layout, all from one padding.
  const float P = Em(14.0f), btn = Em(28.0f), m = Em(12.0f);
  const float W = Em(272.0f);
  const float yTitle = P, yArtist = yTitle + fs + Em(3.0f);
  const float yBar = std::round(yArtist + fsSmall + Em(16.0f));
  const float R = Em(15.0f);
  const float yCtl = std::round(yBar + Em(14.0f) + R);
  const float H = std::round(yCtl + R + P);

  const bool over = last.Contains(io.MousePos) && ImGui::IsMousePosValid(&io.MousePos);
  const float goal = (over || seeking) ? 1.0f : 0.0f;
  open += (goal - open) * (1.0f - std::exp(-io.DeltaTime * 16.0f));
  if (std::abs(goal - open) < 0.002f) open = goal;
  const float e = open * open * (3.0f - 2.0f * open);
  const ImVec2 size(std::round(btn + (W - btn) * e), std::round(btn + (H - btn) * e));
  const ImVec2 br = Snap(ImVec2(vp->Pos.x + vp->Size.x - m, vp->Pos.y + vp->Size.y - m));   // anchored at its bottom-right
  const ImVec2 tl(br.x - size.x, br.y - size.y);
  last = ImRect(tl, br);

  ImGui::SetNextWindowPos(tl);
  ImGui::SetNextWindowSize(size);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                                 ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoScrollWithMouse;
  if (ImGui::Begin("##musicPlayer", nullptr, flags)) {
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // The theme's own popup colours and corners: it is a small floating card like a popup.
    const float cardRound = std::max(st.PopupRounding, st.FrameRounding * 1.5f);
    const float round = std::min(size.y * 0.5f, btn * 0.5f + (cardRound - btn * 0.5f) * e);
    dl->AddRectFilled(tl, br, Themed(ImGuiCol_PopupBg, 1.0f), round);
    dl->AddRect(tl, br, Themed(ImGuiCol_Border), round, 0, 1.0f);
    const ImU32 text = Themed(ImGuiCol_Text), muted = Themed(ImGuiCol_TextDisabled);

    const float closed = std::clamp(1.0f - e * 2.5f, 0.0f, 1.0f);
    if (closed > 0.0f) {                                         // the round button
      const ImVec2 c(br.x - btn * 0.5f, br.y - btn * 0.5f);
      TriAt(dl, c, Em(9.0f), Em(5.5f), Themed(ImGuiCol_Text, closed));
      const double len = Length();
      if (Playing() && len > 0.0) {                              // how far the song is, round its edge
        const float a0 = -IM_PI * 0.5f, a1 = a0 + 2.0f * IM_PI * (float)std::clamp(Position() / len, 0.0, 1.0);
        dl->PathArcTo(c, btn * 0.5f - 1.5f, a0, a1, 32);
        dl->PathStroke(Themed(ImGuiCol_Text, 0.8f * closed), 0, 2.0f);
      }
    }

    const float a = std::clamp((e - 0.55f) / 0.45f, 0.0f, 1.0f);
    if (a > 0.0f) {
      dl->PushClipRect(tl, br, true);
      const ImVec2 o(br.x - W, br.y - H);                         // laid out at full size from its top-left
      const ImU32 textA = Themed(ImGuiCol_Text, a), mutedA = Themed(ImGuiCol_TextDisabled, a);
      (void)text; (void)muted;
      const Song s = Current();
      const std::string title = HasMusic() ? s.title : "No music";
      const std::string artist = HasMusic() ? (s.artist.empty() ? std::string("Unknown artist") : s.artist)
                                            : std::string("Put songs in assets/music");
      const ImVec4 clip(o.x + P, o.y, o.x + W - P, o.y + H);     // a long name is cut at the padding
      dl->AddText(f, fs, Snap(ImVec2(o.x + P, o.y + yTitle)), textA, title.c_str(), nullptr, 0.0f, &clip);
      dl->AddText(f, fsSmall, Snap(ImVec2(o.x + P, o.y + yArtist)), mutedA, artist.c_str(), nullptr, 0.0f, &clip);

      // Time, the bar (click or drag to move in the song), length. Both times
      // get the same column, so the bar does not move as the digits change.
      const double len = Length(), pos = Position();
      const std::string t0 = Clock(pos), t1 = Clock(len);
      const float col = f->CalcTextSizeA(fsSmall, 1e9f, 0.0f, "00:00").x;
      const float rowY = o.y + yBar;
      const float tY = std::round(rowY - fsSmall * 0.5f);
      dl->AddText(f, fsSmall, ImVec2(std::round(o.x + P), tY), mutedA, t0.c_str());
      const float w1 = f->CalcTextSizeA(fsSmall, 1e9f, 0.0f, t1.c_str()).x;
      dl->AddText(f, fsSmall, ImVec2(std::round(o.x + W - P - w1), tY), mutedA, t1.c_str());
      const float bx0 = std::round(o.x + P + col + Em(8.0f)), bx1 = std::round(o.x + W - P - col - Em(8.0f));
      ImGui::SetCursorScreenPos(ImVec2(bx0 - Em(6.0f), rowY - Em(9.0f)));
      ImGui::InvisibleButton("##seek", ImVec2(bx1 - bx0 + Em(12.0f), Em(18.0f)));
      const bool barHot = ImGui::IsItemHovered() || seeking;
      if (ImGui::IsItemActivated()) seeking = true;
      if (seeking && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) seeking = false;
      float k = len > 0.0 ? (float)std::clamp(pos / len, 0.0, 1.0) : 0.0f;
      if (seeking && len > 0.0) {
        k = std::clamp((io.MousePos.x - bx0) / (bx1 - bx0), 0.0f, 1.0f);
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) || ImGui::IsItemDeactivated()) { Seek(k * len); seeking = false; }
      }
      const float kx = bx0 + (bx1 - bx0) * k, th = Em(1.5f);
      dl->AddRectFilled(ImVec2(bx0, rowY - th), ImVec2(bx1, rowY + th), Themed(ImGuiCol_FrameBgHovered, a), th);
      dl->AddRectFilled(ImVec2(bx0, rowY - th), ImVec2(kx, rowY + th), textA, th);
      dl->AddCircleFilled(ImVec2(kx, rowY), barHot ? Em(6.0f) : Em(5.0f), textA, 16);

      // Previous, play / pause, next.
      const ImVec2 mid = Snap(ImVec2(o.x + W * 0.5f, o.y + yCtl));
      const float gap = Em(50.0f), rs = Em(14.0f);
      auto button = [&](const char* id, ImVec2 c, float r) {
        ImGui::SetCursorScreenPos(ImVec2(c.x - r, c.y - r));
        const bool hit = ImGui::InvisibleButton(id, ImVec2(r * 2.0f, r * 2.0f));
        return std::make_pair(hit, ImGui::IsItemHovered());
      };
      const ImVec2 cp(mid.x - gap, mid.y), cn(mid.x + gap, mid.y);
      auto [prev, prevHot] = button("##prev", cp, rs);
      if (prevHot) dl->AddCircleFilled(cp, rs, Themed(ImGuiCol_ButtonHovered, a), 24);
      TwinAt(dl, cp, Em(8.0f), Em(6.5f), -1.0f, textA);
      auto [play, playHot] = button("##play", mid, R);
      dl->AddCircleFilled(mid, playHot ? R + 1.0f : R, textA, 32);
      const ImU32 ink = Themed(ImGuiCol_PopupBg, a);
      if (Playing()) PauseAt(dl, mid, Em(3.5f), Em(4.0f), Em(11.0f), ink);
      else           TriAt(dl, mid, Em(10.5f), Em(6.5f), ink);
      auto [next, nextHot] = button("##next", cn, rs);
      if (nextHot) dl->AddCircleFilled(cn, rs, Themed(ImGuiCol_ButtonHovered, a), 24);
      TwinAt(dl, cn, Em(8.0f), Em(6.5f), 1.0f, textA);
      if (prev) Previous();
      if (play) TogglePlay();
      if (next) Next();
      dl->PopClipRect();
    } else {
      seeking = false;
    }
  }
  ImGui::End();
  ImGui::PopStyleVar(2);
}

}  // namespace

void DrawPlayer(bool exploring) {
  if (exploring) DrawCorner(); else DrawEditor();
}

}  // namespace audio
