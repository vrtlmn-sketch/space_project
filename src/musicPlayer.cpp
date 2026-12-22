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

namespace audio {
namespace {

std::string Clock(double s) {
  const int t = (int)std::max(s, 0.0);
  char b[16];
  std::snprintf(b, sizeof(b), "%d:%02d", t / 60, t % 60);
  return b;
}

ImU32 Col(float v, float a) { return ImGui::ColorConvertFloat4ToU32(ImVec4(v, v, v, a)); }

void Note(ImDrawList* dl, ImVec2 p, float h, ImU32 c) {   // an eighth note, its head's middle at p
  const float r = h * 0.22f;
  dl->AddCircleFilled(p, r, c, 12);
  const ImVec2 top(p.x + r * 0.85f, p.y - h);
  dl->AddLine(ImVec2(p.x + r * 0.85f, p.y), top, c, std::max(1.0f, h * 0.09f));
  dl->AddBezierQuadratic(top, ImVec2(top.x + h * 0.42f, top.y + h * 0.25f), ImVec2(top.x + h * 0.30f, top.y + h * 0.62f),
                         c, std::max(1.0f, h * 0.09f));
}

void Triangle(ImDrawList* dl, ImVec2 c, float r, ImU32 col, bool left = false) {   // pointing right (or left), centred on c
  const float s = left ? -1.0f : 1.0f;
  dl->AddTriangleFilled(ImVec2(c.x + s * r, c.y), ImVec2(c.x - s * r * 0.55f, c.y - r * 0.9f), ImVec2(c.x - s * r * 0.55f, c.y + r * 0.9f), col);
}

void DrawCorner() {
  if (!Playing()) return;
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const Song s = Current();
  const std::string text = s.artist.empty() ? s.title : s.title + "  ·  " + s.artist;
  const float fs = ImGui::GetFontSize() * 0.85f;
  const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, 1e9f, 0.0f, text.c_str());
  const float m = Em(14.0f);
  const ImVec2 tp(vp->Pos.x + vp->Size.x - m - ts.x, vp->Pos.y + vp->Size.y - m - ts.y);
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

  const float btn = Em(30.0f), W = Em(300.0f), H = Em(118.0f), m = Em(14.0f);
  const bool over = last.Contains(io.MousePos) && ImGui::IsMousePosValid(&io.MousePos);
  const float goal = (over || seeking) ? 1.0f : 0.0f;
  open += (goal - open) * (1.0f - std::exp(-io.DeltaTime * 16.0f));
  if (std::abs(goal - open) < 0.002f) open = goal;
  const float e = open * open * (3.0f - 2.0f * open);
  const ImVec2 size(btn + (W - btn) * e, btn + (H - btn) * e);
  const ImVec2 br(vp->Pos.x + vp->Size.x - m, vp->Pos.y + vp->Size.y - m);   // anchored at its bottom-right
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
    const float round = std::min(size.y * 0.5f, btn * 0.5f + (Em(16.0f) - btn * 0.5f) * e);
    dl->AddRectFilled(tl, br, IM_COL32(18, 20, 26, (int)(150 + 80 * e)), round);
    dl->AddRect(tl, br, Col(0.9f, 0.35f + 0.25f * e), round, 0, 1.2f);

    const float closed = std::clamp(1.0f - e * 2.5f, 0.0f, 1.0f);
    if (closed > 0.0f) {                                         // the round button
      const ImVec2 c(br.x - btn * 0.5f, br.y - btn * 0.5f);
      Triangle(dl, ImVec2(c.x + btn * 0.04f, c.y), btn * 0.22f, Col(0.95f, 0.9f * closed));
      const double len = Length();
      if (Playing() && len > 0.0) {                              // how far the song is, round its edge
        const float a0 = -IM_PI * 0.5f, a1 = a0 + 2.0f * IM_PI * (float)std::clamp(Position() / len, 0.0, 1.0);
        dl->PathArcTo(c, btn * 0.5f - 1.5f, a0, a1, 32);
        dl->PathStroke(Col(1.0f, 0.75f * closed), 0, 2.0f);
      }
    }

