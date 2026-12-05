#ifdef ARDENS_PLATFORM_SDL

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS 1
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"
#include <implot/implot.h>
#include <stdio.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#ifdef _WIN32
#include <ShellScalingApi.h>
#pragma comment(lib, "shcore.lib")
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <emscripten/html5.h>
#include "emscripten-browser-file/emscripten_browser_file.h"
#endif

#if !defined(__EMSCRIPTEN__)
#define ALLOW_SCREENSHOTS 1
#else
#define ALLOW_SCREENSHOTS 1
#endif

#if ALLOW_SCREENSHOTS
#include "stb_image_write.h"
#endif

#define PROFILING 0

#include <cmath>
#include <cstdio>
#include <algorithm>
#include <fstream>

#ifndef __EMSCRIPTEN__
#include "cli_args.hpp"
static std::vector<cli_arg_t> cli_args;
#endif

#include "common.hpp"
#ifdef ARDENS_DEBUGGER_APP
#include "headless.hpp"
#endif

#ifdef __EMSCRIPTEN__
constexpr uint32_t MAX_AUDIO_LATENCY_SAMPLES = 4096;
#else
constexpr uint32_t MAX_AUDIO_LATENCY_SAMPLES = 2048;
#endif

#if !SDL_VERSION_ATLEAST(2,0,17)
#error This backend requires SDL 2.0.17+ because of SDL_RenderGeometry() function
#endif

constexpr ImVec4 clear_color = { CLEAR_R, CLEAR_G, CLEAR_B, 1.0f };

static SDL_AudioStream* audio_stream;

static SDL_Window* window;
static SDL_Renderer* renderer;
static bool window_geometry_events_ready = false;

enum class window_geometry_mode
{
    query,
    maximized,
    restored,
};

static void sdl_platform_destroy_texture(texture_t t)
{
    if(t != nullptr)
        SDL_DestroyTexture((SDL_Texture*)t);
}

static texture_t sdl_platform_create_texture(int w, int h)
{
    return SDL_CreateTexture(
        renderer,
        SDL_PIXELFORMAT_ABGR8888,
        SDL_TEXTUREACCESS_STREAMING,
        w,
        h);
}

static void sdl_platform_update_texture(texture_t t, void const* data, size_t n)
{
    SDL_Texture* texture = (SDL_Texture*)t;
    if(!texture || !data)
        return;

    float fw = 0.f, fh = 0.f;
    if(!SDL_GetTextureSize(texture, &fw, &fh))
    {
        SDL_Log("SDL_GetTextureSize failed: %s", SDL_GetError());
        return;
    }

    int w = (int)fw;
    int h = (int)fh;
    if(w <= 0 || h <= 0)
        return;

    size_t const src_pitch = (size_t)w * 4;
    size_t const expected_size = src_pitch * (size_t)h;
    if(n < expected_size)
    {
        SDL_Log(
            "Texture upload data too small: got %zu bytes, expected %zu bytes",
            n,
            expected_size);
        return;
    }

    void* pixels;
    int pitch;
    if(!SDL_LockTexture(texture, nullptr, &pixels, &pitch))
    {
        SDL_Log("SDL_LockTexture failed: %s", SDL_GetError());
        return;
    }
    if(pitch < (int)src_pitch)
    {
        SDL_Log(
            "Texture upload pitch too small: got %d bytes, expected at least %zu bytes",
            pitch,
            src_pitch);
        SDL_UnlockTexture(texture);
        return;
    }

    uint8_t* dst = (uint8_t*)pixels;
    uint8_t const* src = (uint8_t const*)data;
    for(int y = 0; y < h; ++y)
        memcpy(dst + (size_t)y * (size_t)pitch, src + (size_t)y * src_pitch, src_pitch);

    SDL_UnlockTexture(texture);
}

static void sdl_platform_texture_scale_linear(texture_t t)
{
    SDL_SetTextureScaleMode((SDL_Texture*)t, SDL_SCALEMODE_LINEAR);
}

static void sdl_platform_texture_scale_nearest(texture_t t)
{
    SDL_SetTextureScaleMode((SDL_Texture*)t, SDL_SCALEMODE_NEAREST);
}

static void sdl_platform_set_clipboard_text(char const* str)
{
    SDL_SetClipboardText(str);
}

static uint64_t sdl_platform_get_ms_dt()
{
    static uint64_t pt = 0;
    uint64_t t = SDL_GetTicks();
    if(t <= pt) return 0;
    uint64_t dt = t - pt;
    pt = t;
    return dt;
}

