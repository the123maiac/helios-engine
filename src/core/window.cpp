#include "core/window.hpp"
#include "core/log.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace helios {
namespace {

void glfwErrorCallback(int error, const char* desc) {
    HELIOS_ERROR("GLFW", "Error {}: {}", error, desc ? desc : "unknown");
}

int mapKeyName(const std::string& raw) {
    std::string k;
    k.reserve(raw.size());
    for (char c : raw) k.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));

    if (k.size() == 1) {
        const char ch = k[0];
        if (ch >= 'a' && ch <= 'z') return GLFW_KEY_A + (ch - 'a');
        if (ch >= '0' && ch <= '9') return GLFW_KEY_0 + (ch - '0');
    }
    if (k == "space") return GLFW_KEY_SPACE;
    if (k == "shift" || k == "lshift") return GLFW_KEY_LEFT_SHIFT;
    if (k == "rshift") return GLFW_KEY_RIGHT_SHIFT;
    if (k == "ctrl" || k == "lctrl") return GLFW_KEY_LEFT_CONTROL;
    if (k == "alt" || k == "lalt") return GLFW_KEY_LEFT_ALT;
    if (k == "esc" || k == "escape") return GLFW_KEY_ESCAPE;
    if (k == "enter" || k == "return") return GLFW_KEY_ENTER;
    if (k == "tab") return GLFW_KEY_TAB;
    if (k == "up") return GLFW_KEY_UP;
    if (k == "down") return GLFW_KEY_DOWN;
    if (k == "left") return GLFW_KEY_LEFT;
    if (k == "right") return GLFW_KEY_RIGHT;
    if (k == "f1") return GLFW_KEY_F1;
    if (k == "f2") return GLFW_KEY_F2;
    if (k == "f3") return GLFW_KEY_F3;
    if (k == "f4") return GLFW_KEY_F4;
    if (k == "f5") return GLFW_KEY_F5;
    if (k == "f6") return GLFW_KEY_F6;
    if (k == "f7") return GLFW_KEY_F7;
    if (k == "f8") return GLFW_KEY_F8;
    if (k == "f9") return GLFW_KEY_F9;
    if (k == "f10") return GLFW_KEY_F10;
    if (k == "f11") return GLFW_KEY_F11;
    if (k == "backspace") return GLFW_KEY_BACKSPACE;
    return GLFW_KEY_UNKNOWN;
}

} // namespace

Window::~Window() {
    shutdown();
}

bool Window::init(const std::string& title, uint32_t width, uint32_t height, bool exactSize) {
    glfwSetErrorCallback(glfwErrorCallback);
    if (!glfwInit()) {
        HELIOS_ERROR("Window", "Failed to initialize GLFW");
        return false;
    }

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_FALSE);

    uint32_t winW = width;
    uint32_t winH = height;
    if (!exactSize) {
        if (GLFWmonitor* mon = glfwGetPrimaryMonitor()) {
            int wx = 0, wy = 0, ww = 0, wh = 0;
            glfwGetMonitorWorkarea(mon, &wx, &wy, &ww, &wh);
            if (ww > 0 && wh > 0) {
                if (winW > static_cast<uint32_t>(ww - 40) || winH > static_cast<uint32_t>(wh - 60)) {
                    winW = std::min(winW, static_cast<uint32_t>(std::max(1280, ww - 40)));
                    winH = std::min(winH, static_cast<uint32_t>(std::max(720, wh - 60)));
                }
            }
        }
    }

    window_ = glfwCreateWindow(static_cast<int>(winW), static_cast<int>(winH), title.c_str(), nullptr, nullptr);
    if (!window_) {
        HELIOS_ERROR("Window", "Failed to create GLFW window ({}x{})", winW, winH);
        glfwTerminate();
        return false;
    }

    glfwSetWindowUserPointer(window_, this);
    glfwSetFramebufferSizeCallback(window_, framebufferSizeCallback);
    glfwSetCursorPosCallback(window_, cursorPosCallback);
    glfwSetScrollCallback(window_, scrollCallback);
    glfwSetDropCallback(window_, dropCallback);
    glfwSetKeyCallback(window_, keyCallback);
    glfwSetMouseButtonCallback(window_, mouseButtonCallback);

    int fbw = 0, fbh = 0;
    glfwGetFramebufferSize(window_, &fbw, &fbh);
    fbWidth_ = static_cast<uint32_t>(std::max(0, fbw));
    fbHeight_ = static_cast<uint32_t>(std::max(0, fbh));
    savedWidth_ = static_cast<int>(fbWidth_);
    savedHeight_ = static_cast<int>(fbHeight_);

    if (glfwRawMouseMotionSupported()) {
        glfwSetInputMode(window_, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);
    }

    HELIOS_INFO("Window", "Created '{}' ({}x{})", title, fbWidth_, fbHeight_);
    return true;
}

void Window::shutdown() {
    if (window_) {
        glfwDestroyWindow(window_);
        window_ = nullptr;
        glfwTerminate();
    }
}

void Window::pollEvents() {
    std::memset(keysPressed_, 0, sizeof(keysPressed_));
    std::memset(mousePressed_, 0, sizeof(mousePressed_));
    glfwPollEvents();
}

bool Window::shouldClose() const {
    return !window_ || glfwWindowShouldClose(window_) != 0;
}

void Window::requestClose() {
    if (window_) glfwSetWindowShouldClose(window_, GLFW_TRUE);
}

