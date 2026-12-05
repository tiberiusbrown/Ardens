#ifdef ARDENS_PLATFORM_SOKOL

#include "common.hpp"
#ifdef ARDENS_DEBUGGER_APP
#include "headless.hpp"
#endif

#include <fstream>
#include <cstdio>
#include <cstdlib>

#include <imgui.h>
#include <fmt/format.h>

#define ENABLE_SOKOL_LOGGING 1

#if defined(__EMSCRIPTEN__)
#define SOKOL_GLES3
#elif defined(__APPLE__)
#define SOKOL_METAL
#elif defined(_WIN32)
#define SOKOL_D3D11
#ifdef ARDENS_DEBUGGER_APP
// A console-subsystem executable is required for shells to wait for headless
// runs and reliably redirect their stdout. The GUI still starts normally when
// the headless argument is absent.
#define SOKOL_WIN32_FORCE_MAIN
#endif
#else
#define SOKOL_GLCORE
#endif

#define SOKOL_IMPL
#include "sokol/sokol_app.h"
#ifndef __EMSCRIPTEN__
#include "cli_args.hpp"
static std::vector<cli_arg_t> cli_args;
#endif
#include "sokol/sokol_audio.h"
#include "sokol/sokol_gfx.h"
#include "sokol/sokol_glue.h"
#include "sokol/sokol_time.h"
#include "sokol/sokol_imgui.h"

#include "ardens_icon.hpp"

static simgui_desc_t const SIMGUI_DESC = []() {
    simgui_desc_t desc{};
    desc.ini_filename = "imgui.ini";
    // Defer default font selection until after we apply our scaling values.
    desc.no_default_font = true;
    return desc;
}();

// Shared by all platform-created display textures. The sampler lives for the
// whole Sokol backend lifetime and is reclaimed by sg_shutdown().
static sg_sampler DEFAULT_SAMPLER;
static bool window_geometry_events_ready = false;

static void register_sokol_platform_services();

static void app_log(
    const char* tag, uint32_t level, uint32_t item_id,
    const char* msg, uint32_t line_nr, const char* filename, void* user_data)
{
    if(msg)
        fmt::print(stderr, "[{}] {}:{}: {}\n", tag, filename ? filename : "<unknown>", line_nr, msg);
};

#ifndef __EMSCRIPTEN__
static bool sokol_window_is_maximized()
{
#if defined(_WIN32)
    auto hwnd = (HWND)sapp_win32_get_hwnd();
    return hwnd != nullptr && IsZoomed(hwnd);
#elif defined(ARDENS_OS_MACOS)
    auto* window = (__bridge NSWindow*)sapp_macos_get_window();
    return window != nullptr && [window isZoomed];
#elif defined(ARDENS_OS_LINUX)
    if(!_sapp.x11.display || !_sapp.x11.window)
        return false;

    Atom const state_atom = XInternAtom(_sapp.x11.display, "_NET_WM_STATE", False);
    Atom const maximized_vert_atom = XInternAtom(_sapp.x11.display, "_NET_WM_STATE_MAXIMIZED_VERT", False);
    Atom const maximized_horz_atom = XInternAtom(_sapp.x11.display, "_NET_WM_STATE_MAXIMIZED_HORZ", False);

    unsigned char* data = nullptr;
    unsigned long const count = _sapp_x11_get_window_property(
        _sapp.x11.window,
        state_atom,
        XA_ATOM,
        &data);

    bool has_maximized_vert = false;
    bool has_maximized_horz = false;
    if(data)
    {
        Atom* atoms = (Atom*)data;
        for(unsigned long i = 0; i < count; ++i)
        {
            has_maximized_vert |= atoms[i] == maximized_vert_atom;
            has_maximized_horz |= atoms[i] == maximized_horz_atom;
        }
        XFree(data);
    }
    return has_maximized_vert && has_maximized_horz;
#else
    return false;
#endif
}

