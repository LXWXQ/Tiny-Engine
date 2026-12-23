#include "CameraController.h"
#include <algorithm>
#include <cmath>
#include <glm/gtc/constants.hpp>

namespace
{
constexpr float kMaxDeltaTime = 0.1f;
constexpr float kPositionEpsilonSq = 1.0e-8f;
constexpr float kRotationEpsilon = 1.0e-5f;

// This camera's projection expects view-space +Z to be in front of the
// camera. The camera's world-space forward is therefore +w, not -w.
glm::vec3 cameraForward(float yaw, float pitch)
{
const float cosPitch = std::cos(pitch);
return glm::vec3{
std::sin(yaw) * cosPitch,
-std::sin(pitch),
std::cos(yaw) * cosPitch
};
}
}

void CameraController::setMode(Mode m)
{
if (mode != m)
firstMouse = true;
mode = m;
}

void CameraController::applyExternalTransformEdits(const TransformComponent& cameraTransform)
{
if (!hasAppliedState)
{
smoothPosition = cameraTransform.getTranslation();
yaw = smoothYaw = cameraTransform.getEuler().y;
pitch = smoothPitch = glm::clamp(cameraTransform.getEuler().x,
-glm::half_pi<float>() + 0.01f, glm::half_pi<float>() - 0.01f);
focusPoint = smoothPosition + cameraForward(smoothYaw, smoothPitch) * distance;
hasAppliedState = true;
return;
}

const glm::vec3 positionDelta = cameraTransform.getTranslation() - lastAppliedPosition;
const bool positionEdited = glm::dot(positionDelta, positionDelta) > kPositionEpsilonSq;
const bool yawEdited = std::abs(cameraTransform.getEuler().y - lastAppliedYaw) > kRotationEpsilon;
const bool pitchEdited = std::abs(cameraTransform.getEuler().x - lastAppliedPitch) > kRotationEpsilon;

// The ImGui camera panel may edit the transform between frames. Adopt
// those values so the controller does not snap the camera back to stale
// internal state.
if (positionEdited)
smoothPosition = cameraTransform.getTranslation();
if (yawEdited)
yaw = smoothYaw = cameraTransform.getEuler().y;
if (pitchEdited)
pitch = smoothPitch = glm::clamp(cameraTransform.getEuler().x,
-glm::half_pi<float>() + 0.01f, glm::half_pi<float>() - 0.01f);

if (positionEdited || yawEdited || pitchEdited)
focusPoint = smoothPosition + cameraForward(smoothYaw, smoothPitch) * distance;
}

void CameraController::setPanPixelsPerFrame(float pixels, const glm::mat4& projection, int viewportHeight)
{
panPixelsPerFrame = pixels;
// 透视投影的 P[1][1] = 1 / tan(fovy / 2)；取绝对值兼容 Vulkan 的 Y 翻转。
const float p11 = std::abs(projection[1][1]);
panFovRadians = (p11 > 1e-6f) ? 2.0f * std::atan(1.0f / p11) : 0.0f;
panViewportHeight = (viewportHeight > 0) ? viewportHeight : 0;
}

void CameraController::processPCInput(GLFWwindow* window, float dt, TransformComponent& cameraTransform)
{
applyExternalTransformEdits(cameraTransform);

// 输入被禁用时（鼠标在面板上 / 正在输入文字 / 正在拖 gizmo）：
// 只做"把当前内部状态写回 transform"，不读任何键鼠。
// 直接 return 是不行的 —— 那样相机会停在上一帧的平滑中间值上。
if (!inputEnabled)
{
if (cursorCaptured)
{
if (!externalCursorControl)
glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
cursorCaptured = false;
}
firstMouse = true;

cameraTransform.setTranslation(smoothPosition);
cameraTransform.setEuler({ smoothPitch, smoothYaw, 0.0f });
lastAppliedPosition = cameraTransform.getTranslation();
lastAppliedYaw = cameraTransform.getEuler().y;
lastAppliedPitch = cameraTransform.getEuler().x;
return;
}

const bool rightPressed = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
const bool middlePressed = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_MIDDLE) == GLFW_PRESS;
const bool lookDragging = rightPressed || middlePressed;

if (rightPressed)
setMode(Mode::FPS);
else if (middlePressed)
setMode(Mode::Orbit);

