#include "uiRows.h"
#include "uiScale.h"

#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

bool gUiFlatSections = false;

namespace {
bool Modern() { return gUiFlatSections; }
bool Named(const char* label) { return ImGui::FindRenderedTextEnd(label) != label; }
std::string Hidden(const char* label) { return Named(label) ? std::string("##") + label : std::string(label); }

float RowRight() {
  const ImGuiWindow* w = ImGui::GetCurrentWindow();
  return w->WorkRect.Max.x;
}
float ControlX() {                                             // screen x where the controls begin
  const ImGuiWindow* w = ImGui::GetCurrentWindow();
  return std::floor(w->WorkRect.Max.x - w->WorkRect.GetWidth() * 0.54f);
}
bool AtTop() {
  const ImGuiWindow* w = ImGui::GetCurrentWindow();
  return w->DC.CursorPos.y <= w->DC.CursorStartPos.y + 1.0f;
}
void Gap(float px) { ImGui::SetCursorPosY(std::floor(ImGui::GetCursorPosY() + Em(px))); }

// The UI has one weight of each font; headings are drawn twice, a hair apart.
void BoldText(ImDrawList* dl, ImVec2 p, ImU32 col, const char* a, const char* b) {
  dl->AddText(p, col, a, b);
  dl->AddText(ImVec2(p.x + Em(0.55f), p.y), col, a, b);
}
struct SizedFont {
  explicit SizedFont(float px) { ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * px / 14.0f); }
  ~SizedFont() { ImGui::PopFont(); }
};
void Chevron(ImDrawList* dl, ImVec2 c, bool open, ImU32 col) {
  const float e = Em(4.0f);
  if (open) { dl->PathLineTo(ImVec2(c.x - e, c.y - e * 0.5f)); dl->PathLineTo(ImVec2(c.x, c.y + e * 0.5f)); dl->PathLineTo(ImVec2(c.x + e, c.y - e * 0.5f)); }
  else      { dl->PathLineTo(ImVec2(c.x - e * 0.5f, c.y - e)); dl->PathLineTo(ImVec2(c.x + e * 0.5f, c.y)); dl->PathLineTo(ImVec2(c.x - e * 0.5f, c.y + e)); }
  dl->PathStroke(col, 0, std::max(1.0f, Em(1.5f)));
}
ImU32 Faint(float a) { return ImGui::GetColorU32(ImGuiCol_Text, a); }

// ── Cards ──
// A card is drawn before what is on it, so its height is not known yet: it is
// drawn short, and its lower corners are moved down when it is closed.
struct Card { ImGuiWindow* w = nullptr; int frame = -1, v0 = 0, v1 = 0; float y0 = 0.0f, drawn = 0.0f, right = 0.0f, content = 0.0f, top = 0.0f; } gCard;
float CardPad() { return std::floor(Em(12.0f)); }
bool CardOpen() { return gCard.w && gCard.w == ImGui::GetCurrentWindow() && gCard.frame == ImGui::GetFrameCount(); }
void CardBegin() {
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  if (w->SkipItems) return;
  const float round = Em(10.0f), x0 = w->WorkRect.Min.x, x1 = w->WorkRect.Max.x;
  gCard.w = w; gCard.frame = ImGui::GetFrameCount();
  gCard.y0 = std::floor(w->DC.CursorPos.y); gCard.drawn = std::floor(round * 4.0f); gCard.right = x1; gCard.content = w->ContentRegionRect.Max.x;
  w->DC.CursorPos.y = gCard.y0;
  gCard.v0 = w->DrawList->VtxBuffer.Size;
  const ImVec2 a(x0, gCard.y0), b(x1, gCard.y0 + gCard.drawn);
  w->DrawList->AddRectFilled(a, b, ImGui::GetColorU32(ImGuiCol_ChildBg), round);
  w->DrawList->AddRect(a, b, ImGui::GetColorU32(ImGuiCol_Separator), round);
  gCard.v1 = w->DrawList->VtxBuffer.Size;
  ImGui::Indent(CardPad());
  w->WorkRect.Max.x -= CardPad();
  w->ContentRegionRect.Max.x = w->WorkRect.Max.x;             // what "the rest of the line" is measured against
}
void CardLine() {                                              // across the whole card
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  const float y = std::floor(w->DC.CursorPos.y) + 0.5f, out = CardOpen() ? CardPad() : 0.0f;
  w->DrawList->AddLine(ImVec2(w->WorkRect.Min.x, y), ImVec2(w->WorkRect.Max.x + out, y), ImGui::GetColorU32(ImGuiCol_Separator));
}

// Nothing on the card yet but its heading.
bool CardTop() { return CardOpen() && gCard.w->DC.CursorPos.y <= gCard.top + Em(5.0f); }

