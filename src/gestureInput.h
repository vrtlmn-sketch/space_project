#pragma once
// Trackpad gestures the window library does not report. One backend per
// platform behind this; where there is none, it reports nothing.
struct GLFWwindow;
namespace gesture {
void  Init(GLFWwindow* window);
// The two-finger twist since the last call, radians, clockwise positive.
float TakeRotation();
// The two-finger pinch since the last call, in doublings: +1 = the fingers
// spread to twice as far apart, -1 = closed to half.
float TakeZoom();
}
