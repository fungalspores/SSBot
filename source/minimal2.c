// Absolute minimal SDL2 test — no IMG_Load, just rects
#include <switch.h>
#include <SDL.h>
#define JOY_PLUS 10

int main(int argc, char *argv[]) {
    socketInitializeDefault();
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER);
    SDL_Window *win = SDL_CreateWindow("rects", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720, SDL_WINDOW_SHOWN);
    if (!win) goto e;
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!ren) { SDL_DestroyWindow(win); goto e; }
    SDL_InitSubSystem(SDL_INIT_JOYSTICK);
    SDL_JoystickEventState(SDL_ENABLE);
    SDL_JoystickOpen(0);
    int er = 0, x = 0; SDL_Event ev;
    while (!er && appletMainLoop()) {
        while (SDL_PollEvent(&ev))
            if (ev.type == SDL_JOYBUTTONDOWN && ev.jbutton.which == 0 && ev.jbutton.button == JOY_PLUS) er = 1;
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255); SDL_RenderClear(ren);
        SDL_SetRenderDrawColor(ren, 255, 0, 0, 255);
        SDL_Rect r = {x, 0, 64, 64}; SDL_RenderFillRect(ren, &r);
        SDL_SetRenderDrawColor(ren, 0, 255, 0, 255);
        r.x = x + 64; SDL_RenderFillRect(ren, &r);
        SDL_SetRenderDrawColor(ren, 0, 0, 255, 255);
        r.x = x + 128; SDL_RenderFillRect(ren, &r);
        SDL_RenderPresent(ren);
        x++; if (x > 1216) x = 0;
        SDL_Delay(16);
    }
    SDL_DestroyRenderer(ren); SDL_DestroyWindow(win);
    SDL_Quit();
e:  socketExit(); return 0;
}