// A note stands close under what it is about, and further from what follows it.
ImVec2 gNoteEnd(-1.0f, -1.0f);
void AfterNote() {
  const ImVec2 p = ImGui::GetCurrentWindow()->DC.CursorPos;
  if (Modern() && p.x == gNoteEnd.x && p.y == gNoteEnd.y) Gap(5.0f);
}

// ── The row a name has begun ──
// PropLabel has put the name down and gone to the control's column. A control
// that wants the whole width goes back to the row's start.
struct Row { ImGuiWindow* w = nullptr; int frame = -1; ImVec2 start, ctl; float textY = 0.0f; } gRow;
bool NamedRow() {
  const ImGuiWindow* w = ImGui::GetCurrentWindow();
  return gRow.w == w && gRow.frame == ImGui::GetFrameCount() && w->DC.CursorPos.x == gRow.ctl.x && w->DC.CursorPos.y == gRow.ctl.y;
}
// To the start of the line under the name. Nothing to do without a name.
void UnderName() {
  if (!NamedRow()) return;
  ImGui::SetCursorScreenPos(ImVec2(gRow.start.x, gRow.textY + ImGui::GetFontSize()));
  ImGui::Dummy(ImVec2(0.0f, 0.0f));                             // ends the name's line
  ImGui::SetCursorScreenPos(ImVec2(gRow.start.x, std::floor(gRow.textY + ImGui::GetFontSize() + Em(7.0f))));
}

// The heading of a part that folds: its name at the left, an arrow at the right.
bool Fold(const char* title, ImGuiTreeNodeFlags flags, bool bold, float h, float out) {
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  if (w->SkipItems) return false;
  const ImGuiID id = w->GetID(title);
  bool open = ImGui::TreeNodeUpdateNextOpen(id, flags);
  const ImRect bb(w->DC.CursorPos, ImVec2(w->WorkRect.Max.x, w->DC.CursorPos.y + std::floor(Em(h))));
  ImGui::ItemSize(bb);
  if (!ImGui::ItemAdd(bb, id)) return open;
  bool hov = false, held = false;
  if (ImGui::ButtonBehavior(bb, id, &hov, &held)) {
    open = !open;
    w->DC.StateStorage->SetInt(id, open);
  }
  if (hov) w->DrawList->AddRectFilled(ImVec2(bb.Min.x - out, bb.Min.y), ImVec2(bb.Max.x + out, bb.Max.y), ImGui::GetColorU32(ImGuiCol_HeaderHovered), Em(9.0f));
  const ImVec2 at(bb.Min.x, std::floor(bb.GetCenter().y - ImGui::GetFontSize() * 0.5f));
  const char* end = ImGui::FindRenderedTextEnd(title);
  if (bold) BoldText(w->DrawList, at, ImGui::GetColorU32(ImGuiCol_Text), title, end);
  else      w->DrawList->AddText(at, ImGui::GetColorU32(ImGuiCol_Text), title, end);
  Chevron(w->DrawList, ImVec2(std::floor(bb.Max.x - Em(5.0f)), std::floor(bb.GetCenter().y)), open, ImGui::GetColorU32(hov ? ImGuiCol_Text : ImGuiCol_TextDisabled));
  return open;
}

// From the cursor to the row's right end: the name (none if empty) and the switch.
bool SwitchRow(const char* label, bool* v) {
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  if (w->SkipItems) return false;
  AfterNote();
  const float h = ImGui::GetFrameHeight();
  const ImVec2 p = w->DC.CursorPos;
  const ImVec2 size(std::max(w->WorkRect.Max.x - p.x, Em(40.0f)), h);
  const bool hit = ImGui::InvisibleButton(label, size);
  if (hit) { *v = !*v; ImGui::MarkItemEdited(ImGui::GetItemID()); }
  const bool hov = ImGui::IsItemHovered();
  if (Named(label))
    w->DrawList->AddText(ImVec2(p.x, p.y + ImGui::GetStyle().FramePadding.y), ImGui::GetColorU32(ImGuiCol_Text), label, ImGui::FindRenderedTextEnd(label));
  const ImVec2 sw(std::floor(Em(34.0f)), std::floor(Em(20.0f)));
  const ImVec2 a(std::floor(p.x + size.x - sw.x), std::floor(p.y + (h - sw.y) * 0.5f));
  const float r = sw.y * 0.5f;
  w->DrawList->AddRectFilled(a, ImVec2(a.x + sw.x, a.y + sw.y), *v ? ImGui::GetColorU32(hov ? ImGuiCol_SliderGrabActive : ImGuiCol_SliderGrab) : Faint(hov ? 0.26f : 0.18f), r);
  const ImVec2 c(*v ? a.x + sw.x - r : a.x + r, a.y + r);
  w->DrawList->AddCircleFilled(ImVec2(c.x, c.y + Em(0.8f)), r - Em(1.6f), ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.22f)), 24);
  w->DrawList->AddCircleFilled(c, r - Em(2.5f), ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, 1.0f)), 24);
  return hit;
}