static void sokol_update_window_geometry(sapp_event const* e)
{
    if(!window_geometry_events_ready || !e)
        return;

    if(sokol_window_is_maximized())
    {
        int w = settings.window_width;
        int h = settings.window_height;
        if(w <= 0 || h <= 0)
        {
            w = e->window_width;
            h = e->window_height;
        }
        update_window_settings(w, h, true);
        return;
    }

    update_window_settings(e->window_width, e->window_height, false);
}
#endif

static void app_frame()
{
#ifdef ARDENS_GDB_SERVER
    debugger_state_access_t debugger_state;
#endif
    frame_logic();

    {
        simgui_frame_desc_t desc{};
        desc.delta_time = sapp_frame_duration();
        desc.dpi_scale = sapp_dpi_scale();
        desc.width = sapp_width();
        desc.height = sapp_height();
        simgui_new_frame(&desc);
    }

    imgui_content();

#ifdef ARDENS_GDB_SERVER
    debugger_state.unlock();
#endif
    sg_pass pass{};
    pass.action.colors[0].load_action = SG_LOADACTION_CLEAR;
    pass.action.colors[0].clear_value = { CLEAR_R, CLEAR_G, CLEAR_B, 1.f };
    pass.swapchain = sglue_swapchain();
    sg_begin_pass(&pass);

    simgui_render();

    sg_end_pass();
    sg_commit();

    window_geometry_events_ready = true;
}

static void app_init()
{
    stm_setup();

    {
        sg_desc desc{};
#if ENABLE_SOKOL_LOGGING
        desc.logger.func = app_log;
#endif
        desc.environment = sglue_environment();
        sg_setup(&desc);
    }

    {
        sg_sampler_desc desc{};
#ifdef __EMSCRIPTEN__
        // Web builds cannot flip sampler state per draw, so keep the shared
        // display sampler nearest-filtered there.
        desc.min_filter = SG_FILTER_NEAREST;
        desc.mag_filter = SG_FILTER_NEAREST;
#else
        desc.min_filter = SG_FILTER_LINEAR;
        desc.mag_filter = SG_FILTER_NEAREST;
#endif
        desc.wrap_u = SG_WRAP_CLAMP_TO_EDGE;
        desc.wrap_v = SG_WRAP_CLAMP_TO_EDGE;
        DEFAULT_SAMPLER = sg_make_sampler(&desc);
    }

    simgui_setup(&SIMGUI_DESC);

    {
        saudio_desc desc{};
        desc.num_channels = 1;
        desc.sample_rate = AUDIO_FREQ;
        desc.num_packets = 256;
        saudio_setup(&desc);
    }

    register_sokol_platform_services();
    init();
#ifndef __EMSCRIPTEN__
    if(settings.window_width <= 0 || settings.window_height <= 0)
    {
        auto const startup_desc = sapp_query_desc();
        update_window_settings(
            startup_desc.width,
            startup_desc.height,
            settings.window_maximized);
    }
#endif
    update_pixel_ratio();
    rescale_style();
    // Add the default ImGui font after our scaling values are in place.
    ImGui::GetIO().Fonts->AddFontDefaultVector();

    {
        sg_image_desc desc{};
        desc.width = 128;
        desc.height = 64;
        desc.pixel_format = SG_PIXELFORMAT_RGBA8;
        desc.usage.stream_update = true;

        {
            sg_image img = sg_make_image(&desc);
            sg_view_desc vdesc{};
            vdesc.texture.image = img;
            sg_view view = sg_make_view(&vdesc);
            app.display_texture = simgui_imtextureid_with_sampler(view, DEFAULT_SAMPLER);
        }

        {
            sg_image img = sg_make_image(&desc);
            sg_view_desc vdesc{};
            vdesc.texture.image = img;
            sg_view view = sg_make_view(&vdesc);
            app.display_buffer_texture = simgui_imtextureid_with_sampler(view, DEFAULT_SAMPLER);
        }
    }

#ifndef __EMSCRIPTEN__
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
                app.dropfile_err = fmt::format("Could not open file: \"{}\"", value);
#endif
        }
#ifdef ARDENS_GDB_SERVER
        if(gdb_requested_on_cli() && !app.dropfile_err.empty()) break;
#endif
    }
#endif
#ifdef ARDENS_GDB_SERVER
    if(!start_gdb_from_cli()) std::exit(2);
    start_debugger_worker();
