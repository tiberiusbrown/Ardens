#include "imgui.h"
#include "common.hpp"

#include "ImGuiColorTextEdit/TextEditor.h"
#include "absim_dwarf.hpp"

static TextEditor editor;

static void init_texteditor()
{
    static bool did_init = false;
    if(did_init) return;

    auto lang = TextEditor::LanguageDefinition::CPlusPlus();
    editor.SetLanguageDefinition(lang);

    editor.SetReadOnly(true);
    editor.SetShowWhitespaces(false);
    editor.SetTabSize(4);
    editor.SetHandleKeyboardInputs(false);
    editor.SetHandleMouseInputs(false);
    editor.SetImGuiChildIgnored(true);

    did_init = true;
}

static void load_file_to_editor(absim::elf_data_t::source_file_t const& sf)
{
    static std::string curr_fname;
    if(curr_fname == sf.filename) return;
    if(sf.filename.empty())
    {
        curr_fname.clear();
        editor.SetText("");
        return;
    }
    curr_fname = sf.filename;

    editor.SetTextLines(sf.lines);
}

void window_source(bool& open)
{
    using namespace ImGui;
    if(!open) return;

    static uint16_t prev_pc = -1;

    SetNextWindowSize({ 400 * app.pixel_ratio, 400 * app.pixel_ratio }, ImGuiCond_FirstUseEver);
    if(Begin("Source##SourceWindow", &open)
        && app.emulator->core_state.cpu.decoded && app.emulator->program_state.elf && app.emulator->debugger_state.paused)
    {
        auto pc = app.emulator->core_state.cpu.pc;

#ifdef ARDENS_ELF_DEBUG
        init_texteditor();
        auto const& elf = *app.emulator->program_state.elf;
        auto const& dwarf = *elf.dwarf_ctx;
        auto info = dwarf.line_at(uint64_t(pc) * 2);

        if(info && info->line && info->file < dwarf.source_paths().size())
        {
            auto const& filename = dwarf.source_paths()[info->file];
            auto it = elf.source_file_names.find(filename);
            if(it != elf.source_file_names.end())
            {
                load_file_to_editor(elf.source_files[it->second]);
                editor.Render(filename.c_str());
                if(prev_pc != pc)
                    editor.SetCursorPosition({ int(info->line) - 1, 0 });
                prev_pc = pc;
            }
        }
#endif
    }
    End();
}