// ImGui's SliderScalar with another face. inside = the text in the field and the
// field filled up to the value. Else a thin track with a knob: the whole width of
// the row, under the name, with the value at the right above it; or, with no name
// before it, the value beside it. Ctrl+click types a value; so does a click on it.
bool Slider(const char* id_, ImGuiDataType type, void* v, const void* lo, const void* hi, const char* fmt, ImGuiSliderFlags flags, bool inside) {
  ImGuiWindow* window = ImGui::GetCurrentWindow();
  if (window->SkipItems) return false;
  ImGuiContext& g = *ImGui::GetCurrentContext();
  const bool named = !inside && NamedRow();
  const float textY = gRow.textY;
  if (named) ImGui::SetCursorScreenPos(gRow.start);
  const ImGuiID id = window->GetID(id_);
  const ImVec2 p = window->DC.CursorPos;
  const float fs = ImGui::GetFontSize(), fh = ImGui::GetFrameHeight();
  const ImRect bb(p, ImVec2(p.x + ImGui::CalcItemWidth(), named ? std::floor(textY + fs + Em(18.0f)) : p.y + fh));
  ImGui::ItemSize(bb, g.Style.FramePadding.y);
  if (!ImGui::ItemAdd(bb, id, nullptr, ImGuiItemFlags_Inputable)) return false;

  char val[64], end[64];
  const char* valEnd = val + ImGui::DataTypeFormatString(val, sizeof(val), type, v, fmt);
  ImRect track = bb, value = bb;
  if (named) {
    track.Min.y = std::floor(textY + fs + Em(3.0f));
    value.Min.x = std::max(bb.Min.x, bb.Max.x - std::max(ImGui::CalcTextSize(val, valEnd).x, Em(40.0f)) - Em(6.0f));
    value.Max.y = track.Min.y;
  } else if (!inside && fmt[0]) {
    float tw = std::max(ImGui::CalcTextSize(val, valEnd).x, Em(38.0f));
    for (const void* e : { lo, hi }) { ImGui::DataTypeFormatString(end, sizeof(end), type, e, fmt); tw = std::max(tw, ImGui::CalcTextSize(end).x); }
    track.Max.x = std::floor(bb.Max.x - std::min(tw + Em(10.0f), bb.GetWidth() * 0.62f));
    value.Min.x = track.Max.x + Em(6.0f);
  }

  const bool over = ImGui::ItemHoverable(bb, id, g.LastItemData.ItemFlags);
  const bool onValue = over && !inside && fmt[0] && value.Contains(g.IO.MousePos);
  const bool hov = over && (onValue || track.Contains(g.IO.MousePos));
  bool typing = ImGui::TempInputIsActive(id);
  if (!typing) {
    const bool clicked = hov && ImGui::IsMouseClicked(0, ImGuiInputFlags_None, id);
    const bool make = clicked || g.NavActivateId == id;
    if (clicked) ImGui::SetKeyOwner(ImGuiKey_MouseLeft, id);
    if (make && ((clicked && (g.IO.KeyCtrl || onValue)) || (g.NavActivateId == id && (g.NavActivateFlags & ImGuiActivateFlags_PreferInput)))) typing = true;
    if (make) memcpy(&g.ActiveIdValueOnActivation, v, ImGui::DataTypeGetInfo(type)->Size);
    if (make && !typing) {
      ImGui::SetActiveID(id, window);
      ImGui::SetFocusID(id, window);
      ImGui::FocusWindow(window);
      g.ActiveIdUsingNavDirMask |= (1 << ImGuiDir_Left) | (1 << ImGuiDir_Right);
    }
  }
  if (typing) {
    const bool clamp = (flags & ImGuiSliderFlags_ClampOnInput) != 0;
    ImRect field = bb;
    if (named) field = ImRect(ImVec2(std::max(bb.Min.x, bb.Max.x - Em(120.0f)), bb.Min.y), ImVec2(bb.Max.x, bb.Min.y + fh));
    return ImGui::TempInputScalar(field, id, id_, type, v, fmt, clamp ? lo : nullptr, clamp ? hi : nullptr);
  }

  ImRect grab;
  const bool changed = ImGui::SliderBehavior(track, id, type, v, lo, hi, fmt, flags, &grab);
  if (changed) {
    ImGui::MarkItemEdited(id);
    valEnd = val + ImGui::DataTypeFormatString(val, sizeof(val), type, v, fmt);
  }
  const bool active = g.ActiveId == id;
  // Where in its range the grab is: whole-number sliders have a wide one.
  const float gw = grab.GetWidth(), room = track.GetWidth() - 4.0f - gw;
  const float t = room > 0.0f ? ImClamp((grab.Min.x - track.Min.x - 2.0f) / room, 0.0f, 1.0f) : 0.0f;

  ImDrawList* dl = window->DrawList;
  if (inside) {
    const float r = g.Style.FrameRounding;
    dl->AddRectFilled(bb.Min, bb.Max, ImGui::GetColorU32(active ? ImGuiCol_FrameBgActive : hov ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), r);
    if (t > 0.0f) {
      dl->PushClipRect(bb.Min, ImVec2(bb.Min.x + bb.GetWidth() * t, bb.Max.y), true);
      dl->AddRectFilled(bb.Min, bb.Max, Faint(active || hov ? 0.22f : 0.16f), r);
      dl->PopClipRect();
    }
    ImGui::RenderTextClipped(bb.Min, bb.Max, val, valEnd, nullptr, ImVec2(0.5f, 0.5f));
    return changed;
  }
  const bool lit = active || (hov && !onValue);
  const float cy = std::floor(named ? track.Min.y + Em(9.0f) : bb.GetCenter().y) + 0.5f, half = Em(2.0f), kr = Em(lit ? 7.5f : 6.5f);
  const float x = track.Min.x + Em(6.5f) + (track.GetWidth() - Em(13.0f)) * t;
  dl->AddRectFilled(ImVec2(track.Min.x, cy - half), ImVec2(track.Max.x, cy + half), Faint(0.13f), half);
  dl->AddRectFilled(ImVec2(track.Min.x, cy - half), ImVec2(x, cy + half), Faint(lit ? 0.95f : 0.72f), half);
  dl->AddCircleFilled(ImVec2(x, cy + Em(0.8f)), kr + Em(0.8f), ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.30f)), 28);
  dl->AddCircleFilled(ImVec2(x, cy), kr, ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, 1.0f)), 28);
  const ImVec2 ts = ImGui::CalcTextSize(val, valEnd);
  const float vx = named ? bb.Max.x - ts.x : std::max(bb.Max.x - ts.x, track.Max.x + Em(8.0f));
  dl->PushClipRect(bb.Min, bb.Max, true);
  dl->AddText(ImVec2(std::floor(vx), named ? textY : p.y + g.Style.FramePadding.y), ImGui::GetColorU32(active || onValue ? ImGuiCol_Text : ImGuiCol_TextDisabled), val, valEnd);
  dl->PopClipRect();
  return changed;
}
}

