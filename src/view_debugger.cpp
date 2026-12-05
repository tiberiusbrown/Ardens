#include "common.hpp"

#include "imgui.h"
#include "imgui_internal.h"

#include <fmt/format.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

void view_debugger()
{
    if(app.fs_ready)
    {
#ifdef __EMSCRIPTEN__
        if(!app.settings_loaded)
        {
            ImGui::LoadIniSettingsFromDisk("/offline/imgui.ini");
            app.settings_loaded = true;
        }
        if(ImGui::GetIO().WantSaveIniSettings)
        {
            ImGui::GetIO().WantSaveIniSettings = false;
            ImGui::SaveIniSettingsToDisk("/offline/imgui.ini");
            EM_ASM(
                FS.syncfs(function(err) {});
            );
        }
#endif
#ifdef IMGUI_HAS_DOCK
        const bool enableDocking = (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_DockingEnable) != 0;
        if(enableDocking)
        {
            ImGuiID dockspace_id = ImGui::GetID("DockSpace");
            ImGuiViewport* viewport = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(viewport->WorkPos);
            ImGui::SetNextWindowSize(viewport->WorkSize);
            ImGui::SetNextWindowViewport(viewport->ID);

            ImGuiDockNodeFlags dockspace_flags = ImGuiDockNodeFlags_PassthruCentralNode;
            ImGuiWindowFlags host_window_flags = 0;
            host_window_flags |= ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking;
            host_window_flags |= ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
            if(dockspace_flags & ImGuiDockNodeFlags_PassthruCentralNode)
                host_window_flags |= ImGuiWindowFlags_NoBackground;

            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::Begin("DockSpace Window", nullptr, host_window_flags);
            ImGui::PopStyleVar(3);

            bool dockspace_created = ImGui::DockBuilderGetNode(dockspace_id) != nullptr;
            ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), dockspace_flags, nullptr);
            ImGui::End();

            if(!dockspace_created && !app.layout_done)
            {
                // default docked layout is just display
                ImGui::DockBuilderDockWindow("Display", dockspace_id);
            }
        }