if (lookDragging != cursorCaptured && !externalCursorControl)
{
glfwSetInputMode(window, GLFW_CURSOR,
lookDragging ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
cursorCaptured = lookDragging;
firstMouse = true;
}

if (lookDragging)
{
double mouseX = 0.0;
double mouseY = 0.0;
glfwGetCursorPos(window, &mouseX, &mouseY);

if (firstMouse)
{
lastMouseX = mouseX;
lastMouseY = mouseY;
firstMouse = false;
}

const float dx = static_cast<float>(mouseX - lastMouseX);
const float dy = static_cast<float>(mouseY - lastMouseY);
lastMouseX = mouseX;
lastMouseY = mouseY;

const float sensitivity = (mode == Mode::FPS) ? lookSensitivity : lookSensitivity * 0.5f;
yaw += dx * sensitivity;
pitch += dy * sensitivity;
pitch = glm::clamp(pitch, -glm::half_pi<float>() + 0.01f,
glm::half_pi<float>() - 0.01f);
}
else
{
firstMouse = true;
}

// 决策 142：匀速摇镜。按帧推进而不是按秒 —— 「每帧 N 像素」才是判据要的确定位移。
// 单位：yaw 在本控制器和 TransformComponent 里都是弧度（quatFromEuler 走 glm::angleAxis），
// 所以这里直接给弧度，别再过 glm::degrees —— 量出来会大 57 倍（第一版就是这么错的）。
if (panPixelsPerFrame != 0.0f && panFovRadians > 0.0f && panViewportHeight > 0)
{
const float step = panPixelsPerFrame * panFovRadians / static_cast<float>(panViewportHeight);
yaw += step;
smoothYaw += step; // 同时推进平滑值：否则实际旋转会被 smoothFactor 拖慢，帧位移就不等于 N 像素
}

const float frameTime = std::clamp(dt, 0.0f, kMaxDeltaTime);
const float smoothing = smoothEnabled
? 1.0f - std::exp(-std::max(smoothFactor, 0.001f) * frameTime)
: 1.0f;
smoothYaw += (yaw - smoothYaw) * smoothing;
smoothPitch += (pitch - smoothPitch) * smoothing;

if (mode == Mode::FPS)
{
// W/S follow the full view direction (including pitch), so looking up
// and moving forward also moves upward. A/D remain horizontal strafes,
// while Q/E provide explicit world-space vertical movement.
const glm::vec3 forward = cameraForward(smoothYaw, smoothPitch);
const glm::vec3 right{ std::cos(smoothYaw), 0.0f, -std::sin(smoothYaw) };
const glm::vec3 worldUp{ 0.0f, 1.0f, 0.0f };

glm::vec3 moveDirection{ 0.0f };
if (glfwGetKey(window, keys.moveForward) == GLFW_PRESS)  moveDirection += forward;
if (glfwGetKey(window, keys.moveBackward) == GLFW_PRESS) moveDirection -= forward;
if (glfwGetKey(window, keys.moveRight) == GLFW_PRESS)    moveDirection += right;
if (glfwGetKey(window, keys.moveLeft) == GLFW_PRESS)     moveDirection -= right;
if (glfwGetKey(window, keys.moveUp) == GLFW_PRESS)       moveDirection += worldUp;
if (glfwGetKey(window, keys.moveDown) == GLFW_PRESS)     moveDirection -= worldUp;

float effectiveSpeed = moveSpeed;
if (glfwGetKey(window, keys.sprint) == GLFW_PRESS)
effectiveSpeed *= sprintMultiplier;

// Normalizing the combined direction prevents diagonal movement from
// being faster than cardinal movement.
if (glm::dot(moveDirection, moveDirection) > 0.0001f)
smoothPosition += glm::normalize(moveDirection) * effectiveSpeed * frameTime;

focusPoint = smoothPosition + cameraForward(smoothYaw, smoothPitch) * distance;
}
else
{
smoothPosition = focusPoint - cameraForward(smoothYaw, smoothPitch) * distance;
}

// Write back the actually rendered state. The next frame can then tell
// controller updates apart from external edits.
cameraTransform.setTranslation(smoothPosition);
cameraTransform.setEuler({ smoothPitch, smoothYaw, 0.0f });
lastAppliedPosition = cameraTransform.getTranslation();
lastAppliedYaw = cameraTransform.getEuler().y;
lastAppliedPitch = cameraTransform.getEuler().x;
}

void CameraController::offsetWorldPosition(const glm::vec3& delta)
{
smoothPosition -= delta;
focusPoint -= delta;
lastAppliedPosition -= delta;
}

void CameraController::onScroll(double, double yoffset)
{
if (mode == Mode::Orbit)
{
distance -= static_cast<float>(yoffset) * scrollSpeed * 0.1f;
distance = glm::clamp(distance, minDistance, maxDistance);
}
else
{
moveSpeed += static_cast<float>(yoffset) * 2.0f;
moveSpeed = glm::clamp(moveSpeed, 0.5f, 50.0f);
}
}

static CameraController* s_activeController = nullptr;

static void scrollCallback(GLFWwindow*, double x, double y)
{
if (s_activeController)
s_activeController->onScroll(x, y);
}

void CameraController::registerCallbacks(GLFWwindow* window)
{
s_activeController = this;
glfwSetScrollCallback(window, scrollCallback);
}