PropSpacing::PropSpacing() {
  const bool m = Modern();
  const ImVec4 field = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, m ? ImVec2(std::floor(Em(10.0f)), std::floor(Em(10.0f))) : ImVec2(std::floor(Em(14.0f)), std::floor(Em(12.0f))));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(std::floor(Em(8.0f)), std::floor(Em(8.0f))));
  if (!m) return;
  // Fields are holes in the card with a thin edge; buttons stand on it.
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::floor(Em(10.0f)), std::floor(Em(6.0f))));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Em(8.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
  vars = 5;
  ImGui::PushStyleColor(ImGuiCol_FrameBg, field);
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImLerp(field, ImGui::GetStyleColorVec4(ImGuiCol_Text), 0.03f));
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, field);
  ImVec4 on = ImGui::GetStyleColorVec4(ImGuiCol_Text); on.w = 0.13f;                               // the chosen row of a list
  ImGui::PushStyleColor(ImGuiCol_Header, on);
  cols = 4;
}
PropSpacing::~PropSpacing() { ImGui::PopStyleVar(vars); if (cols) ImGui::PopStyleColor(cols); }

void PropLabel(const char* label) {
  AfterNote();
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  const char* end = ImGui::FindRenderedTextEnd(label);
  const ImVec2 start = w->DC.CursorPos;
  const float after = start.x + ImGui::CalcTextSize(label, end).x + Em(12.0f);
  if (RowRight() - after >= Em(110.0f)) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label, end);
    ImGui::SameLine();
    ImGui::SetCursorScreenPos(ImVec2(std::floor(std::max(ControlX(), after)), ImGui::GetCursorScreenPos().y));
    gRow = { w, ImGui::GetFrameCount(), start, w->DC.CursorPos, start.y + ImGui::GetStyle().FramePadding.y };
    ImGui::SetNextItemWidth(-FLT_MIN);
  } else {
    PropLabelAbove(label);
  }
}

void PropLabelAbove(const char* label) {
  AfterNote();
  if (Modern() && !CardTop()) Gap(4.0f);
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  const ImVec2 start = w->DC.CursorPos;
  ImGui::TextUnformatted(label, ImGui::FindRenderedTextEnd(label));
  Gap(Modern() ? -1.0f : -3.0f);                               // closer to its control than to the row before
  gRow = { w, ImGui::GetFrameCount(), start, w->DC.CursorPos, start.y };
  ImGui::SetNextItemWidth(-FLT_MIN);
}