#endif
        app.layout_done = true;
    }

    if(app.layout_done)
    {
        bool do_settings_modal = false;
        bool do_about_modal = false;
#ifdef ARDENS_GDB_SERVER
        static bool show_gdb_error = false;
        static int gdb_error_port = 0;
#endif

        if(ImGui::BeginMainMenuBar())
        {
            if(ImGui::BeginMenu("Windows"))
            {
                ImGui::MenuItem("Simulation", nullptr, &settings.open_simulation);
                ImGui::MenuItem("Profiler", nullptr, &settings.open_profiler);
                ImGui::MenuItem("CPU Usage", nullptr, &settings.open_cpu_usage);
                ImGui::MenuItem("Serial Monitor", nullptr, &settings.open_serial);
                ImGui::Separator();
                if(ImGui::BeginMenu("Display"))
                {
                    ImGui::MenuItem("Display", nullptr, &settings.open_display);
                    ImGui::MenuItem("Linked Secondary Arduboy", nullptr,
                        &settings.open_linked_secondary_arduboy, !gdb_controls_target());
                    ImGui::MenuItem("Display Buffer (RAM)", nullptr, &settings.open_display_buffer);
                    ImGui::MenuItem("Display Internals", nullptr, &settings.open_display_internals);
                    ImGui::EndMenu();
                }
                if(ImGui::BeginMenu("Flash Chip"))
                {
                    ImGui::MenuItem("FX Data", nullptr, &settings.open_fx_data);
                    ImGui::MenuItem("FX Internals", nullptr, &settings.open_fx_internals);
                    ImGui::EndMenu();
                }
                ImGui::MenuItem("EEPROM", nullptr, &settings.open_eeprom);
                ImGui::MenuItem("LEDs", nullptr, &settings.open_led);
                ImGui::MenuItem("Sound", nullptr, &settings.open_sound);
                ImGui::Separator();
                if(ImGui::BeginMenu("Debugger"))
                {
                    ImGui::MenuItem("Source", nullptr, &settings.open_source);
                    ImGui::MenuItem("Disassembly", nullptr, &settings.open_disassembly);
                    ImGui::MenuItem("Symbols", nullptr, &settings.open_symbols);
                    ImGui::MenuItem("Call Stack", nullptr, &settings.open_call_stack);
                    ImGui::MenuItem("CPU Data Space", nullptr, &settings.open_data_space);
                    ImGui::MenuItem("CPU PROGMEM Space", nullptr, &settings.open_progmem);
#ifdef ARDENS_ELF_DEBUG
                    ImGui::MenuItem("Globals", nullptr, &settings.open_globals);
                    ImGui::MenuItem("Locals", nullptr, &settings.open_locals);
#endif
                    ImGui::EndMenu();
                }
                ImGui::MenuItem("Save File", nullptr, &settings.open_savefile);
                ImGui::EndMenu();
            }

            if(ImGui::BeginMenu("Tools"))
            {
                if(ImGui::MenuItem("Settings", "O"))
                    do_settings_modal = true;
                if(ImGui::MenuItem("About"))
                    do_about_modal = true;
                if(ImGui::MenuItem("Toggle Player View", "P"))
                {
                    settings.fullzoom = !settings.fullzoom;
                    update_settings();
                }
                if(!app.emulator->core_state.cpu.decoded) ImGui::BeginDisabled();
                if(ImGui::MenuItem("Take PNG Screenshot", "F2"))
                    save_screenshot();
                if(ImGui::MenuItem("Toggle GIF Recording", "F3"))
                    toggle_recording();
#ifndef ARDENS_NO_SNAPSHOTS
                if(ImGui::MenuItem("Take Snapshot", "F4"))
                    take_snapshot();
#endif
                if(!app.emulator->core_state.cpu.decoded) ImGui::EndDisabled();
                ImGui::EndMenu();
            }

#ifdef ARDENS_GDB_SERVER
            ImGui::Dummy({ ImGui::GetStyle().ItemSpacing.x * 2.f, 0.f });
            bool const listening = gdb_server.listening();
            auto const label = listening ? fmt::format("Stop GDB Server ({})###gdb_server", gdb_server.port())
                : "Start GDB Server###gdb_server";
            if(ImGui::MenuItem(label.c_str()))
            {
                post_debugger_command([listening, port = settings.gdb_server_port] {
                    if(listening)
                        gdb_server.stop();
                    else if(!gdb_server.start(port))
                    {
                        show_gdb_error = true;
                        gdb_error_port = port;
                    }
                });
            }
            ImGui::SetItemTooltip("%s on 127.0.0.1:%d",
                gdb_server.connected() ? "GDB connected" :
                    gdb_server.listening() ? "Waiting for GDB" : "Start a local GDB server",
                gdb_server.listening() ? gdb_server.port() : settings.gdb_server_port);
#endif

            if(app.emulator->debugger_state.paused)
            {
                ImGui::BeginDisabled(gdb_controls_target());
                ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(0, 255, 255, 255));
                float w = ImGui::CalcTextSize("PAUSED").x;
                if(ImGui::Selectable("PAUSED##paused", false, 0, { w, 0.f }))
                    app.emulator->debugger_state.paused = false;
                ImGui::PopStyleColor();
                ImGui::EndDisabled();
            }

            if(gif_recording)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 0, 0, 255));
                float w = ImGui::CalcTextSize("RECORDING").x;
                if(ImGui::Selectable("RECORDING##recording", false, 0, { w, 0.f }))
                    screen_recording_toggle(nullptr);
                ImGui::PopStyleColor();
            }

            {
                std::string info = ARDENS_OS " " ARDENS_ARCH " " ARDENS_VERSION;
                std::string v = fmt::format("{}",
                    int(std::round(ImGui::GetIO().Framerate)));
                float w = ImGui::CalcTextSize(v.c_str(), v.data() + v.size(), true).x;
                w += ImGui::GetStyle().ItemSpacing.x;
                float x = ImGui::GetContentRegionMax().x - w;
                ImGui::SetCursorPosX(x);
                ImGui::MenuItem((v + "##fps").c_str(), nullptr, nullptr, false);
                w = ImGui::CalcTextSize(info.c_str(), info.data() + info.size(), true).x;
                w += ImGui::GetStyle().ItemSpacing.x * 2;
                x -= w;
                ImGui::SetCursorPosX(x);
                float a = ImGui::GetStyle().Alpha;
                ImGui::GetStyle().Alpha = ImGui::GetStyle().DisabledAlpha;
                if(ImGui::MenuItem((info + "##version").c_str()))
                    platform_set_clipboard_text(info.c_str());
                ImGui::GetStyle().Alpha = a;
                ImGui::SetItemTooltip("%s", "Click to copy to clipboard");
            }

            ImGui::EndMainMenuBar();
        }

        if(do_settings_modal)
            ImGui::OpenPopup("Settings");
        if(do_about_modal)
            ImGui::OpenPopup("About");
#ifdef ARDENS_GDB_SERVER
        if(show_gdb_error)
        {
            ImGui::OpenPopup("GDB Server Error");
            show_gdb_error = false;
        }
        if(ImGui::BeginPopupModal("GDB Server Error", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::Text("Port %d", gdb_error_port);
            ImGui::TextUnformatted(gdb_server.error().c_str());
            if(ImGui::Button("OK")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
#endif

        if(app.emulator->core_state.cpu.decoded)
        {
            window_display(settings.open_display);
            window_display_buffer(settings.open_display_buffer);
            window_linked_secondary_arduboy(settings.open_linked_secondary_arduboy);
            window_simulation(settings.open_simulation);
            window_source(settings.open_source);
            window_disassembly(settings.open_disassembly);
            window_symbols(settings.open_symbols);
#ifdef ARDENS_ELF_DEBUG
            window_globals(settings.open_globals);
            window_locals(settings.open_locals);
#endif
            window_call_stack(settings.open_call_stack);
            window_display_internals(settings.open_display_internals);
            window_profiler(settings.open_profiler);
            window_data_space(settings.open_data_space);
            window_progmem(settings.open_progmem);
            window_fx_data(settings.open_fx_data);
            window_fx_internals(settings.open_fx_internals);
            window_eeprom(settings.open_eeprom);
            window_cpu_usage(settings.open_cpu_usage);
            window_led(settings.open_led);
            window_savefile(settings.open_savefile);
            window_serial(settings.open_serial);
            window_sound(settings.open_sound);
        }
    }
}