static void sdl_platform_send_sound()
{
    if(!audio_stream)
        return;

    std::vector<int16_t> buf;
    buf.swap(app.emulator->core_state.cpu.sound_buffer);
    constexpr size_t SAMPLE_SIZE = sizeof(buf[0]);
    size_t num_bytes = buf.size() * SAMPLE_SIZE;
    uint32_t queued_bytes = SDL_GetAudioStreamQueued(audio_stream);
    constexpr uint32_t BUFFER_BYTES = MAX_AUDIO_LATENCY_SAMPLES * SAMPLE_SIZE * 2;
    if(queued_bytes > BUFFER_BYTES)
    {
        buf.clear();
    }
    else if(num_bytes + queued_bytes > BUFFER_BYTES)
    {
        num_bytes = BUFFER_BYTES - queued_bytes;
        buf.resize(num_bytes / SAMPLE_SIZE);
    }
    if(!buf.empty())
    {
        float gain = volume_gain() * 32768;
        for(auto& b : buf)
            b = int16_t(std::clamp<float>(gain * b, INT16_MIN, INT16_MAX));
        SDL_PutAudioStreamData(
            audio_stream,
            buf.data(),
            int(buf.size() * sizeof(buf[0])));
    }
}

static float sdl_platform_pixel_ratio()
{
    return SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(window));
}

static void sdl_platform_open_url(char const* url)
{
    SDL_OpenURL(url);
}

static void sdl_update_window_geometry(window_geometry_mode mode = window_geometry_mode::query)
{
    if(!window_geometry_events_ready || !window)
        return;

    SDL_WindowFlags const flags = SDL_GetWindowFlags(window);
    if(flags & SDL_WINDOW_FULLSCREEN)
        return;

    bool maximized = false;
    switch(mode)
    {
    case window_geometry_mode::maximized:
        maximized = true;
        break;
    case window_geometry_mode::restored:
        maximized = false;
        break;
    case window_geometry_mode::query:
        maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
        break;
    }
    if(maximized)
    {
        int w = settings.window_width;
        int h = settings.window_height;
        if(w <= 0 || h <= 0)
            SDL_GetWindowSize(window, &w, &h);
        update_window_settings(w, h, true);
        return;
    }

    int w = 0;
    int h = 0;
    SDL_GetWindowSize(window, &w, &h);
    update_window_settings(w, h, false);
}

static void sdl_platform_toggle_fullscreen()
{
    bool const fs = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    SDL_SetWindowFullscreen(window, !fs);
}

static void main_loop()
{
    auto& io = ImGui::GetIO();
    
    SDL_Event event;
    Uint32 const window_id = SDL_GetWindowID(window);
    while(SDL_PollEvent(&event))
    {
        ImGui_ImplSDL3_ProcessEvent(&event);
        if(event.type == SDL_EVENT_QUIT)
        {
            sdl_update_window_geometry();
            app.done = true;
        }
        if(event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == window_id)
        {
            sdl_update_window_geometry();
            app.done = true;
        }
        if((event.type == SDL_EVENT_WINDOW_RESIZED ||
            event.type == SDL_EVENT_WINDOW_MAXIMIZED ||
            event.type == SDL_EVENT_WINDOW_RESTORED ||
            event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ||
            event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) &&
           event.window.windowID == window_id)
        {
            if(event.type == SDL_EVENT_WINDOW_MAXIMIZED)
                sdl_update_window_geometry(window_geometry_mode::maximized);
            else if(event.type == SDL_EVENT_WINDOW_RESTORED)
                sdl_update_window_geometry(window_geometry_mode::restored);
            else if(event.type == SDL_EVENT_WINDOW_RESIZED ||
                    event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ||
                    event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN)
                sdl_update_window_geometry();
        }
        if(event.type == SDL_EVENT_DROP_FILE)
        {
#if !defined(__EMSCRIPTEN__) && !defined(ARDENS_DIST) && !defined(ARDENS_FLASHCART)
            std::ifstream f(event.drop.data, std::ios::binary);
            std::vector<uint8_t> fdata(
                (std::istreambuf_iterator<char>(f)),
                std::istreambuf_iterator<char>());
#ifdef ARDENS_GDB_SERVER
            debugger_state_access_t debugger_state;
#endif
            load_file("", event.drop.data, fdata.data(), fdata.size());
#endif
            //SDL_free(event.drop.file);
        }
        if(event.type == SDL_EVENT_FINGER_DOWN || event.type == SDL_EVENT_FINGER_MOTION)
        {
            int w = 0, h = 0;
            SDL_GetWindowSize(window, &w, &h);
            app.first_touch = true;
            auto& tp = app.touch_points[(size_t)event.tfinger.fingerID];
            tp = { event.tfinger.x * w, event.tfinger.y * h };
        }
        if(event.type == SDL_EVENT_FINGER_UP)
        {
            app.touch_points.erase(event.tfinger.fingerID);
        }
    }

    if(app.done)
        return;

#ifdef ARDENS_GDB_SERVER
    debugger_state_access_t debugger_state;
#endif
    frame_logic();

    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();

    do
    {
        int count = 0;
        auto* gamepads = SDL_GetGamepads(&count);
        if(!gamepads) break;
        auto& io = ImGui::GetIO();
        for(int i = 0; i < count; ++i)
        {
            if(!SDL_IsGamepad(gamepads[i])) continue;
            auto* g = SDL_OpenGamepad(gamepads[i]);
            if(!g) continue;
            io.AddKeyEvent(ImGuiKey_A         , SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_SOUTH     ) != 0);
            io.AddKeyEvent(ImGuiKey_B         , SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_EAST      ) != 0);
            io.AddKeyEvent(ImGuiKey_UpArrow   , SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_UP   ) != 0);
            io.AddKeyEvent(ImGuiKey_DownArrow , SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_DOWN ) != 0);
            io.AddKeyEvent(ImGuiKey_LeftArrow , SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_LEFT ) != 0);
            io.AddKeyEvent(ImGuiKey_RightArrow, SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) != 0);
            SDL_CloseGamepad(g);
            break;
        }
        SDL_free(gamepads);
    } while(0);

    ImGui::NewFrame();

    imgui_content();