bool PropSection(const char* title, ImGuiTreeNodeFlags flags) {
  if (!Modern()) { if (!AtTop()) Gap(4.0f); return ImGui::CollapsingHeader(title, flags); }
  PropEnd();
  CardBegin();
  const float y = ImGui::GetCursorPosY();
  const bool open = Fold(title, flags, true, 36.0f, CardPad());
  ImGui::SetCursorPosY(y + std::floor(Em(36.0f)));
  if (open && CardOpen()) { CardLine(); Gap(9.0f); gCard.top = ImGui::GetCurrentWindow()->DC.CursorPos.y; }
  else PropEnd();
  return open;
}

bool PropSub(const char* title, ImGuiTreeNodeFlags flags) {
  if (!Modern()) return ImGui::CollapsingHeader(title, flags);
  if (CardTop()) Gap(-5.0f);
  else { Gap(2.0f); CardLine(); Gap(4.0f); }
  return Fold(title, flags, false, 28.0f, Em(6.0f));
}

void PropCard() {
  if (!Modern()) return;
  PropEnd();
  CardBegin();
  Gap(9.0f);
  gCard.top = ImGui::GetCurrentWindow()->DC.CursorPos.y;
}

void PropEnd() {
  if (!CardOpen()) { gCard.w = nullptr; return; }
  ImGuiWindow* w = gCard.w;
  const bool bare = w->DC.CursorPos.y <= gCard.y0 + std::floor(Em(36.0f)) + 1.0f;                // a heading alone
  const float bottom = std::floor(bare ? gCard.y0 + std::floor(Em(36.0f)) : w->DC.CursorPos.y - ImGui::GetStyle().ItemSpacing.y + Em(11.0f));
  const float mid = gCard.y0 + gCard.drawn * 0.5f, by = bottom - gCard.y0 - gCard.drawn;
  for (int i = gCard.v0; i < gCard.v1; ++i) if (w->DrawList->VtxBuffer[i].pos.y > mid) w->DrawList->VtxBuffer[i].pos.y += by;
  gCard.w = nullptr;
  ImGui::Unindent(CardPad());
  w->WorkRect.Max.x = gCard.right;
  w->ContentRegionRect.Max.x = gCard.content;
  ImGui::SetCursorScreenPos(ImVec2(w->DC.CursorPos.x, bottom));
  ImGui::Dummy(ImVec2(w->WorkRect.GetWidth(), 0.0f));          // the window's content ends where the card does
}

void PropDivider() {
  if (Modern()) { PropEnd(); return; }
  ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
}

static void Heading(const char* text, float px, ImGuiCol col, bool bold) {
  SizedFont f(px);
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const char* end = ImGui::FindRenderedTextEnd(text);
  ImGui::Dummy(ImVec2(ImGui::CalcTextSize(text, end).x, ImGui::GetFontSize()));
  if (bold) BoldText(ImGui::GetWindowDrawList(), p, ImGui::GetColorU32(col), text, end);
  else      ImGui::GetWindowDrawList()->AddText(p, ImGui::GetColorU32(col), text, end);
}

void PropTitle(const char* text) {
  if (!Modern()) { ImGui::SeparatorText(text); return; }
  PropEnd();
  if (!AtTop()) Gap(6.0f);
  ImGui::Indent(Em(2.0f)); Heading(text, 12.5f, ImGuiCol_TextDisabled, false); ImGui::Unindent(Em(2.0f));
  CardBegin();
  Gap(9.0f);
  gCard.top = ImGui::GetCurrentWindow()->DC.CursorPos.y;
}

void PropHeading(const char* text) {
  if (!Modern()) { ImGui::SeparatorText(text); return; }
  if (!CardTop()) Gap(6.0f);
  Heading(text, 12.5f, ImGuiCol_TextDisabled, false);
}

void PropName(const char* name, ImVec4 terminal) {
  if (!Modern()) { ImGui::TextColored(terminal, "%s", name); ImGui::Separator(); return; }
  Gap(2.0f);
  ImGui::Indent(Em(2.0f)); Heading(name, 17.0f, ImGuiCol_Text, true); ImGui::Unindent(Em(2.0f));
  Gap(2.0f);
}

void PropNote(const char* fmt, ...) {
  char buf[1024];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  for (char* c = buf; *c; ++c) if (*c == '\n') *c = ' ';      // broken by hand for one width; wrapped for this one
  if (!Modern() || gNoteEnd.y != ImGui::GetCurrentWindow()->DC.CursorPos.y) Gap(-3.0f);
  SizedFont f(12.0f);
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextUnformatted(buf);
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
  gNoteEnd = ImGui::GetCurrentWindow()->DC.CursorPos;
}

