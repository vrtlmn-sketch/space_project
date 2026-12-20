#pragma once

#include "imgui.h"

// Settings rows, the same in every panel: the name at the left, the control in
// one column that ends at the panel's right edge. A name too long for its side
// pushes its own control along, or goes above it when there is no room left.
//
//   PropLabel("Exposure");  ui::SliderFloat("##exp", ...);
//   ui::SliderFloat("Exposure", ...);               // the same row
//
// The modern themes (gUiFlatSections, set by ApplyTheme) put every section on a
// card of its own. There, what needs room takes the whole row under its name: a
// slider (its value at the right, above the track), a text field, a choice of a
// few (side by side). The terminal themes keep ImGui's own controls.
extern bool gUiFlatSections;

// Room round and between the rows. Make one BEFORE the window's Begin and let it
// go out of scope after its End.
struct PropSpacing { PropSpacing(); ~PropSpacing(); int vars = 2, cols = 0; };

void PropLabel(const char* label);
void PropLabelAbove(const char* label);                        // for what needs the whole width
bool PropSection(const char* title, ImGuiTreeNodeFlags flags = 0);
bool PropSub(const char* title, ImGuiTreeNodeFlags flags = 0);  // a section inside a section
void PropTitle(const char* text);                              // a section that does not fold
void PropCard();                                               // a card with no title
void PropEnd();                                                // what follows is on no card; also before the window's End
void PropDivider();                                            // PropEnd, or a line across in the terminal themes
void PropName(const char* name, ImVec4 terminal);              // what the panel is about, at its top
void PropHeading(const char* text);                            // a group of rows inside a section
void PropNote(const char* fmt, ...) IM_FMTARGS(1);             // small dim text under a row; wraps by itself
bool PropCheckbox(const char* label, bool* v);
bool PropChip(const char* label, bool* v);                     // one of several in a line
void PropRight(float width);                                   // the next control, this wide, ends at the row's right end
float PropChipWidth(const char* label);

// ImGui's widgets as rows. A visible name becomes the row's label; "##id" is the
// control alone, for after a PropLabel.
namespace ui {
bool Checkbox(const char* label, bool* v);
bool SliderFloat(const char* label, float* v, float lo, float hi, const char* fmt = "%.3f", ImGuiSliderFlags flags = 0);
bool SliderInt(const char* label, int* v, int lo, int hi, const char* fmt = "%d", ImGuiSliderFlags flags = 0);
bool SliderFloat3(const char* label, float v[3], float lo, float hi, const char* fmt = "%.3f", ImGuiSliderFlags flags = 0);
bool SliderFill(const char* id, float* v, float lo, float hi, const char* fmt, ImGuiSliderFlags flags = 0);   // its text inside it
bool DragFloat(const char* label, float* v, float speed = 1.0f, float lo = 0.0f, float hi = 0.0f, const char* fmt = "%.3f", ImGuiSliderFlags flags = 0);
bool DragFloat3(const char* label, float v[3], float speed = 1.0f, float lo = 0.0f, float hi = 0.0f, const char* fmt = "%.3f", ImGuiSliderFlags flags = 0);
bool DragInt(const char* label, int* v, float speed = 1.0f, int lo = 0, int hi = 0, const char* fmt = "%d", ImGuiSliderFlags flags = 0);
bool InputText(const char* label, char* buf, size_t size, ImGuiInputTextFlags flags = 0);
bool InputTextWithHint(const char* label, const char* hint, char* buf, size_t size, ImGuiInputTextFlags flags = 0);
bool InputTextMultiline(const char* label, char* buf, size_t size, ImVec2 dim);
bool Segments(const char* id, int* v, const char* const items[], int count);      // a few choices side by side
bool BeginCombo(const char* label, const char* preview, bool search = false);     // with Option and EndCombo, not ImGui's
bool Option(const char* label, bool selected = false);
void EndCombo();
bool Combo(const char* label, int* v, const char* const items[], int count);
bool Combo(const char* label, int* v, const char* (*getter)(void*, int), void* data, int count);
}