#endif
}

static void app_event(sapp_event const* e)
{
    simgui_handle_event(e);

    float ipr = 1.f / app.pixel_ratio;
    if( e->type == SAPP_EVENTTYPE_TOUCHES_BEGAN ||
        e->type == SAPP_EVENTTYPE_TOUCHES_MOVED)
    {
        app.first_touch = true;
        for(int i = 0; i < e->num_touches; ++i)
        {
            auto& tp = app.touch_points[e->touches[i].identifier];
            tp = { e->touches[i].pos_x * ipr, e->touches[i].pos_y * ipr };
        }
        sapp_consume_event();
    }
    if(e->type == SAPP_EVENTTYPE_TOUCHES_ENDED)
    {
        for(int i = 0; i < e->num_touches; ++i)
            if(e->touches[i].changed)
                app.touch_points.erase(e->touches[i].identifier);
        sapp_consume_event();
    }
    if(e->type == SAPP_EVENTTYPE_TOUCHES_CANCELLED)
    {
        app.touch_points.clear();
        sapp_consume_event();
    }

#ifndef __EMSCRIPTEN__
    if(e->type == SAPP_EVENTTYPE_RESIZED || e->type == SAPP_EVENTTYPE_RESTORED)
        sokol_update_window_geometry(e);
#endif

#if 0
    if(e->type == SAPP_EVENTTYPE_MOUSE_DOWN)
    {
        app.touch_points.clear();
        app.touch_points[0] = { e->mouse_x * ipr, e->mouse_y * ipr };
    }
    if(e->type == SAPP_EVENTTYPE_MOUSE_MOVE && !app.touch_points.empty())
        app.touch_points[0] = { e->mouse_x * ipr, e->mouse_y * ipr };
    if(e->type == SAPP_EVENTTYPE_MOUSE_UP)
        app.touch_points.clear();
#endif

#if !defined(__EMSCRIPTEN__) && !defined(ARDENS_DIST) && !defined(ARDENS_FLASHCART)
    if(e->type == SAPP_EVENTTYPE_FILES_DROPPED)
    {
        int n = sapp_get_num_dropped_files();
        for(int i = 0; i < n; ++i)
        {
            char const* fname = sapp_get_dropped_file_path(i);
            std::ifstream f(fname, std::ios::binary);
            std::vector<uint8_t> fdata(
                (std::istreambuf_iterator<char>(f)),
                std::istreambuf_iterator<char>());
#ifdef ARDENS_GDB_SERVER
            debugger_state_access_t debugger_state;
#endif
            load_file("", fname, fdata.data(), fdata.size());
        }
    }
#endif
}

static void app_cleanup()
{
    shutdown();
    saudio_shutdown();
    simgui_shutdown();
    sg_shutdown();
}

static void sokol_platform_destroy_texture(texture_t t)
{
    // Only the image/view pair is owned by the texture handle. The sampler is
    // shared across all of these textures, so destroying it here would leave
    // later draws with a dead binding.
    uint64_t const imtex_id = t;
    sg_view const view = simgui_texture_view_from_imtextureid(imtex_id);
    sg_image const img = sg_query_view_image(view);
    if(view.id != SG_INVALID_ID)
        sg_destroy_view(view);
    if(img.id != SG_INVALID_ID)
        sg_destroy_image(img);
}

static texture_t sokol_platform_create_texture(int w, int h)
{
    sg_image_desc desc{};
    desc.width = w;
    desc.height = h;
    desc.pixel_format = SG_PIXELFORMAT_RGBA8;
    desc.usage.stream_update = true;

    sg_image img = sg_make_image(&desc);
    sg_view_desc vdesc{};
    vdesc.texture.image = img;
    sg_view view = sg_make_view(&vdesc);
    return simgui_imtextureid_with_sampler(view, DEFAULT_SAMPLER);
}

static void sokol_platform_update_texture(texture_t t, void const* data, size_t n)
{
    sg_image_data idata{};
    idata.mip_levels[0] = { data, n };

    uint64_t const imtex_id = t;
    sg_view const view = simgui_texture_view_from_imtextureid(imtex_id);
    sg_image const img = sg_query_view_image(view);
    sg_update_image(img, &idata);
}

