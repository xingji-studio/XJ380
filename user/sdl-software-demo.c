#include <SDL.h>

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

enum {
    WINDOW_WIDTH  = 640,
    WINDOW_HEIGHT = 400,
    BOX_SIZE      = 48,
};

static int fill_rect(SDL_Surface *surface, const SDL_Rect *rect, Uint8 red, Uint8 green, Uint8 blue)
{
    Uint32 color = SDL_MapRGB(surface->format, red, green, blue);
    return SDL_FillRect(surface, rect, color);
}

static int draw_frame(SDL_Window *window, Uint32 elapsed_ms)
{
    SDL_Surface *surface = SDL_GetWindowSurface(window);
    if (surface == NULL) {
        return -1;
    }

    if (fill_rect(surface, NULL, 28, 32, 40) != 0) {
        return -1;
    }

    SDL_Rect header = {0, 0, surface->w, surface->h / 4};
    SDL_Rect panel  = {surface->w / 12, surface->h / 3, surface->w / 3, surface->h / 2};
    if (fill_rect(surface, &header, 42, 121, 132) != 0 || fill_rect(surface, &panel, 232, 237, 223) != 0) {
        return -1;
    }

    int travel = surface->w - BOX_SIZE;
    int x      = travel > 0 ? (int)((elapsed_ms / 4U) % (Uint32)travel) : 0;
    SDL_Rect box = {x, surface->h - BOX_SIZE - 20, BOX_SIZE, BOX_SIZE};
    if (fill_rect(surface, &box, 236, 168, 47) != 0) {
        return -1;
    }

    return SDL_UpdateWindowSurface(window);
}

int main(int argc, char **argv)
{
    bool smoke_test = argc == 2 && strcmp(argv[1], "--smoke-test") == 0;

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "sdl-software-demo: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window *window = SDL_CreateWindow("XJ380 SDL2 software rendering",
                                          SDL_WINDOWPOS_CENTERED,
                                          SDL_WINDOWPOS_CENTERED,
                                          WINDOW_WIDTH,
                                          WINDOW_HEIGHT,
                                          SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    if (window == NULL) {
        fprintf(stderr, "sdl-software-demo: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    const char *video_driver = SDL_GetCurrentVideoDriver();
    fprintf(stderr, "sdl-software-demo: video driver: %s\n", video_driver == NULL ? "unknown" : video_driver);

    bool running = true;
    bool failed  = false;
    int frame_count = 0;
    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT ||
                (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE)) {
                running = false;
            }
        }

        if (draw_frame(window, SDL_GetTicks()) != 0) {
            fprintf(stderr, "sdl-software-demo: software redraw failed: %s\n", SDL_GetError());
            failed = true;
            break;
        }
        SDL_Delay(16);

        if (smoke_test && ++frame_count == 3) {
            running = false;
        }
    }

    SDL_DestroyWindow(window);
    SDL_Quit();
    return failed ? 1 : 0;
}
