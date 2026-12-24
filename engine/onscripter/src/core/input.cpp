/* -*- C++ -*-
 *
 *  input.cpp - engine input queue. Platform/touch translation lives in the
 *  shared host (engine/common/platform); this file receives canonical events.
 *
 *  Copyright (c) 2026 NimbusVN contributors.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "input.h"

#include "platform/PlatformHost.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>

namespace ons {

namespace {

std::mutex g_queue_mutex;
std::deque<InputEvent> g_queue;
std::condition_variable g_queue_cv;

std::mutex g_viewport_mutex;
int g_vp_window_w = 0;
int g_vp_window_h = 0;
int g_vp_logical_w = 0;
int g_vp_logical_h = 0;

void map_window_to_logical(int ww, int wh, int lw, int lh, float wx, float wy,
                           int *lx, int *ly)
{
    if (ww <= 0 || wh <= 0 || lw <= 0 || lh <= 0) {
        *lx = (int)wx;
        *ly = (int)wy;
        return;
    }
    float sx = (float)ww / (float)lw;
    float sy = (float)wh / (float)lh;
    float s = sx < sy ? sx : sy;
    if (s <= 0.0f)
        s = 1.0f;
    float dw = (float)lw * s;
    float dh = (float)lh * s;
    float dx = ((float)ww - dw) * 0.5f;
    float dy = ((float)wh - dh) * 0.5f;
    int x = (int)((wx - dx) / s + 0.5f);
    int y = (int)((wy - dy) / s + 0.5f);
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= lw) x = lw - 1;
    if (y >= lh) y = lh - 1;
    *lx = x;
    *ly = y;
}

void window_to_logical_global(float wx, float wy, int *lx, int *ly)
{
    int ww, wh, lw, lh;
    {
        std::lock_guard<std::mutex> lock(g_viewport_mutex);
        ww = g_vp_window_w;
        wh = g_vp_window_h;
        lw = g_vp_logical_w;
        lh = g_vp_logical_h;
    }
    map_window_to_logical(ww, wh, lw, lh, wx, wy, lx, ly);
}

int32_t map_host_key(nimbus::platform::HostKey key)
{
    using nimbus::platform::HostKey;
    if (key >= HostKey::A && key <= HostKey::Z)
        return KEY_a + ((int32_t)key - (int32_t)HostKey::A);
    if (key >= HostKey::Num1 && key <= HostKey::Num9)
        return KEY_1 + ((int32_t)key - (int32_t)HostKey::Num1);
    if (key == HostKey::Num0) return KEY_0;
    if (key >= HostKey::F1 && key <= HostKey::F12)
        return KEY_F1 + ((int32_t)key - (int32_t)HostKey::F1);
    if (key >= HostKey::F13 && key <= HostKey::F15)
        return KEY_F13 + ((int32_t)key - (int32_t)HostKey::F13);
    if (key >= HostKey::Kp1 && key <= HostKey::Kp9)
        return KEY_KP1 + ((int32_t)key - (int32_t)HostKey::Kp1);
    switch (key) {
        case HostKey::Return: return KEY_RETURN;
        case HostKey::Escape: return KEY_ESCAPE;
        case HostKey::Backspace: return KEY_BACKSPACE;
        case HostKey::Tab: return KEY_TAB;
        case HostKey::Space: return KEY_SPACE;
        case HostKey::Minus: return KEY_MINUS;
        case HostKey::Equals: return KEY_EQUALS;
        case HostKey::Comma: return KEY_COMMA;
        case HostKey::Period: return KEY_PERIOD;
        case HostKey::Slash: return KEY_SLASH;
        case HostKey::Kp0: return KEY_KP0;
        case HostKey::KpPeriod: return KEY_KP_PERIOD;
        case HostKey::KpDivide: return KEY_KP_DIVIDE;
        case HostKey::KpMultiply: return KEY_KP_MULTIPLY;
        case HostKey::KpMinus: return KEY_KP_MINUS;
        case HostKey::KpPlus: return KEY_KP_PLUS;
        case HostKey::KpEnter: return KEY_KP_ENTER;
        case HostKey::KpEquals: return KEY_KP_EQUALS;
        case HostKey::Up: return KEY_UP;
        case HostKey::Down: return KEY_DOWN;
        case HostKey::Right: return KEY_RIGHT;
        case HostKey::Left: return KEY_LEFT;
        case HostKey::Insert: return KEY_INSERT;
        case HostKey::Home: return KEY_HOME;
        case HostKey::End: return KEY_END;
        case HostKey::PageUp: return KEY_PAGEUP;
        case HostKey::PageDown: return KEY_PAGEDOWN;
        case HostKey::Delete: return KEY_DELETE;
        case HostKey::NumLock: return KEY_NUMLOCK;
        case HostKey::CapsLock: return KEY_CAPSLOCK;
        case HostKey::ScrollLock: return KEY_SCROLLOCK;
        case HostKey::LeftShift: return KEY_LSHIFT;
        case HostKey::RightShift: return KEY_RSHIFT;
        case HostKey::LeftCtrl: return KEY_LCTRL;
        case HostKey::RightCtrl: return KEY_RCTRL;
        case HostKey::LeftAlt: return KEY_LALT;
        case HostKey::RightAlt: return KEY_RALT;
        case HostKey::LeftGui: return KEY_LMETA;
        case HostKey::RightGui: return KEY_RMETA;
        case HostKey::Mode: return KEY_MODE;
        case HostKey::Help: return KEY_HELP;
        case HostKey::PrintScreen: return KEY_PRINT;
        case HostKey::SysReq: return KEY_SYSREQ;
        case HostKey::Pause: return KEY_BREAK;
        case HostKey::Menu: return KEY_MENU;
        case HostKey::Power: return KEY_POWER;
        case HostKey::Cancel: return KEY_UNKNOWN;
        default: break;
    }
    return KEY_UNKNOWN;
}

uint16_t ascii_unicode(int32_t sym, uint8_t mod)
{
    if (sym >= 'a' && sym <= 'z') {
        if (mod & nimbus::platform::HostModShift)
            return (uint16_t)(sym - 'a' + 'A');
        return (uint16_t)sym;
    }
    if (sym >= 0x20 && sym < 0x7f) {
        static const char unshifted[] = "0123456789`-=[]\\;',./";
        static const char shifted[] = ")!@#$%^&*(~_+{}|:\"<>?";
        if ((mod & nimbus::platform::HostModShift) && sym < 0x7f) {
            for (int i = 0; unshifted[i]; ++i) {
                if (unshifted[i] == (char)sym)
                    return (uint16_t)shifted[i];
            }
        }
        return (uint16_t)sym;
    }
    return 0;
}

} // namespace

void push_event(const InputEvent &event)
{
    {
        std::lock_guard<std::mutex> lock(g_queue_mutex);
        g_queue.push_back(event);
    }
    g_queue_cv.notify_all();
}

void push_user(int code, int code2, void *data1, void *data2)
{
    InputEvent event;
    event.type = EventType::User;
    event.user.code = code;
    event.user.code2 = code2;
    event.user.data1 = data1;
    event.user.data2 = data2;
    push_event(event);
}

void push_quit()
{
    InputEvent event;
    event.type = EventType::Quit;
    push_event(event);
}

void push_mouse_button(int x, int y, int button, bool down)
{
    InputEvent event;
    event.type = down ? EventType::MouseButtonDown : EventType::MouseButtonUp;
    event.button.x = x;
    event.button.y = y;
    event.button.button = (uint8_t)button;
    event.button.down = down;
    push_event(event);
}

void push_mouse_motion(int x, int y)
{
    InputEvent event;
    event.type = EventType::MouseMotion;
    event.motion.type = EventType::MouseMotion;
    event.motion.x = x;
    event.motion.y = y;
    event.motion.xrel = 0;
    event.motion.yrel = 0;
    event.motion.buttons = 0;
    push_event(event);
}

void push_key(int sym, bool down, uint16_t unicode)
{
    InputEvent event;
    event.type = down ? EventType::KeyDown : EventType::KeyUp;
    event.key.type = event.type;
    event.key.keysym.sym = sym;
    event.key.keysym.scancode = 0;
    event.key.keysym.mod = 0;
    event.key.keysym.unicode = unicode;
    event.key.down = down;
    push_event(event);
}

void push_window_mouse_motion(float wx, float wy)
{
    int x = 0, y = 0;
    window_to_logical_global(wx, wy, &x, &y);
    push_mouse_motion(x, y);
}

void push_window_mouse_button(float wx, float wy, int button, bool down)
{
    int x = 0, y = 0;
    window_to_logical_global(wx, wy, &x, &y);
    push_mouse_button(x, y, button, down);
}

void push_host_event(const nimbus::platform::HostEvent &event)
{
    using nimbus::platform::HostEvent;
    switch (event.type) {
    case HostEvent::Type::KeyDown:
    case HostEvent::Type::KeyUp: {
        const bool down = event.type == HostEvent::Type::KeyDown;
        InputEvent out;
        out.type = down ? EventType::KeyDown : EventType::KeyUp;
        out.key.type = out.type;
        out.key.keysym.sym = map_host_key(event.key);
        out.key.keysym.scancode = (uint8_t)event.key;
        out.key.keysym.mod = event.mods;
        out.key.keysym.unicode = ascii_unicode(out.key.keysym.sym, event.mods);
        out.key.down = down;
        push_event(out);
        break;
    }
    case HostEvent::Type::MouseMove: {
        int x = 0, y = 0;
        window_to_logical_global(event.x, event.y, &x, &y);
        InputEvent out;
        out.type = EventType::MouseMotion;
        out.motion.type = EventType::MouseMotion;
        out.motion.x = x;
        out.motion.y = y;
        out.motion.xrel = (int)event.xrel;
        out.motion.yrel = (int)event.yrel;
        push_event(out);
        break;
    }
    case HostEvent::Type::MouseButtonDown:
    case HostEvent::Type::MouseButtonUp: {
        const bool down = event.type == HostEvent::Type::MouseButtonDown;
        int x = 0, y = 0;
        window_to_logical_global(event.x, event.y, &x, &y);
        push_mouse_button(x, y, event.button, down);
        break;
    }
    case HostEvent::Type::MouseWheel: {
        if (event.wheel_y == 0.0f) break;
        int x = 0, y = 0;
        window_to_logical_global(event.x, event.y, &x, &y);
        const int button = event.wheel_y > 0.0f ? BUTTON_WHEELUP : BUTTON_WHEELDOWN;
        push_mouse_button(x, y, button, true);
        push_mouse_button(x, y, button, false);
        break;
    }
    case HostEvent::Type::Quit: {
        InputEvent out;
        out.type = EventType::Quit;
        push_event(out);
        break;
    }
    case HostEvent::Type::Expose: {
        InputEvent out;
        out.type = EventType::Expose;
        push_event(out);
        break;
    }
    case HostEvent::Type::FocusGained: {
        InputEvent out;
        out.type = EventType::FocusGained;
        out.gain = 1;
        push_event(out);
        break;
    }
    case HostEvent::Type::FocusLost: {
        InputEvent out;
        out.type = EventType::FocusLost;
        push_event(out);
        break;
    }
    case HostEvent::Type::Resize: {
        std::lock_guard<std::mutex> lock(g_viewport_mutex);
        if (event.width > 0) g_vp_window_w = event.width;
        if (event.height > 0) g_vp_window_h = event.height;
        break;
    }
    case HostEvent::Type::Resume:
    case HostEvent::Type::TextInput:
    default:
        break;
    }
}

InputSystem::InputSystem()
    : stash_valid_(false), offscreen_(false), window_w_(0), window_h_(0),
      logical_w_(0), logical_h_(0), initialised_(false)
{
    for (int i = 0; i <= KEY_LAST; ++i)
        keys_[i] = false;
}

InputSystem::~InputSystem()
{
}

bool InputSystem::init()
{
    initialised_ = true;
    return true;
}

void InputSystem::shutdown()
{
    initialised_ = false;
}

void InputSystem::set_viewport(int window_w, int window_h, int logical_w, int logical_h)
{
    window_w_ = window_w;
    window_h_ = window_h;
    logical_w_ = logical_w;
    logical_h_ = logical_h;
    std::lock_guard<std::mutex> lock(g_viewport_mutex);
    g_vp_window_w = window_w;
    g_vp_window_h = window_h;
    g_vp_logical_w = logical_w;
    g_vp_logical_h = logical_h;
}

void InputSystem::map_mouse(float wx, float wy, int *lx, int *ly) const
{
    map_window_to_logical(window_w_, window_h_, logical_w_, logical_h_, wx, wy, lx, ly);
}

bool InputSystem::poll(InputEvent &event)
{
    if (stash_valid_) {
        event = stash_;
        stash_valid_ = false;
        return true;
    }
    std::lock_guard<std::mutex> lock(g_queue_mutex);
    if (g_queue.empty())
        return false;
    event = g_queue.front();
    g_queue.pop_front();
    return true;
}

bool InputSystem::wait(InputEvent &event)
{
    if (poll(event))
        return true;

    /* Pull-based script VM: let the host pump platform events, touch
     * gestures and window lifecycle while we wait for input. */
    nimbus::platform::host_pump();
    if (poll(event))
        return true;

    std::unique_lock<std::mutex> lock(g_queue_mutex);
    if (g_queue.empty())
        g_queue_cv.wait_for(lock, std::chrono::milliseconds(10));
    if (g_queue.empty())
        return false;

    event = g_queue.front();
    g_queue.pop_front();
    return true;
}

bool InputSystem::peek(InputEvent &event)
{
    if (!stash_valid_) {
        std::lock_guard<std::mutex> lock(g_queue_mutex);
        if (g_queue.empty())
            return false;
        stash_ = g_queue.front();
        g_queue.pop_front();
        stash_valid_ = true;
    }
    event = stash_;
    return true;
}

bool InputSystem::pop(InputEvent &event)
{
    if (stash_valid_) {
        event = stash_;
        stash_valid_ = false;
        return true;
    }
    return poll(event);
}

void InputSystem::pump()
{
}

bool InputSystem::key_down(int sym) const
{
    if (sym < 0 || sym > KEY_LAST)
        return false;
    if (!initialised_)
        return false;
    return keys_[sym];
}

bool InputSystem::quit_pending()
{
    std::lock_guard<std::mutex> lock(g_queue_mutex);
    for (size_t i = 0; i < g_queue.size(); ++i) {
        if (g_queue[i].type == EventType::Quit)
            return true;
    }
    return false;
}

void InputSystem::reset_keys()
{
    for (int i = 0; i <= KEY_LAST; ++i)
        keys_[i] = false;
}

} // namespace ons
