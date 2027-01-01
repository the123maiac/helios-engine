#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

struct GLFWwindow;

namespace helios {

class Window {
public:
    Window() = default;
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    bool init(const std::string& title, uint32_t width, uint32_t height, bool exactSize = false);
    void shutdown();

    void pollEvents();
    bool shouldClose() const;
    void requestClose();

    uint32_t width() const { return fbWidth_; }
    uint32_t height() const { return fbHeight_; }
    bool isMinimized() const { return fbWidth_ == 0 || fbHeight_ == 0; }
    bool wasResized();
    void clearResized();

    void setCursorLocked(bool locked);
    bool isCursorLocked() const { return cursorLocked_; }

    void toggleFullscreen();
    bool isFullscreen() const { return fullscreen_; }

    bool isKeyDown(int glfwKey) const;
    bool wasKeyPressed(int glfwKey) const;
    bool isKeyNameDown(const std::string& keyName) const;
    bool wasKeyNamePressed(const std::string& keyName) const;

    bool isMouseButtonDown(int button) const;
    bool wasMouseButtonPressed(int button) const;

    glm::vec2 cursorPos() const { return cursorPos_; }
    glm::vec2 consumeMouseDelta();
    float consumeScrollDelta();
    std::vector<std::string> consumeDroppedFiles();

    void setTitle(const std::string& title);
    GLFWwindow* nativeHandle() const { return window_; }

    std::vector<const char*> getRequiredVulkanExtensions() const;

private:
    static void framebufferSizeCallback(GLFWwindow* win, int w, int h);
    static void cursorPosCallback(GLFWwindow* win, double x, double y);
    static void scrollCallback(GLFWwindow* win, double xoff, double yoff);
    static void dropCallback(GLFWwindow* win, int count, const char** paths);
    static void keyCallback(GLFWwindow* win, int key, int scancode, int action, int mods);
    static void mouseButtonCallback(GLFWwindow* win, int button, int action, int mods);

    GLFWwindow* window_ = nullptr;
    uint32_t fbWidth_ = 1600;
    uint32_t fbHeight_ = 900;
    bool resized_ = false;
    bool cursorLocked_ = false;
    bool fullscreen_ = false;

    int savedPosX_ = 100;
    int savedPosY_ = 100;
    int savedWidth_ = 1600;
    int savedHeight_ = 900;

    bool firstCursor_ = true;
    glm::vec2 cursorPos_{0.0f};
    glm::vec2 mouseDelta_{0.0f};
    float scrollDelta_ = 0.0f;

    std::vector<std::string> droppedFiles_;
    bool keysPressed_[512]{};
    bool mousePressed_[16]{};
};

} // namespace helios