#ifdef ARDENS_GDB_SERVER
    debugger_state.unlock();
#endif
    ImGui::Render();

#ifdef __APPLE__
    // why?
    SDL_SetRenderScale(
        renderer,
        io.DisplayFramebufferScale.x,
        io.DisplayFramebufferScale.y);
#endif
    SDL_SetRenderDrawColor(renderer, (Uint8)(clear_color.x * 255), (Uint8)(clear_color.y * 255), (Uint8)(clear_color.z * 255), (Uint8)(clear_color.w * 255));
    SDL_RenderClear(renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);

#if ALLOW_SCREENSHOTS && !defined(ARDENS_PLAYER)
    if(ImGui::IsKeyPressed(ImGuiKey_F1, false))
    {
        int w = 0, h = 0;
        SDL_PixelFormat format = SDL_PIXELFORMAT_RGB24;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        SDL_Surface* rs = SDL_RenderReadPixels(renderer, NULL);
        SDL_Surface* ss = SDL_ConvertSurface(rs, format);
        if(ss)
        {
            std::string fname = timestamped_filename("window", "png");
#ifdef __EMSCRIPTEN__
            stbi_write_png("screenshot.png", w, h, 3, ss->pixels, ss->pitch);
            file_download("screenshot.png", fname.c_str(), "image/x-png");
#else
            stbi_write_png(fname.c_str(), w, h, 3, ss->pixels, ss->pitch);
#endif
        }
        SDL_DestroySurface(rs);
        SDL_DestroySurface(ss);
    }
#endif

    SDL_RenderPresent(renderer);
    window_geometry_events_ready = true;
}

static void sdl_platform_quit()
{
    SDL_Event e;
    e.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&e);
}

static void sdl_platform_set_title(char const* title)
{
    SDL_SetWindowTitle(window, title);
}

static void register_sdl_platform_services()
{
    platform_services.destroy_texture = sdl_platform_destroy_texture;
    platform_services.create_texture = sdl_platform_create_texture;
    platform_services.update_texture = sdl_platform_update_texture;
    platform_services.texture_scale_linear = sdl_platform_texture_scale_linear;
    platform_services.texture_scale_nearest = sdl_platform_texture_scale_nearest;
    platform_services.set_clipboard_text = sdl_platform_set_clipboard_text;
    platform_services.send_sound = sdl_platform_send_sound;
    platform_services.get_ms_dt = sdl_platform_get_ms_dt;
    platform_services.pixel_ratio = sdl_platform_pixel_ratio;
    platform_services.open_url = sdl_platform_open_url;
    platform_services.toggle_fullscreen = sdl_platform_toggle_fullscreen;
    platform_services.quit = sdl_platform_quit;
    platform_services.set_title = sdl_platform_set_title;
}

