// Common SDL3 application entry, compiled into each engine target on
// desktop/Android/Emscripten with NIMBUS_ADAPTER_FN naming its EngineAdapter
// accessor. iOS uses run_engine() from the UIKit shell instead.
#define SDL_MAIN_USE_CALLBACKS
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_events.h>

#include "platform/PlatformHost.h"

#if !defined(NIMBUS_ADAPTER_FN)
#error "NIMBUS_ADAPTER_FN must name the EngineAdapter accessor"
#endif

extern "C" const nimbus::platform::EngineAdapter* NIMBUS_ADAPTER_FN();
extern "C" SDL_AppResult nimbus_sdl_app_init(const nimbus::platform::EngineAdapter*,
                                             void**, int, char**);
extern "C" SDL_AppResult nimbus_sdl_app_event(void*, SDL_Event*);
extern "C" SDL_AppResult nimbus_sdl_app_iterate(void*);
extern "C" void nimbus_sdl_app_quit(void*, SDL_AppResult);

extern "C" SDL_AppResult SDL_AppInit(void** appstate, int argc, char** argv) {
    return nimbus_sdl_app_init(NIMBUS_ADAPTER_FN(), appstate, argc, argv);
}
extern "C" SDL_AppResult SDL_AppEvent(void* appstate, SDL_Event* event) {
    return nimbus_sdl_app_event(appstate, event);
}
extern "C" SDL_AppResult SDL_AppIterate(void* appstate) {
    return nimbus_sdl_app_iterate(appstate);
}
extern "C" void SDL_AppQuit(void* appstate, SDL_AppResult result) {
    nimbus_sdl_app_quit(appstate, result);
}
