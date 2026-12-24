// SDL3 + SDL3_ttf input-box query (see InputBox.h).
#include "platform/InputBox.h"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace nimbus::platform {

namespace {

constexpr int kWidth = 400;
constexpr int kHeight = 200;

bool is_utf8_cont(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

size_t prev_codepoint(const std::string& s, size_t pos) {
    if (pos == 0) return 0;
    --pos;
    while (pos > 0 && is_utf8_cont(s[pos])) --pos;
    return pos;
}

size_t next_codepoint(const std::string& s, size_t pos) {
    if (pos >= s.size()) return s.size();
    ++pos;
    while (pos < s.size() && is_utf8_cont(s[pos])) ++pos;
    return pos;
}

TTF_Font* open_ui_font(float size) {
    const char* candidates[] = {
        "simhei.ttf",
        "C:/Windows/Fonts/simhei.ttf",
        "C:/Windows/Fonts/msyh.ttc",
        "/System/Library/Fonts/Helvetica.ttc",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    };
    for (const char* path : candidates) {
        if (TTF_Font* f = TTF_OpenFont(path, size)) return f;
    }
    if (const char* base = SDL_GetBasePath()) {
        std::string bundled = std::string(base) + "Res/DroidSansFallback.ttf";
        if (TTF_Font* f = TTF_OpenFont(bundled.c_str(), size)) return f;
    }
    return nullptr;
}

void draw_text(SDL_Renderer* renderer, TTF_Font* font, const std::string& text, float x,
               float y, SDL_Color color, float max_width = 0.0f) {
    if (text.empty()) return;
    SDL_Surface* surface = TTF_RenderText_Blended(font, text.c_str(), text.size(), color);
    if (!surface) return;
    SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, surface);
    if (texture) {
        float w = static_cast<float>(surface->w);
        if (max_width > 0.0f) w = std::min(w, max_width);
        SDL_FRect dst = {x, y, w, static_cast<float>(surface->h)};
        SDL_RenderTexture(renderer, texture, nullptr, &dst);
        SDL_DestroyTexture(texture);
    }
    SDL_DestroySurface(surface);
}

float text_width(TTF_Font* font, const std::string& text) {
    if (!font || text.empty()) return 0.0f;
    int w = 0, h = 0;
    if (!TTF_GetStringSize(font, text.c_str(), text.size(), &w, &h)) return 0.0f;
    return static_cast<float>(w);
}

} // namespace

