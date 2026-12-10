#pragma once
// Trackpad gestures the window library does not report. One backend per
// platform behind this; where there is none, it reports nothing.
struct GLFWwindow;
namespace gesture {
void  Init(GLFWwindow* window);
// The two-finger twist since the last call, radians, clockwise positive.
float TakeRotation();
}