static void sokol_platform_texture_scale_linear(texture_t t)
{
    // not supported by sokol_gfx
}

static void sokol_platform_texture_scale_nearest(texture_t t)
{
    // not supported by sokol_gfx
}

static void sokol_platform_set_clipboard_text(char const* str)
{
    sapp_set_clipboard_string(str);
}

static void sokol_platform_send_sound()
{
    std::vector<int16_t> buf;
    buf.swap(app.emulator->core_state.cpu.sound_buffer);

    if(saudio_expect() <= 0)
        return;
    if(saudio_sample_rate() <= 0)
        return;
    if(saudio_channels() <= 0)
        return;
    if(buf.empty())
        return;
    if(saudio_suspended())
        return;

    std::vector<float> sbuf;

    int nc = saudio_channels();
    double const f = double(saudio_sample_rate()) / AUDIO_FREQ;
    size_t ns = size_t(buf.size() * f + 0.5);
    ns = std::min<size_t>(ns, (size_t)saudio_expect());
    sbuf.resize(ns * nc);

    float gain = volume_gain();

    for(size_t i = 0; i < ns; ++i)
    {
        size_t j = size_t(i * f);
        if(j >= buf.size()) j = buf.size() - 1;
        float x = float(buf[j]) * gain;
        for(int c = 0; c < nc; ++c)
            sbuf[i * nc + c] = x;
    }

    if(!sbuf.empty())
        saudio_push(sbuf.data(), (int)ns);

    if(ns < buf.size())
    {
        buf.erase(buf.begin(), buf.begin() + ns);
        buf.swap(app.emulator->core_state.cpu.sound_buffer);
    }
}

static uint64_t sokol_platform_get_ms_dt()
{
    static uint64_t dt_rem = 0;
    static uint64_t pt = 0;
    uint64_t dt = stm_laptime(&pt);
    dt += dt_rem;
    uint64_t ms = dt / 1000000;
    dt_rem = dt - ms * 1000000;
    return ms;
}

static float sokol_platform_pixel_ratio()
{
    return sapp_dpi_scale();
}

static void sokol_platform_toggle_fullscreen()
{
#ifdef __EMSCRIPTEN__
    EmscriptenFullscreenChangeEvent e{};
    if(emscripten_get_fullscreen_status(&e) != EMSCRIPTEN_RESULT_SUCCESS)
        return;
    if(e.isFullscreen)
        emscripten_exit_fullscreen();
    else
        emscripten_request_fullscreen("#canvas", true);
#else
    sapp_toggle_fullscreen();
#endif
}

static void sokol_platform_quit()
{
    sapp_request_quit();
}

static void sokol_platform_set_title(char const* title)
{
    sapp_set_window_title(title);
}

static void register_sokol_platform_services()
{
    platform_services.destroy_texture = sokol_platform_destroy_texture;
    platform_services.create_texture = sokol_platform_create_texture;
    platform_services.update_texture = sokol_platform_update_texture;
    platform_services.texture_scale_linear = sokol_platform_texture_scale_linear;
    platform_services.texture_scale_nearest = sokol_platform_texture_scale_nearest;
    platform_services.set_clipboard_text = sokol_platform_set_clipboard_text;
    platform_services.send_sound = sokol_platform_send_sound;
    platform_services.get_ms_dt = sokol_platform_get_ms_dt;
    platform_services.pixel_ratio = sokol_platform_pixel_ratio;
    platform_services.toggle_fullscreen = sokol_platform_toggle_fullscreen;
    platform_services.quit = sokol_platform_quit;
    platform_services.set_title = sokol_platform_set_title;
}

static std::array<std::vector<uint32_t>, SAPP_MAX_ICONIMAGES> icon_imgs;

