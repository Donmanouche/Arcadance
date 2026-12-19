#pragma once

#include <filesystem>
#include <memory>

struct SDL_Window;

// A file dragged out of the window into another application (a DAW): the
// system's drag and drop, which SDL only receives. Wayland (wl_data_device)
// and X11 (XDND); elsewhere, or without them, begin() says no.
class ExternalDrag {
public:
    explicit ExternalDrag(SDL_Window* window);
    ~ExternalDrag();
    ExternalDrag(const ExternalDrag&) = delete;
    ExternalDrag& operator=(const ExternalDrag&) = delete;

    // While the mouse button that started a drag is still held: `file` dragged
    // on from there. False when the system cannot.
    bool begin(const std::filesystem::path& file);
    // Every frame: the drag's messages. True while it goes on.
    bool poll();
    bool active() const;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};
