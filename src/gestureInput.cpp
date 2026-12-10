#include "gestureInput.h"

#if defined(__linux__)
#define GLFW_EXPOSE_NATIVE_WAYLAND
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <wayland-client.h>
extern "C" {
#include "wl/pointer-gestures-unstable-v1-client-protocol.h"
}
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {
// Wayland: the compositor's pointer-gestures protocol. Everything here lives on
// its own event queue, so the window library's own objects are never touched:
// it reads the socket, and this only hands out what landed in this queue.
wl_display*                   gDisplay  = nullptr;
wl_event_queue*               gQueue    = nullptr;
wl_seat*                      gSeat     = nullptr;
wl_pointer*                   gPointer  = nullptr;
zwp_pointer_gestures_v1*      gGestures = nullptr;
zwp_pointer_gesture_pinch_v1* gPinch    = nullptr;
double                        gTwist    = 0.0;      // radians not yet taken
double                        gZoom     = 0.0;      // doublings not yet taken
double                        gScale    = 1.0;      // the pinch's scale at its last event (it is absolute per gesture)

void pinchBegin(void*, zwp_pointer_gesture_pinch_v1*, uint32_t, uint32_t, wl_surface*, uint32_t) { gScale = 1.0; }
void pinchUpdate(void*, zwp_pointer_gesture_pinch_v1*, uint32_t, wl_fixed_t, wl_fixed_t, wl_fixed_t scale, wl_fixed_t rotation) {
  const double sc = wl_fixed_to_double(scale);
  if (sc > 1e-3 && gScale > 1e-3) { gZoom += std::log2(sc / gScale); gScale = sc; }
  gTwist += wl_fixed_to_double(rotation) * 3.14159265358979323846 / 180.0;
}
void pinchEnd(void*, zwp_pointer_gesture_pinch_v1*, uint32_t, uint32_t, int32_t) {}
const zwp_pointer_gesture_pinch_v1_listener kPinch = { pinchBegin, pinchUpdate, pinchEnd };

void tryPinch() {
  if (gPinch || !gPointer || !gGestures) return;
  gPinch = zwp_pointer_gestures_v1_get_pinch_gesture(gGestures, gPointer);
  zwp_pointer_gesture_pinch_v1_add_listener(gPinch, &kPinch, nullptr);
}

void seatCaps(void*, wl_seat* seat, uint32_t caps) {
  if ((caps & WL_SEAT_CAPABILITY_POINTER) && !gPointer) { gPointer = wl_seat_get_pointer(seat); tryPinch(); }
}
void seatName(void*, wl_seat*, const char*) {}
const wl_seat_listener kSeat = { seatCaps, seatName };

void regGlobal(void*, wl_registry* reg, uint32_t name, const char* iface, uint32_t version) {
  if (!gSeat && std::strcmp(iface, wl_seat_interface.name) == 0) {
    gSeat = (wl_seat*)wl_registry_bind(reg, name, &wl_seat_interface, std::min(version, 5u));
    wl_seat_add_listener(gSeat, &kSeat, nullptr);
  } else if (!gGestures && std::strcmp(iface, zwp_pointer_gestures_v1_interface.name) == 0) {
    gGestures = (zwp_pointer_gestures_v1*)wl_registry_bind(reg, name, &zwp_pointer_gestures_v1_interface, 1);
    tryPinch();
  }
}
void regGone(void*, wl_registry*, uint32_t) {}
const wl_registry_listener kRegistry = { regGlobal, regGone };
}

namespace gesture {
void Init(GLFWwindow*) {
  if (glfwGetPlatform() != GLFW_PLATFORM_WAYLAND) return;      // X11: no backend yet
  gDisplay = glfwGetWaylandDisplay();
  if (!gDisplay) return;
  gQueue = wl_display_create_queue(gDisplay);
  wl_display* wrapped = (wl_display*)wl_proxy_create_wrapper(gDisplay);
  wl_proxy_set_queue((wl_proxy*)wrapped, gQueue);
  wl_registry* reg = wl_display_get_registry(wrapped);
  wl_proxy_wrapper_destroy(wrapped);
  wl_registry_add_listener(reg, &kRegistry, nullptr);
  wl_display_roundtrip_queue(gDisplay, gQueue);      // the globals
  wl_display_roundtrip_queue(gDisplay, gQueue);      // the seat's capabilities
  std::fprintf(stderr, "[gesture] trackpad twist: %s\n",
               gPinch ? "on" : gGestures ? "no pointer" : "this compositor does not offer pointer gestures");
}
float TakeRotation() {
  if (!gDisplay || !gQueue) return 0.0f;
  wl_display_dispatch_queue_pending(gDisplay, gQueue);
  const float r = (float)gTwist;
  gTwist = 0.0;
  return r;
}
float TakeZoom() {
  if (!gDisplay || !gQueue) return 0.0f;
  wl_display_dispatch_queue_pending(gDisplay, gQueue);
  const float z = (float)gZoom;
  gZoom = 0.0;
  return z;
}
}

#else
namespace gesture {
void  Init(GLFWwindow*) {}
float TakeRotation() { return 0.0f; }
float TakeZoom() { return 0.0f; }
}
#endif