void PropRight(float width) {
  const ImGuiWindow* w = ImGui::GetCurrentWindow();
  if (Modern()) ImGui::SetCursorScreenPos(ImVec2(std::floor(std::max(w->DC.CursorPos.x, w->WorkRect.Max.x - width)), w->DC.CursorPos.y));
}
float PropChipWidth(const char* label) { return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f; }

bool PropCheckbox(const char* label, bool* v) {
  if (Modern()) return SwitchRow(label, v);
  if (Named(label)) PropLabel(label);
  return ImGui::Checkbox(Hidden(label).c_str(), v);
}

bool PropChip(const char* label, bool* v) {
  if (!Modern()) return ImGui::Checkbox(label, v);
  ImVec4 on = ImGui::GetStyleColorVec4(ImGuiCol_Text); on.w = 0.16f;
  ImGui::PushStyleColor(ImGuiCol_Button, *v ? on : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(*v ? ImGuiCol_Text : ImGuiCol_TextDisabled));
  const bool hit = ImGui::Button(label);
  ImGui::PopStyleColor(2);
  if (hit) *v = !*v;
  return hit;
}

namespace ui {
bool Checkbox(const char* label, bool* v) { return PropCheckbox(label, v); }

bool SliderFloat(const char* label, float* v, float lo, float hi, const char* fmt, ImGuiSliderFlags flags) {
  if (Named(label)) PropLabel(label);
  const std::string id = Hidden(label);
  return Modern() ? Slider(id.c_str(), ImGuiDataType_Float, v, &lo, &hi, fmt, flags, false) : ImGui::SliderFloat(id.c_str(), v, lo, hi, fmt, flags);
}
bool SliderInt(const char* label, int* v, int lo, int hi, const char* fmt, ImGuiSliderFlags flags) {
  if (Named(label)) PropLabel(label);
  const std::string id = Hidden(label);
  return Modern() ? Slider(id.c_str(), ImGuiDataType_S32, v, &lo, &hi, fmt, flags, false) : ImGui::SliderInt(id.c_str(), v, lo, hi, fmt, flags);
}
// Three thin tracks do not fit side by side: one row each, under the name.
bool SliderFloat3(const char* label, float v[3], float lo, float hi, const char* fmt, ImGuiSliderFlags flags) {
  if (Named(label)) PropLabelAbove(label);
  const std::string id = Hidden(label);
  if (!Modern()) return ImGui::SliderFloat3(id.c_str(), v, lo, hi, fmt, flags);
  static const char* kAxis[3] = { "X", "Y", "Z" };
  bool changed = false;
  ImGui::BeginGroup();
  ImGui::PushID(id.c_str());
  for (int i = 0; i < 3; ++i) changed |= SliderFloat(kAxis[i], v + i, lo, hi, fmt, flags);
  ImGui::PopID();
  ImGui::EndGroup();
  return changed;
}
bool SliderFill(const char* id, float* v, float lo, float hi, const char* fmt, ImGuiSliderFlags flags) {
  return Modern() ? Slider(id, ImGuiDataType_Float, v, &lo, &hi, fmt, flags, true) : ImGui::SliderFloat(id, v, lo, hi, fmt, flags);
}
bool DragFloat(const char* label, float* v, float speed, float lo, float hi, const char* fmt, ImGuiSliderFlags flags) {
  if (Named(label)) PropLabel(label);
  return ImGui::DragFloat(Hidden(label).c_str(), v, speed, lo, hi, fmt, flags);
}
bool DragFloat3(const char* label, float v[3], float speed, float lo, float hi, const char* fmt, ImGuiSliderFlags flags) {
  if (Named(label)) PropLabelAbove(label);
  return ImGui::DragFloat3(Hidden(label).c_str(), v, speed, lo, hi, fmt, flags);
}
bool DragInt(const char* label, int* v, float speed, int lo, int hi, const char* fmt, ImGuiSliderFlags flags) {
  if (Named(label)) PropLabel(label);
  return ImGui::DragInt(Hidden(label).c_str(), v, speed, lo, hi, fmt, flags);
}

namespace {
struct FieldLook {                                             // a text field: deeper and rounder than the rest
  explicit FieldLook(bool tall) {
    if (!Modern()) return;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Em(12.0f), Em(tall ? 10.0f : 8.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Em(tall ? 12.0f : 10.0f));
  }
  ~FieldLook() {
    if (!Modern()) return;
    if (ImGui::IsItemActive()) ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), Faint(0.45f), ImGui::GetStyle().FrameRounding);
    ImGui::PopStyleVar(2);
  }
};
// Where a control that wants the whole row goes: under its name.
void WholeRow(const char* label) {
  if (Named(label)) PropLabel(label);
  if (Modern() && NamedRow()) { UnderName(); ImGui::SetNextItemWidth(-FLT_MIN); }
}
}
bool InputText(const char* label, char* buf, size_t size, ImGuiInputTextFlags flags) {
  WholeRow(label);
  FieldLook look(false);
  return ImGui::InputText(Hidden(label).c_str(), buf, size, flags);
}
bool InputTextWithHint(const char* label, const char* hint, char* buf, size_t size, ImGuiInputTextFlags flags) {
  WholeRow(label);
  FieldLook look(false);
  return ImGui::InputTextWithHint(Hidden(label).c_str(), hint, buf, size, flags);
}
bool InputTextMultiline(const char* label, char* buf, size_t size, ImVec2 dim) {
  WholeRow(label);
  FieldLook look(true);
  return ImGui::InputTextMultiline(Hidden(label).c_str(), buf, size, dim, Modern() ? ImGuiInputTextFlags_WordWrap : 0);
}