bool Window::wasResized() {
    return resized_;
}

void Window::clearResized() {
    resized_ = false;
}

void Window::setCursorLocked(bool locked) {
    if (!window_ || cursorLocked_ == locked) return;
    cursorLocked_ = locked;
    glfwSetInputMode(window_, GLFW_CURSOR, locked ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
    firstCursor_ = true;
    mouseDelta_ = glm::vec2(0.0f);
}

void Window::toggleFullscreen() {
    if (!window_) return;
    if (!fullscreen_) {
        glfwGetWindowPos(window_, &savedPosX_, &savedPosY_);
        glfwGetWindowSize(window_, &savedWidth_, &savedHeight_);
        GLFWmonitor* mon = glfwGetPrimaryMonitor();
        if (mon) {
            const GLFWvidmode* mode = glfwGetVideoMode(mon);
            if (mode) {
                glfwSetWindowMonitor(window_, mon, 0, 0, mode->width, mode->height, mode->refreshRate);
                fullscreen_ = true;
            }
        }
    } else {
        glfwSetWindowMonitor(window_, nullptr, savedPosX_, savedPosY_, savedWidth_, savedHeight_, 0);
        fullscreen_ = false;
    }
}

bool Window::isKeyDown(int glfwKey) const {
    return window_ && glfwKey >= 0 && glfwKey <= GLFW_KEY_LAST &&
           glfwGetKey(window_, glfwKey) == GLFW_PRESS;
}

bool Window::wasKeyPressed(int glfwKey) const {
    return glfwKey >= 0 && glfwKey < 512 && keysPressed_[glfwKey];
}

bool Window::isKeyNameDown(const std::string& keyName) const {
    const int key = mapKeyName(keyName);
    return key != GLFW_KEY_UNKNOWN && isKeyDown(key);
}

bool Window::wasKeyNamePressed(const std::string& keyName) const {
    const int key = mapKeyName(keyName);
    return key != GLFW_KEY_UNKNOWN && wasKeyPressed(key);
}

bool Window::isMouseButtonDown(int button) const {
    return window_ && button >= 0 && button <= GLFW_MOUSE_BUTTON_LAST &&
           glfwGetMouseButton(window_, button) == GLFW_PRESS;
}

bool Window::wasMouseButtonPressed(int button) const {
    return button >= 0 && button < 16 && mousePressed_[button];
}

glm::vec2 Window::consumeMouseDelta() {
    const glm::vec2 d = mouseDelta_;
    mouseDelta_ = glm::vec2(0.0f);
    return d;
}

float Window::consumeScrollDelta() {
    const float s = scrollDelta_;
    scrollDelta_ = 0.0f;
    return s;
}

std::vector<std::string> Window::consumeDroppedFiles() {
    std::vector<std::string> out;
    out.swap(droppedFiles_);
    return out;
}

void Window::setTitle(const std::string& title) {
    if (window_) glfwSetWindowTitle(window_, title.c_str());
}

std::vector<const char*> Window::getRequiredVulkanExtensions() const {
    uint32_t count = 0;
    const char** exts = glfwGetRequiredInstanceExtensions(&count);
    std::vector<const char*> out;
    if (exts && count > 0) {
        out.assign(exts, exts + count);
    }
    return out;
}

void Window::framebufferSizeCallback(GLFWwindow* win, int w, int h) {
    auto* self = static_cast<Window*>(glfwGetWindowUserPointer(win));
    if (!self) return;
    self->fbWidth_ = static_cast<uint32_t>(std::max(0, w));
    self->fbHeight_ = static_cast<uint32_t>(std::max(0, h));
    self->resized_ = true;
}

void Window::cursorPosCallback(GLFWwindow* win, double x, double y) {
    auto* self = static_cast<Window*>(glfwGetWindowUserPointer(win));
    if (!self) return;
    const glm::vec2 pos(static_cast<float>(x), static_cast<float>(y));
    if (self->firstCursor_) {
        self->cursorPos_ = pos;
        self->firstCursor_ = false;
        return;
    }
    self->mouseDelta_ += (pos - self->cursorPos_);
    self->cursorPos_ = pos;
}

void Window::scrollCallback(GLFWwindow* win, double, double yoff) {
    auto* self = static_cast<Window*>(glfwGetWindowUserPointer(win));
    if (!self) return;
    self->scrollDelta_ += static_cast<float>(yoff);
}

void Window::dropCallback(GLFWwindow* win, int count, const char** paths) {
    auto* self = static_cast<Window*>(glfwGetWindowUserPointer(win));
    if (!self || !paths) return;
    for (int i = 0; i < count; ++i) {
        if (paths[i]) self->droppedFiles_.emplace_back(paths[i]);
    }
}

void Window::keyCallback(GLFWwindow* win, int key, int, int action, int) {
    auto* self = static_cast<Window*>(glfwGetWindowUserPointer(win));
    if (!self) return;
    if (action == GLFW_PRESS && key >= 0 && key < 512) {
        self->keysPressed_[key] = true;
    }
}

void Window::mouseButtonCallback(GLFWwindow* win, int button, int action, int) {
    auto* self = static_cast<Window*>(glfwGetWindowUserPointer(win));
    if (!self) return;
    if (action == GLFW_PRESS && button >= 0 && button < 16) {
        self->mousePressed_[button] = true;
    }
}

} // namespace helios