int show_input_box(std::string& value, const std::string& caption, const std::string& prompt,
                   const std::vector<std::string>& buttons) {
    const std::string title = caption;
    static bool ttf_inited = false;
    if (!ttf_inited) {
        if (!TTF_Init()) {
            SDL_Log("TTF_Init error: %s", SDL_GetError());
            return false;
        }
        ttf_inited = true;
    }

    TTF_Font* font = open_ui_font(16.0f);
    if (!font) return false;

    SDL_Window* window = SDL_CreateWindow(title.c_str(), kWidth, kHeight, 0);
    if (!window) {
        TTF_CloseFont(font);
        return false;
    }
    SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);
    if (!renderer) {
        TTF_CloseFont(font);
        SDL_DestroyWindow(window);
        return false;
    }

    std::string input = value;
    size_t cursor = input.size();
    bool running = true;
    bool accepted = false;
    bool show_cursor = true;
    Uint64 blink_at = SDL_GetTicks();
    constexpr Uint64 kBlinkMs = 500;

    const SDL_FRect input_rect = {20.0f, 60.0f, static_cast<float>(kWidth - 40), 40.0f};
    const SDL_FRect ok_rect = {kWidth / 2.0f - 100.0f, kHeight - 60.0f, 90.0f, 40.0f};
    const SDL_FRect cancel_rect = {kWidth / 2.0f + 10.0f, kHeight - 60.0f, 90.0f, 40.0f};
    const SDL_Color black = {0, 0, 0, 255};
    const std::string ok_label = !buttons.empty() ? buttons[0] : "OK";
    const std::string cancel_label = buttons.size() > 1 ? buttons[1] : "Cancel";

    SDL_StartTextInput(window);
    while (running) {
        const Uint64 now = SDL_GetTicks();
        if (now - blink_at > kBlinkMs) {
            show_cursor = !show_cursor;
            blink_at = now;
        }

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) {
                running = false;
            } else if (ev.type == SDL_EVENT_KEY_DOWN) {
                switch (ev.key.key) {
                    case SDLK_RETURN:
                    case SDLK_KP_ENTER:
                        accepted = true;
                        running = false;
                        break;
                    case SDLK_ESCAPE:
                        running = false;
                        break;
                    case SDLK_BACKSPACE:
                        if (cursor > 0 && !input.empty()) {
                            const size_t prev = prev_codepoint(input, cursor);
                            input.erase(prev, cursor - prev);
                            cursor = prev;
                            show_cursor = true;
                            blink_at = now;
                        }
                        break;
                    case SDLK_DELETE:
                        if (cursor < input.size()) {
                            const size_t next = next_codepoint(input, cursor);
                            input.erase(cursor, next - cursor);
                            show_cursor = true;
                            blink_at = now;
                        }
                        break;
                    case SDLK_LEFT:
                        cursor = prev_codepoint(input, cursor);
                        show_cursor = true;
                        blink_at = now;
                        break;
                    case SDLK_RIGHT:
                        cursor = next_codepoint(input, cursor);
                        show_cursor = true;
                        blink_at = now;
                        break;
                    case SDLK_HOME:
                        cursor = 0;
                        show_cursor = true;
                        blink_at = now;
                        break;
                    case SDLK_END:
                        cursor = input.size();
                        show_cursor = true;
                        blink_at = now;
                        break;
                    default:
                        break;
                }
            } else if (ev.type == SDL_EVENT_TEXT_INPUT) {
                const char* txt = ev.text.text;
                if (txt && *txt) {
                    input.insert(cursor, txt);
                    cursor += std::strlen(txt);
                    show_cursor = true;
                    blink_at = now;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                const float x = ev.button.x;
                const float y = ev.button.y;
                if (x >= ok_rect.x && x < ok_rect.x + ok_rect.w && y >= ok_rect.y &&
                    y < ok_rect.y + ok_rect.h) {
                    accepted = true;
                    running = false;
                } else if (x >= cancel_rect.x && x < cancel_rect.x + cancel_rect.w &&
                           y >= cancel_rect.y && y < cancel_rect.y + cancel_rect.h) {
                    running = false;
                } else if (x >= input_rect.x && x < input_rect.x + input_rect.w &&
                           y >= input_rect.y && y < input_rect.y + input_rect.h) {
                    const float click_x = x - input_rect.x - 5.0f;
                    cursor = 0;
                    size_t i = 0;
                    while (i < input.size()) {
                        const size_t next = next_codepoint(input, i);
                        const float w = text_width(font, input.substr(0, next));
                        if (click_x <= w) break;
                        i = next;
                    }
                    cursor = i;
                    show_cursor = true;
                    blink_at = now;
                }
            }
        }

        SDL_SetRenderDrawColor(renderer, 240, 240, 240, 255);
        SDL_RenderClear(renderer);

        draw_text(renderer, font, prompt, 20.0f, 20.0f, black);

        SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
        SDL_RenderFillRect(renderer, &input_rect);
        SDL_SetRenderDrawColor(renderer, 100, 100, 100, 255);
        SDL_RenderRect(renderer, &input_rect);

        const float text_y = input_rect.y + 10.0f;
        draw_text(renderer, font, input, input_rect.x + 5.0f, text_y, black,
                  input_rect.w - 10.0f);
        if (show_cursor) {
            const float cursor_x =
                input_rect.x + 5.0f + text_width(font, input.substr(0, cursor));
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_FRect cursor_rect = {cursor_x, input_rect.y + 5.0f, 2.0f, input_rect.h - 10.0f};
            SDL_RenderFillRect(renderer, &cursor_rect);
        }

        float mouse_x = 0.0f, mouse_y = 0.0f;
        SDL_GetMouseState(&mouse_x, &mouse_y);
        const bool ok_hover = mouse_x >= ok_rect.x && mouse_x < ok_rect.x + ok_rect.w &&
                              mouse_y >= ok_rect.y && mouse_y < ok_rect.y + ok_rect.h;
        const bool cancel_hover =
            mouse_x >= cancel_rect.x && mouse_x < cancel_rect.x + cancel_rect.w &&
            mouse_y >= cancel_rect.y && mouse_y < cancel_rect.y + cancel_rect.h;

        SDL_SetRenderDrawColor(renderer, ok_hover ? 120 : 100, ok_hover ? 220 : 200,
                               ok_hover ? 120 : 100, 255);
        SDL_RenderFillRect(renderer, &ok_rect);
        SDL_SetRenderDrawColor(renderer, cancel_hover ? 220 : 200, cancel_hover ? 120 : 100,
                               cancel_hover ? 120 : 100, 255);
        SDL_RenderFillRect(renderer, &cancel_rect);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderRect(renderer, &ok_rect);
        SDL_RenderRect(renderer, &cancel_rect);

        draw_text(renderer, font, ok_label,
                  ok_rect.x + (ok_rect.w - text_width(font, ok_label)) / 2.0f,
                  ok_rect.y + ok_rect.h / 2.0f - 8.0f, black);
        draw_text(renderer, font, cancel_label,
                  cancel_rect.x + (cancel_rect.w - text_width(font, cancel_label)) / 2.0f,
                  cancel_rect.y + cancel_rect.h / 2.0f - 8.0f, black);

        SDL_RenderPresent(renderer);
        SDL_Delay(16);
    }

    SDL_StopTextInput(window);
    if (accepted) value = input;
    TTF_CloseFont(font);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    return accepted ? 0 : 1;
}

bool input_query(const std::string& title, const std::string& prompt, std::string& value) {
    return show_input_box(value, title, prompt, {"OK", "Cancel"}) == 0;
}

} // namespace nimbus::platform