bool Segments(const char* id, int* v, const char* const items[], int count) {
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  if (w->SkipItems) return false;
  const float in = std::floor(Em(3.0f)), h = std::floor(Em(32.0f)), all = ImGui::CalcItemWidth(), each = (all - in * 2.0f) / (float)count;
  const ImVec2 p = ImVec2(std::floor(w->DC.CursorPos.x), std::floor(w->DC.CursorPos.y));
  ImDrawList* dl = w->DrawList;
  dl->AddRectFilled(p, ImVec2(p.x + all, p.y + h), ImGui::GetColorU32(ImGuiCol_WindowBg), Em(10.0f));
  dl->AddRect(p, ImVec2(p.x + all, p.y + h), ImGui::GetColorU32(ImGuiCol_Border), Em(10.0f));
  bool changed = false;
  ImGui::BeginGroup();
  ImGui::PushID(id);
  for (int i = 0; i < count; ++i) {
    const ImVec2 a(std::floor(p.x + in + each * (float)i), p.y + in), b(std::floor(p.x + in + each * (float)(i + 1)), p.y + h - in);
    ImGui::SetCursorScreenPos(ImVec2(a.x, p.y));
    ImGui::PushID(i);
    if (ImGui::InvisibleButton("##seg", ImVec2(b.x - a.x, h)) && *v != i) { *v = i; changed = true; ImGui::MarkItemEdited(ImGui::GetItemID()); }
    const bool hov = ImGui::IsItemHovered(), on = *v == i;
    ImGui::PopID();
    if (on) {
      dl->AddRectFilled(a, b, Faint(0.13f), Em(7.5f));
      dl->AddRect(a, b, Faint(0.12f), Em(7.5f));
    }
    const char* end = ImGui::FindRenderedTextEnd(items[i]);
    const ImVec2 ts = ImGui::CalcTextSize(items[i], end);
    dl->AddText(ImVec2(std::floor((a.x + b.x - ts.x) * 0.5f), std::floor(p.y + (h - ts.y) * 0.5f)), ImGui::GetColorU32(on || hov ? ImGuiCol_Text : ImGuiCol_TextDisabled), items[i], end);
  }
  ImGui::PopID();
  ImGui::EndGroup();
  return changed;
}