int main(int argc, char** argv)
{
#ifndef __EMSCRIPTEN__
    std::string cli_error;
    if(!parse_cli_args(argc, argv, cli_args, cli_error))
    {
        std::fprintf(stderr, "%s\n", cli_error.c_str());
        return 2;
    }
#ifdef ARDENS_GDB_SERVER
    if(!configure_gdb_cli(cli_args, cli_error))
    {
        std::fprintf(stderr, "%s\n", cli_error.c_str());
        return 2;
    }
#endif
#ifdef ARDENS_DEBUGGER_APP
    int headless_exit_code = 0;
    if(run_headless_if_requested(cli_args, headless_exit_code))
        return headless_exit_code;
#endif
#endif
#ifdef ARDENS_PLAYER
    int width = 512, height = 256;
#else
    int width = 1280, height = 720;
#endif
    bool size_cli_override = false;
#ifndef __EMSCRIPTEN__
    {
        for(auto const& argument : cli_args)
        {
            char const* k = argument.key.c_str();
            char const* v = argument.value.c_str();
            if(0 != strcmp(k, "size")) continue;
            int w = width, h = height;
            if(2 == sscanf(v, "%dx%d", &w, &h))
            {
                width = w, height = h;
                size_cli_override = true;
            }
            break;
        }
    }
#endif

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    register_sdl_platform_services();

    init();

    SDL_SetHint(SDL_HINT_RENDER_VSYNC, "1");

    if(!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD))
    {
        printf("Error: %s\n", SDL_GetError());
        return -1;
    }

    {
        static SDL_AudioSpec const spec = {
            SDL_AUDIO_S16, 1, AUDIO_FREQ
        };
        audio_stream = SDL_OpenAudioDeviceStream(
            SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if(audio_stream)
            SDL_ResumeAudioDevice(SDL_GetAudioStreamDevice(audio_stream));
        else
            SDL_Log("Warning: audio init failed: %s", SDL_GetError());
    }

#if PROFILING
    SDL_SetHint(SDL_HINT_RENDER_VSYNC, "0");
#endif

    if(!size_cli_override && settings.window_width > 0 && settings.window_height > 0)
    {
        width = settings.window_width;
        height = settings.window_height;
    }

    bool const start_maximized = !size_cli_override && settings.window_maximized;

    // Setup window
    SDL_WindowFlags window_flags = (SDL_WindowFlags)(
        SDL_WINDOW_RESIZABLE |
        SDL_WINDOW_HIGH_PIXEL_DENSITY |
        (start_maximized ? SDL_WINDOW_MAXIMIZED : 0));
    window = SDL_CreateWindow(preferred_title().c_str(), width, height, window_flags);
    if(!window)
    {
        SDL_Log("Error creating SDL window: %s", SDL_GetError());
        return -1;
    }
    if(start_maximized)
        SDL_MaximizeWindow(window);

    if(settings.window_width <= 0 || settings.window_height <= 0)
        update_window_settings(width, height, start_maximized);

    renderer = SDL_CreateRenderer(window, nullptr);
    if (renderer == NULL)
    {
        SDL_Log("Error creating SDL_Renderer!");
        return 0;
    }

    update_pixel_ratio();
    rescale_style();
    // Add the default ImGui font after our scaling values are in place.
    ImGui::GetIO().Fonts->AddFontDefaultVector();

    ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer3_Init(renderer);

    recreate_display_texture();
    app.display_buffer_texture = SDL_CreateTexture(
        renderer,
        SDL_PIXELFORMAT_ABGR8888,
        SDL_TEXTUREACCESS_STREAMING,
        128,
        64);

    app.done = false;

#if !defined(__EMSCRIPTEN__)
    for(auto const& argument : cli_args)
    {
        char const* value = argument.value.c_str();
        if(!setparam(argument.key.c_str(), value))
        {
#if !defined(ARDENS_DIST)
            std::ifstream f(value, std::ios::in | std::ios::binary);
            if(f)
            {
                bool save = argument.key == "save";
                if(!save)
                    disconnect_linked_secondary_arduboy();
                app.dropfile_err = load_primary_file(value, f, save);
                autoset_from_device_type();
                if(app.dropfile_err.empty())
                {
                    load_savedata();
                    if(!save) file_watch(value);
                }
            }
            else
                app.dropfile_err = std::string("Could not open file: \"") + value + "\"";
#endif
        }
#ifdef ARDENS_GDB_SERVER
        if(gdb_requested_on_cli() && !app.dropfile_err.empty()) break;
#endif
    }
#endif
    
    int exit_code = 0;
#ifdef ARDENS_GDB_SERVER
    if(!start_gdb_from_cli())
    {
        app.done = true;
        exit_code = 2;
    }
    else
        start_debugger_worker();
#endif
#ifdef __EMSCRIPTEN__
    emscripten_set_main_loop(main_loop, -1, 1);
#else
    while(!app.done)
        main_loop();
#endif

    shutdown();

    if(app.display_texture)
    {
        SDL_DestroyTexture((SDL_Texture*)app.display_texture);
        app.display_texture = nullptr;
    }
    if(app.display_buffer_texture)
    {
        SDL_DestroyTexture((SDL_Texture*)app.display_buffer_texture);
        app.display_buffer_texture = nullptr;
    }

    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();

    if(audio_stream)
        SDL_DestroyAudioStream(audio_stream);

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    return exit_code;
}

#endif
