#pragma once
#include "Scene/Components.h"
#include <GLFW/glfw3.h>

class CameraController
{
public:
enum class Mode { FPS, Orbit };

struct KeyMappings
{
int moveLeft = GLFW_KEY_A;
int moveRight = GLFW_KEY_D;
int moveForward = GLFW_KEY_W;
int moveBackward = GLFW_KEY_S;
int moveUp = GLFW_KEY_E;
int moveDown = GLFW_KEY_Q;
int sprint = GLFW_KEY_LEFT_SHIFT;
};

// WASD movement is always active in FPS mode. Hold RMB to look around,
// hold MMB to orbit around the current focus point.
void processPCInput(GLFWwindow* window, float dt, TransformComponent& cameraTransform);
void processAndroidTouchInput(float dt, TransformComponent& cameraTransform) {}
void onScroll(double xoffset, double yoffset);
void registerCallbacks(GLFWwindow* window);

void setMode(Mode m);
Mode getMode() const { return mode; }
void setFocusPoint(const glm::vec3& point) { focusPoint = point; }

// F2-c: the origin rebase moves the whole scene, so the smoothing state
// (which caches absolute positions) has to move with it.
void offsetWorldPosition(const glm::vec3& delta);

// 决策 142：判据机位。每帧绕世界 Y 轴转「pixels 个屏幕像素」对应的角度。
// 用旋转而不是平移：旋转造成的屏幕位移与深度无关，「1 像素/帧」对远近几何同时成立；
// 平移做不到这件事（近处动得多、远处动得少），那样的「1 像素/帧」只是某一个深度的。
void setPanPixelsPerFrame(float pixels, const glm::mat4& projection, int viewportHeight);
float panPixelsPerFrameValue() const { return panPixelsPerFrame; }

// 编辑器用它来屏蔽相机输入。
//
// 为什么需要：这个控制器直接用 glfwGetKey / glfwGetMouseButton 读输入，
// 完全不知道 ImGui 正在捕获键盘鼠标。不加这个开关的话，在编辑器的
// 输入框里打字（比如资产过滤框里敲 "wasd"）相机会跟着跑。
bool inputEnabled = true;

// 决策 260（修正三）：外部（运行模式 / 枪战）自己管理鼠标捕获（GLFW_CURSOR_DISABLED）。
// 为 true 时本控制器只复位自己的拖动状态，绝不调用 glfwSetInputMode 改光标模式 ——
// 否则玩家按住右键瞄准时它会把右键当成"环视拖动"，松开右键又把光标改回 NORMAL，鼠标就冒出来了。
bool externalCursorControl = false;

float moveSpeed = 5.0f;
float sprintMultiplier = 3.0f;
float lookSensitivity = 0.01f;
float orbitSpeed = 2.0f;
float scrollSpeed = 10.0f;
bool smoothEnabled = true;
float smoothFactor = 10.0f;
float minDistance = 0.5f;
float maxDistance = 500.0f;
KeyMappings keys{};

private:
void applyExternalTransformEdits(const TransformComponent& cameraTransform);

Mode mode = Mode::FPS;

float yaw = 0.0f;
float pitch = 0.0f;
float distance = 5.0f;
glm::vec3 focusPoint{ 0.0f, 0.0f, 0.0f };
glm::vec3 smoothPosition{ 0.0f, 0.0f, -5.0f };
float smoothYaw = 0.0f;
float smoothPitch = 0.0f;

// Used to distinguish changes made by this controller from edits made in
// the ImGui camera panel. External edits are adopted instead of being
// overwritten by stale smoothing state.
glm::vec3 lastAppliedPosition{ 0.0f };
float lastAppliedYaw = 0.0f;
float lastAppliedPitch = 0.0f;
bool hasAppliedState = false;

// 决策 142：匀速摇镜（判据机位）。0 表示不作动。
float panPixelsPerFrame = 0.0f;
float panFovRadians = 0.0f;
int panViewportHeight = 0;

double lastMouseX = 0.0;
double lastMouseY = 0.0;
bool firstMouse = true;
bool cursorCaptured = false;
};