static char gFind[64];                                         // typed in the open menu's search field
static bool gFinding = false;                                  // the menu being drawn has one
bool BeginCombo(const char* label, const char* preview, bool search) {
  if (Named(label)) PropLabel(label);
  const std::string id = Hidden(label);
  gFinding = search;
  if (!Modern()) return ImGui::BeginCombo(id.c_str(), preview);
  const bool skip = ImGui::GetCurrentWindow()->SkipItems, row = NamedRow() && gRow.ctl.x > gRow.start.x;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::CalcItemWidth(), h = ImGui::GetFrameHeight(), pad = std::floor(row ? Em(9.0f) : ImGui::GetStyle().FramePadding.x);
  ImGui::SetNextItemWidth(w);
  const ImVec4 none(0.0f, 0.0f, 0.0f, 0.0f);
  ImGui::PushStyleColor(ImGuiCol_PopupBg, ImLerp(ImGui::GetStyleColorVec4(ImGuiCol_PopupBg), ImGui::GetStyleColorVec4(ImGuiCol_Text), 0.035f));
  ImGui::PushStyleColor(ImGuiCol_FrameBg, row ? none : ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, row ? none : ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, row ? 0.0f : ImGui::GetStyle().FrameBorderSize);
  ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, Em(12.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Em(6.0f), Em(6.0f)));
  const bool open = ImGui::BeginCombo(id.c_str(), "", ImGuiComboFlags_NoArrowButton | ImGuiComboFlags_HeightLarge);
  ImGui::PopStyleVar(3);
  ImGui::PopStyleColor(3);
  if (!skip) {
    // On a row: the value at the right, in a box of its own size. Alone: a field.
    const float right = p.x + w, ax = std::floor(row ? right - pad - Em(4.0f) : right - h * 0.55f), x1 = ax - Em(12.0f), y = p.y + ImGui::GetStyle().FramePadding.y;
    const ImVec2 ts = ImGui::CalcTextSize(preview);
    const float x0 = std::floor(row ? std::max(p.x + pad, x1 - ts.x) : p.x + pad);
    if (row) dl->AddRectFilled(ImVec2(x0 - pad, p.y), ImVec2(right, p.y + h), Faint(open || ImGui::IsItemHovered() ? 0.11f : 0.055f), ImGui::GetStyle().FrameRounding);
    ImGui::RenderTextEllipsis(dl, ImVec2(x0, y), ImVec2(x1, y + ts.y), x1, preview, nullptr, &ts);
    Chevron(dl, ImVec2(ax, std::floor(p.y + h * 0.5f)), true, ImGui::GetColorU32(ImGuiCol_TextDisabled));
  }
  if (open) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, Em(2.0f)));
    if (search) {
      if (ImGui::IsWindowAppearing()) { gFind[0] = '\0'; ImGui::SetKeyboardFocusHere(); }
      ImGui::PushStyleColor(ImGuiCol_FrameBg, none);
      ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
      ImGui::SetNextItemWidth(-FLT_MIN);
      ImGui::InputTextWithHint("##find", "Search...", gFind, sizeof(gFind));
      ImGui::PopStyleVar();
      ImGui::PopStyleColor();
      ImGui::Separator();
      Gap(2.0f);
    }
  }
  return open;
}
bool Option(const char* label, bool selected) {
  if (!Modern()) return ImGui::Selectable(label, selected);
  const char* end = ImGui::FindRenderedTextEnd(label);
  if (gFinding && gFind[0] && !ImStristr(label, end, gFind, nullptr)) return false;
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  const ImVec2 p = w->DC.CursorPos, ts = ImGui::CalcTextSize(label, end);
  const float h = std::floor(Em(28.0f)), wide = std::max(ImGui::GetContentRegionAvail().x, ts.x + Em(44.0f));
  const bool hit = ImGui::InvisibleButton(label, ImVec2(wide, h));
  const bool hov = ImGui::IsItemHovered();
  if (hov) w->DrawList->AddRectFilled(p, ImVec2(p.x + wide, p.y + h), Faint(0.09f), Em(7.0f));
  w->DrawList->AddText(ImVec2(p.x + Em(9.0f), std::floor(p.y + (h - ts.y) * 0.5f)), ImGui::GetColorU32(ImGuiCol_Text), label, end);
  if (selected) {
    const float s = Em(11.0f);
    ImGui::RenderCheckMark(w->DrawList, ImVec2(std::floor(p.x + wide - Em(9.0f) - s), std::floor(p.y + (h - s) * 0.5f)), ImGui::GetColorU32(ImGuiCol_CheckMark), s);
    if (ImGui::IsWindowAppearing()) ImGui::SetScrollHereY(0.5f);
  }
  if (hit) ImGui::CloseCurrentPopup();
  return hit;
}
void EndCombo() {
  if (Modern()) ImGui::PopStyleVar();
  ImGui::EndCombo();
}
bool Combo(const char* label, int* v, const char* (*getter)(void*, int), void* data, int count) {
  // A few short ones are shown side by side, so choosing is one click.
  if (Modern() && count >= 2 && count <= 4) {
    const char* items[4];
    float widest = 0.0f;
    for (int i = 0; i < count; ++i) { items[i] = getter(data, i); widest = std::max(widest, ImGui::CalcTextSize(items[i], nullptr, true).x); }
    const ImGuiWindow* w = ImGui::GetCurrentWindow();
    if ((w->WorkRect.Max.x - w->DC.CursorPos.x - Em(6.0f)) / (float)count >= widest + Em(14.0f) ||
        (NamedRow() && (w->WorkRect.Max.x - gRow.start.x - Em(6.0f)) / (float)count >= widest + Em(14.0f))) {
      WholeRow(label);
      return Segments(Hidden(label).c_str(), v, items, count);
    }
  }
  const char* preview = *v >= 0 && *v < count ? getter(data, *v) : "";
  if (!BeginCombo(label, preview)) return false;
  bool changed = false;
  for (int i = 0; i < count; ++i) {
    ImGui::PushID(i);
    const bool sel = i == *v;
    if (Option(getter(data, i), sel) && !sel) { *v = i; changed = true; }
    ImGui::PopID();
  }
  EndCombo();
  if (changed) ImGui::MarkItemEdited(ImGui::GetItemID());
  return changed;
}
bool Combo(const char* label, int* v, const char* const items[], int count) {
  return Combo(label, v, [](void* d, int i) -> const char* { return ((const char* const*)d)[i]; }, (void*)items, count);
}
}