static void scale_icon(
    std::vector<uint32_t>& dst,
    std::vector<uint32_t> const& src,
    int w)
{
    dst.resize(src.size() * 4);
    for(int i = 0; i < w; ++i)
    {
        for(int j = 0; j < w; ++j)
        {
            int t = i * w * 4 + j * 2;
            uint32_t x = src[i * w + j];
            dst[t + 0] = x;
            dst[t + 1] = x;
            t += w * 2;
            dst[t + 0] = x;
            dst[t + 1] = x;
        }
    }
}

static std::string g_title;

sapp_desc sokol_main(int argc, char** argv)
{
#ifndef __EMSCRIPTEN__
    std::string cli_error;
    if(!parse_cli_args(argc, argv, cli_args, cli_error))
    {
        std::fprintf(stderr, "%s\n", cli_error.c_str());
        std::exit(2);
    }
#ifdef ARDENS_GDB_SERVER
    if(!configure_gdb_cli(cli_args, cli_error))
    {
        std::fprintf(stderr, "%s\n", cli_error.c_str());
        std::exit(2);
    }
#endif
#ifdef ARDENS_DEBUGGER_APP
    int headless_exit_code = 0;
    if(run_headless_if_requested(cli_args, headless_exit_code))
        std::exit(headless_exit_code);
#endif
    bool size_cli_override = false;
#endif

    g_title = preferred_title();

    sapp_desc desc{};
    desc.enable_clipboard = true;
    desc.clipboard_size = (1 << 20); // 1 MB
    desc.high_dpi = true;
    desc.init_cb = app_init;
    desc.event_cb = app_event;
    desc.frame_cb = app_frame;
    desc.cleanup_cb = app_cleanup;
#if ENABLE_SOKOL_LOGGING
    desc.logger.func = app_log;
#endif
#if defined(__EMSCRIPTEN__)
    desc.html5.canvas_selector = "#canvas";
#else
#ifdef ARDENS_PLAYER
    desc.width = 512;
    desc.height = 256;
#else
    desc.width = 1280;
    desc.height = 720;
#endif
    desc.window_title = g_title.c_str();
#ifndef ARDENS_DIST
    desc.enable_dragndrop = true;
    desc.max_dropped_files = 2;
#endif
#endif
#ifdef _WIN32
    desc.win32.console_attach = true;
#ifdef ARDENS_GDB_SERVER
    if(gdb_requested_on_cli()) desc.win32.console_attach = false;
#endif
#endif

#ifndef __EMSCRIPTEN__
    for(auto const& argument : cli_args)
    {
        char const* k = argument.key.c_str();
        char const* v = argument.value.c_str();
        if(0 != strcmp(k, "size")) continue;
        char* end = nullptr;
        long const parsed_width = std::strtol(v, &end, 10);
        if(end != v && *end == 'x')
        {
            char* end2 = nullptr;
            long const parsed_height = std::strtol(end + 1, &end2, 10);
            if(end2 != end + 1 && *end2 == '\0' && parsed_width > 0 && parsed_height > 0)
            {
                desc.width = (int)parsed_width;
                desc.height = (int)parsed_height;
                size_cli_override = true;
            }
        }
        break;
    }
#endif

#if !defined(__EMSCRIPTEN__) && !defined(ARDENS_NO_SAVED_SETTINGS)
    if(!size_cli_override)
    {
        int width = desc.width;
        int height = desc.height;
        if(load_window_geometry_from_ini(app_config_ini_path(), width, height))
        {
            desc.width = width;
            desc.height = height;
        }
    }
#endif

    // icon
    if(ardens_icon.bytes_per_pixel == 4 && ardens_icon.width == ardens_icon.height)
    {
        auto& base = icon_imgs[0];
        int w = ardens_icon.width;
        base.resize(w * w);
        memcpy(base.data(), ardens_icon.pixel_data, base.size() * 4);
        for(size_t i = 1; i < icon_imgs.size(); ++i)
            scale_icon(icon_imgs[i], icon_imgs[i - 1], w);
        for(size_t i = 0; i < icon_imgs.size(); ++i)
        {
            auto& image = desc.icon.images[i];
            auto const& icon = icon_imgs[i];
            image.width = w;
            image.height = w;
            image.pixels = { icon.data(), icon.size() * 4 };
            w *= 2;
        }
    }

    return desc;
}

#endif
