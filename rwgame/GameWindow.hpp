#ifndef GAMEWINDOW_HPP
#define GAMEWINDOW_HPP

#include <SDL_surface.h>
#include <SDL_video.h>

#include <glm/vec2.hpp>
#include <string>
#include <tuple>
#include <SDL.h>

class GameWindow {
    SDL_Window* window = nullptr;
    SDL_Surface* icon = nullptr;
    SDL_GLContext glcontext{nullptr};
public:
    GameWindow() = default;

    void create(const std::string& title, size_t w, size_t h, bool fullscreen);
    void close();

    void showCursor();
    void hideCursor();

    glm::ivec2 getSize() const;

    void swap() const {
#ifndef RW_NO_GL
        SDL_GL_SwapWindow(window);
#endif
    }

    /// Scale an RGB565 frame onto the window (the RW_NO_GL build).
    void present(const uint16_t* pixels, int w, int h);

    bool isOpen() const {
        return !!window;
    }

    std::tuple<SDL_Window *, SDL_GLContext> getSDLContext() {
        return std::make_tuple(window, glcontext);
    }
};

#endif
