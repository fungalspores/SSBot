// Minimal test: SDL2 + IMG_Load from SD card
#include <switch.h>
#include <stdio.h>
#include <SDL.h>
#include <SDL_image.h>

#define JOY_PLUS 10

int main(int argc, char *argv[]) {
    socketInitializeDefault();

    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER);
    IMG_Init(IMG_INIT_PNG | IMG_INIT_JPG);

    SDL_Window *win = SDL_CreateWindow("test", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                        1280, 720, SDL_WINDOW_SHOWN);
    if (!win) goto exit;
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!ren) { SDL_DestroyWindow(win); goto exit; }

    SDL_InitSubSystem(SDL_INIT_JOYSTICK);
    SDL_JoystickEventState(SDL_ENABLE);
    SDL_JoystickOpen(0);

    // Load one image from SD
    SDL_Surface *img = IMG_Load("sdmc:/switch/screenshots/test.png");
    SDL_Texture *tex = NULL;
    if (img) {
        tex = SDL_CreateTextureFromSurface(ren, img);
        SDL_FreeSurface(img);
    }

    int exit_req = 0;
    SDL_Event ev;
    while (!exit_req && appletMainLoop()) {
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_JOYBUTTONDOWN && ev.jbutton.which == 0 && ev.jbutton.button == JOY_PLUS)
                exit_req = 1;
        }
        SDL_SetRenderDrawColor(ren, 18, 18, 28, 255);
        SDL_RenderClear(ren);
        if (tex) SDL_RenderCopy(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);
        SDL_Delay(16);
    }

    if (tex) SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    IMG_Quit();
    SDL_Quit();
exit:
    socketExit();
    return 0;
}