    const float a = std::clamp((e - 0.55f) / 0.45f, 0.0f, 1.0f);
    if (a > 0.0f) {
      dl->PushClipRect(tl, br, true);
      const ImVec2 o(br.x - W, br.y - H);                         // laid out at full size from its top-left
      const Song s = Current();
      ImFont* f = ImGui::GetFont();
      const float fs = ImGui::GetFontSize();
      const float px = Em(22.0f);
      const std::string title = HasMusic() ? s.title : "No music";
      const std::string artist = HasMusic() ? (s.artist.empty() ? std::string("Unknown artist") : s.artist)
                                            : std::string("Put songs in assets/music");
      dl->AddText(f, fs * 1.15f, ImVec2(o.x + px, o.y + Em(12.0f)), Col(1.0f, a), title.c_str());
      dl->AddText(f, fs * 1.15f, ImVec2(o.x + px + 0.6f, o.y + Em(12.0f)), Col(1.0f, a), title.c_str());   // bold by a double strike
      dl->AddText(f, fs * 0.85f, ImVec2(o.x + px, o.y + Em(32.0f)), Col(0.75f, a), artist.c_str());

      // Time, the bar (click or drag to move in the song), length.
      const double len = Length(), pos = Position();
      const std::string t0 = Clock(pos), t1 = Clock(len);
      const float fsT = fs * 0.8f, rowY = o.y + Em(60.0f);
      const ImVec2 s0 = f->CalcTextSizeA(fsT, 1e9f, 0.0f, t0.c_str()), s1 = f->CalcTextSizeA(fsT, 1e9f, 0.0f, t1.c_str());
      dl->AddText(f, fsT, ImVec2(o.x + px, rowY - s0.y * 0.5f), Col(0.85f, a), t0.c_str());
      dl->AddText(f, fsT, ImVec2(o.x + W - px - s1.x, rowY - s1.y * 0.5f), Col(0.85f, a), t1.c_str());
      const float bx0 = o.x + px + Em(38.0f), bx1 = o.x + W - px - Em(38.0f);
      ImGui::SetCursorScreenPos(ImVec2(bx0 - Em(4.0f), rowY - Em(8.0f)));
      ImGui::InvisibleButton("##seek", ImVec2(bx1 - bx0 + Em(8.0f), Em(16.0f)));
      if (ImGui::IsItemActivated()) seeking = true;
      if (seeking && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) seeking = false;
      float k = len > 0.0 ? (float)std::clamp(pos / len, 0.0, 1.0) : 0.0f;
      if (seeking && len > 0.0) {
        k = std::clamp((io.MousePos.x - bx0) / (bx1 - bx0), 0.0f, 1.0f);
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) || ImGui::IsItemDeactivated()) { Seek(k * len); seeking = false; }
      }
      const float kx = bx0 + (bx1 - bx0) * k;
      dl->AddLine(ImVec2(bx0, rowY), ImVec2(bx1, rowY), Col(0.5f, a), 2.0f);
      dl->AddLine(ImVec2(bx0, rowY), ImVec2(kx, rowY), Col(1.0f, a), 3.0f);
      dl->AddCircleFilled(ImVec2(kx, rowY), Em(5.5f), Col(1.0f, a), 16);

      // Previous, play / pause, next.
      const float cy = o.y + Em(92.0f), cx = o.x + W * 0.5f, R = Em(15.0f), gap = Em(52.0f);
      auto button = [&](const char* id, ImVec2 c, float r) {
        ImGui::SetCursorScreenPos(ImVec2(c.x - r, c.y - r));
        const bool hit = ImGui::InvisibleButton(id, ImVec2(r * 2.0f, r * 2.0f));
        if (ImGui::IsItemHovered()) dl->AddCircleFilled(c, r, Col(1.0f, 0.10f * a), 24);
        return hit;
      };
      if (button("##prev", ImVec2(cx - gap, cy), Em(13.0f))) Previous();
      Triangle(dl, ImVec2(cx - gap - Em(4.0f), cy), Em(7.0f), Col(1.0f, a), true);
      Triangle(dl, ImVec2(cx - gap + Em(5.0f), cy), Em(7.0f), Col(1.0f, a), true);
      if (button("##play", ImVec2(cx, cy), R)) TogglePlay();
      dl->AddCircleFilled(ImVec2(cx, cy), R, Col(1.0f, a), 32);
      if (Playing()) {
        const ImU32 d = IM_COL32(18, 20, 26, (int)(255 * a));
        dl->AddRectFilled(ImVec2(cx - Em(5.5f), cy - Em(6.5f)), ImVec2(cx - Em(1.8f), cy + Em(6.5f)), d);
        dl->AddRectFilled(ImVec2(cx + Em(1.8f), cy - Em(6.5f)), ImVec2(cx + Em(5.5f), cy + Em(6.5f)), d);
      } else
        Triangle(dl, ImVec2(cx + Em(1.5f), cy), Em(7.5f), IM_COL32(18, 20, 26, (int)(255 * a)));
      if (button("##next", ImVec2(cx + gap, cy), Em(13.0f))) Next();
      Triangle(dl, ImVec2(cx + gap - Em(5.0f), cy), Em(7.0f), Col(1.0f, a));
      Triangle(dl, ImVec2(cx + gap + Em(4.0f), cy), Em(7.0f), Col(1.0f, a));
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
