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

ImU32 Themed(ImGuiCol c, float a = 1.0f) { ImVec4 v = ImGui::GetStyleColorVec4(c); v.w *= a; return ImGui::ColorConvertFloat4ToU32(v); }

// An eighth note, h tall, its head's middle at p (the font has no music glyph).
void Note(ImDrawList* dl, ImVec2 p, float h, ImU32 c) {
  const float r = h * 0.24f, t = std::max(1.0f, h * 0.10f);
  dl->AddEllipseFilled(p, ImVec2(r * 1.2f, r * 0.9f), c, -0.35f, 16);
  const ImVec2 top(p.x + r * 1.05f, p.y - h);
  dl->AddLine(ImVec2(top.x, p.y - r * 0.2f), top, c, t);
  dl->AddBezierQuadratic(top, ImVec2(top.x + h * 0.40f, top.y + h * 0.22f), ImVec2(top.x + h * 0.32f, top.y + h * 0.58f), c, t);
}

// A speaker, its box's middle at c, with as many sound waves as the level says
// (none and a cross when silent).
void Speaker(ImDrawList* dl, ImVec2 c, float h, float level, ImU32 col) {
  const float t = std::max(1.0f, h * 0.11f);
  const ImVec2 b0(c.x - h * 0.50f, c.y - h * 0.18f), b1(c.x - h * 0.28f, c.y + h * 0.18f);
  dl->AddRectFilled(b0, b1, col);
  dl->AddQuadFilled(ImVec2(b1.x, b0.y), ImVec2(c.x + h * 0.02f, c.y - h * 0.40f), ImVec2(c.x + h * 0.02f, c.y + h * 0.40f), ImVec2(b1.x, b1.y), col);
  const ImVec2 o(c.x + h * 0.06f, c.y);
  if (level <= 0.001f) {
    const float x = c.x + h * 0.38f, r = h * 0.15f;
    dl->AddLine(ImVec2(x - r, c.y - r), ImVec2(x + r, c.y + r), col, t);
    dl->AddLine(ImVec2(x - r, c.y + r), ImVec2(x + r, c.y - r), col, t);
    return;
  }
  dl->PathArcTo(o, h * 0.26f, -0.75f, 0.75f, 10); dl->PathStroke(col, 0, t);
  if (level > 0.5f) { dl->PathArcTo(o, h * 0.46f, -0.80f, 0.80f, 12); dl->PathStroke(col, 0, t); }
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

// "Title · Artist" in muted small text, its right end at x and its middle at y.
void NowPlaying(ImDrawList* dl, float x, float y, float alpha) {
  const Song s = Current();
  const std::string text = s.artist.empty() ? s.title : s.title + "  ·  " + s.artist;
  ImFont* f = ImGui::GetFont();
  const float fs = std::round(ImGui::GetFontSize() * 0.86f);
  const ImVec2 ts = f->CalcTextSizeA(fs, 1e9f, 0.0f, text.c_str());
  dl->AddText(f, fs, Snap(ImVec2(x - ts.x, y - ts.y * 0.5f)), Themed(ImGuiCol_TextDisabled, alpha), text.c_str());
}

// Where the player's corner is: the bottom-right of the window, m in from it.
ImVec2 Corner() {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float m = Em(12.0f);
  return Snap(ImVec2(vp->Pos.x + vp->Size.x - m, vp->Pos.y + vp->Size.y - m));
}

void DrawCorner() {
  // Exploration: the song's name alone, right-aligned with the scale bar
  // (explorationMap.cpp: 18 px in, its line 22 px up) and one line above it,
  // with the same shadow as the scale bar's text so it reads over a bright sky.
  if (!Playing()) return;
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const Song s = Current();
  const std::string text = s.artist.empty() ? s.title : s.title + "  \u00b7  " + s.artist;
  ImFont* f = ImGui::GetFont();
  const float fs = ImGui::GetFontSize() * 1.15f;
  const ImVec2 ts = f->CalcTextSizeA(fs, 1e9f, 0.0f, text.c_str());
  const ImVec2 p = Snap(ImVec2(vp->Pos.x + vp->Size.x - 18.0f - ts.x, vp->Pos.y + vp->Size.y - 22.0f - Em(28.0f) - ts.y * 0.5f));
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const ImVec2 n(p.x - ts.y * 0.75f, p.y + ts.y * 0.78f);           // the note, before the name
  Note(dl, ImVec2(n.x + 1.0f, n.y + 1.0f), ts.y * 0.72f, IM_COL32(0, 0, 0, 120));
  Note(dl, n, ts.y * 0.72f, IM_COL32(255, 255, 255, 255));
  dl->AddText(f, fs, ImVec2(p.x + 1.0f, p.y + 1.0f), IM_COL32(0, 0, 0, 120), text.c_str());
  dl->AddText(f, fs, p, IM_COL32(255, 255, 255, 255), text.c_str());
}

void DrawEditor() {
  static float open = 0.0f;              // 0 = the round button, 1 = the whole player
  static bool  seeking = false;
  static bool  volHold = false;
  static ImRect last;                    // where it was last frame, for the hover test
  const ImGuiIO& io = ImGui::GetIO();
  const ImGuiStyle& st = ImGui::GetStyle();
  ImFont* f = ImGui::GetFont();
  const float fs = ImGui::GetFontSize(), fsSmall = std::round(fs * 0.86f);

  // Layout, all from one padding.
  const float P = Em(14.0f), btn = Em(28.0f);
  const float W = Em(272.0f);
  const float yTitle = P, yArtist = yTitle + fs + Em(3.0f);
  const float yBar = std::round(yArtist + fsSmall + Em(16.0f));
  const float R = Em(15.0f);
  const float yCtl = std::round(yBar + Em(14.0f) + R);
  const float H = std::round(yCtl + R + P);

  const bool over = last.Contains(io.MousePos) && ImGui::IsMousePosValid(&io.MousePos);
  const float goal = (over || seeking || volHold) ? 1.0f : 0.0f;
  open += (goal - open) * (1.0f - std::exp(-io.DeltaTime * 16.0f));
  if (std::abs(goal - open) < 0.002f) open = goal;
  const float e = open * open * (3.0f - 2.0f * open);
  const ImVec2 size(std::round(btn + (W - btn) * e), std::round(btn + (H - btn) * e));
  const ImVec2 br = Corner();            // anchored at its bottom-right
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
      if (Playing()) {
        PauseAt(dl, Snap(c), Em(2.5f), Em(3.0f), Em(9.0f), Themed(ImGuiCol_Text, closed));
        NowPlaying(ImGui::GetForegroundDrawList(), tl.x - Em(10.0f), c.y, closed);
      } else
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
      const ImVec4 clip(o.x + P, o.y, o.x + W - P - Em(76.0f), o.y + H);     // a long name is cut before the volume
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

      // Volume, at the right of the controls: the speaker mutes and unmutes,
      // the short bar beside it sets the level (drawn like the song's bar).
      {
        static float before = 0.775f;            // the level to come back to after a mute
        static bool  dragging = false;
        const float vy = std::round(o.y + yTitle + fs * 0.5f);          // level with the title, at its right
        const float vx1 = std::round(o.x + W - P), vx0 = std::round(vx1 - Em(44.0f));
        const ImVec2 sc = Snap(ImVec2(vx0 - Em(14.0f), vy));
        ImGui::SetCursorScreenPos(ImVec2(sc.x - Em(10.0f), sc.y - Em(10.0f)));
        if (ImGui::InvisibleButton("##mute", ImVec2(Em(20.0f), Em(20.0f)))) {
          if (Volume() > 0.0f) { before = Volume(); SetVolume(0.0f); } else SetVolume(before > 0.02f ? before : 0.775f);
          MarkVolumeDirty();
        }
        if (ImGui::IsItemHovered()) dl->AddCircleFilled(sc, Em(11.0f), Themed(ImGuiCol_ButtonHovered, a), 24);
        Speaker(dl, sc, Em(15.0f), Volume(), textA);              // the same white as the other controls
        ImGui::SetCursorScreenPos(ImVec2(vx0 - Em(5.0f), vy - Em(9.0f)));
        ImGui::InvisibleButton("##volume", ImVec2(vx1 - vx0 + Em(10.0f), Em(18.0f)));
        const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
        if (ImGui::IsItemActive()) { SetVolume((io.MousePos.x - vx0) / (vx1 - vx0)); dragging = true; }
        else if (dragging) { dragging = false; MarkVolumeDirty(); }
        if (ImGui::IsItemHovered() && io.MouseWheel != 0.0f) { SetVolume(Volume() + io.MouseWheel * 0.05f); MarkVolumeDirty(); }
        // Drawn exactly as the song's bar: same track, fill and ball.
        const float vk = vx0 + (vx1 - vx0) * Volume();
        dl->AddRectFilled(ImVec2(vx0, vy - th), ImVec2(vx1, vy + th), Themed(ImGuiCol_FrameBgHovered, a), th);
        dl->AddRectFilled(ImVec2(vx0, vy - th), ImVec2(vk, vy + th), textA, th);
        dl->AddCircleFilled(ImVec2(vk, vy), hot ? Em(6.0f) : Em(5.0f), textA, 16);
        volHold = ImGui::IsItemActive();                  // keeps it open while dragging off it
      }
      dl->PopClipRect();
    } else {
      seeking = volHold = false;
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
