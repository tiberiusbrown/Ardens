#include "common.hpp"

#include "imgui.h"

#ifdef ARDENS_ELF_DEBUG

#include "absim_dwarf.hpp"

#include <fmt/format.h>

static bool show_io = false;

constexpr int MAX_VALUE_CHARS = 64;

static std::vector<std::string> watches;

static uint32_t array_size(absim::dwarf_die& die)
{
    if(!die.hasChildren()) return 0;
    if(die.getTag() != absim::dwarf::DW_TAG_array_type) return 0;
    uint32_t n = 1;
    for(auto child : die.children())
    {
        if(child.getTag() != absim::dwarf::DW_TAG_subrange_type)
            return 0;
        if(auto tu = child.find(absim::dwarf::DW_AT_upper_bound))
            if(auto u = tu->getAsUnsignedConstant())
                n *= ((uint32_t)u.value() + 1);
    }
    return n;
}

static absim::dwarf_die remove_cv_typedefs_die(absim::dwarf_die die)
{
    for(;;)
    {
        auto tag = die.getTag();
        if(tag == absim::dwarf::DW_TAG_const_type ||
            tag == absim::dwarf::DW_TAG_volatile_type ||
            tag == absim::dwarf::DW_TAG_typedef)
        {
            die = absim::dwarf_type(die);
        }
        else
            break;
    }
    return die;
}

static bool do_var_row(
    int id,
    char const* name, bool root, bool local,
    absim::dwarf_span mem, bool text, absim::dwarf_die die,
    uint32_t bit_offset = 0, uint32_t bit_size = 0)
{
    using namespace ImGui;
    std::string t;
    bool tree = false;
    enum { T_NONE, T_STRUCT, T_ARRAY } tree_type = T_NONE;
    uint32_t n = 0;
    bool remove = false;

    auto resolved_die = remove_cv_typedefs_die(die);

    TableNextRow();

    PushID(id);

    if(TableSetColumnIndex(0))
    {
        float indent =
            GetStyle().FramePadding.x * 2.f +
            GetStyle().ItemSpacing.x +
            CalcTextSize("-").x;
        if(!local && root)
        {
            if(SmallButton("-"))
                remove = true;
            indent = 0.f;
            SameLine();
        }

        if(indent != 0.f) Indent(indent);
        auto tag = resolved_die.getTag();
        if(resolved_die.hasChildren() && (
            tag == absim::dwarf::DW_TAG_structure_type ||
            tag == absim::dwarf::DW_TAG_union_type))
        {
            tree_type = T_STRUCT;
            tree = TreeNode(name);
            if(tree) TreePop();
        }
        else if((n = array_size(resolved_die)) != 0)
        {
            tree_type = T_ARRAY;
            tree = TreeNode(name);
            if(tree) TreePop();
        }
        else
        {
            Dummy({ GetTreeNodeToLabelSpacing(), 1.f });
            SameLine(0.f, 0.f);
            TextUnformatted(name);
        }
        if(indent != 0.f) Unindent(indent);

        if(!local && IsItemHovered())
        {
            uint16_t addr = (uint16_t)(ptrdiff_t)(mem.begin -
                (text ? app.emulator->core_state.cpu.prog.data() : app.emulator->core_state.cpu.data.data()));
            BeginTooltip();
            Text("Address: 0x%04x%s", addr, text ? " [PROG]" : "");
            EndTooltip();
        }
    }

    if(TableSetColumnIndex(1))
    {
        t = dwarf_value_string(die, mem, bit_offset, bit_size);
        if(t.empty())
            TextDisabled("???");
        else
        {
            TextUnformatted(t.c_str());
            if(IsItemHovered() && BeginTooltip())
            {
                t = dwarf_value_string(die, mem, bit_offset, bit_size, absim::dwarf_value_base::hex);
                Text("Hex: %s", t.c_str());
                t = dwarf_value_string(die, mem, bit_offset, bit_size, absim::dwarf_value_base::bin);
                Text("Bin: %s", t.c_str());
                EndTooltip();
            }
        }
    }

    if(TableSetColumnIndex(2))
    {
        t = absim::dwarf_type_string(die);
        if(t.empty())
            TextDisabled("???");
        else
        {
            if(bit_size != 0)
                t += fmt::format(" : {}", bit_size);
            TextUnformatted(t.c_str());
        }
    }

    if(tree)
    {
        if(tree_type == T_STRUCT)
        {
            int child_id = 0;
			Indent(GetTreeNodeToLabelSpacing());
            for(auto const& child : absim::dwarf_members(resolved_die))
            {
                do_var_row(
                    child_id++, absim::dwarf_name(child.die).c_str(), false, local,
                    mem.offset(child.offset), text, absim::dwarf_type(child.die),
                    child.bit_offset, child.bit_size);
            }
			Unindent(GetTreeNodeToLabelSpacing());
        }
        if(tree_type == T_ARRAY)
        {
            auto type = absim::dwarf_type(resolved_die);
            auto size = absim::dwarf_size(type);
            std::string name;

            //n = std::min<uint32_t>(n, 8);

            for(uint32_t i = 0; i < n; ++i)
            {
                auto child_mem = mem.offset(i * size);
                auto v = absim::dwarf_array_index(resolved_die, i);
                if(v.empty()) continue;
                name.clear();
                for(auto n : v)
                    name += fmt::format("[{}]", n);
                //name = fmt::format("[{}]", i);
                Indent(GetTreeNodeToLabelSpacing());
                do_var_row((int)i, name.c_str(), false, local, child_mem, text, type);
                Unindent(GetTreeNodeToLabelSpacing());
            }
        }
    }
    PopID();

    return remove;
}

// return true if user wants to delete
static bool do_global(
    int id,
    std::string const& name, absim::elf_data_t::global_t const& g)
{
    using namespace ImGui;

    auto* dwarf = app.emulator->program_state.elf->dwarf_ctx.get();
    auto type = dwarf->die_at(g.type);
    if(!type) return true;

    absim::dwarf_span mem;
    if(g.text)
        mem = absim::to_dwarf_span(app.emulator->core_state.cpu.prog);
    else
        mem = absim::to_dwarf_span(app.emulator->core_state.cpu.data);

    return do_var_row(id, name.c_str(), true, false, mem.offset(g.addr), g.text, type);
}

struct local_var_t
{
    std::string name;
    uint32_t id;
    absim::dwarf_die type;
    absim::dwarf_var_data var_data;
};

static void gather_locals(
    absim::dwarf_die die, absim::atmega32u4_t const& cpu, absim::dwarf_frame frame,
    std::vector<local_var_t>& locals)
{
    if(!die.isValid()) return;

    uint64_t pc = uint64_t(cpu.pc) * 2;

    auto ranges = die.getAddressRanges();
    using namespace absim::dwarf;
    if((die.find(DW_AT_ranges) || die.find(DW_AT_low_pc)) &&
        std::none_of(ranges.begin(), ranges.end(), [pc](auto const& range) { return range.contains(pc); }))
        return;

    for(auto child : die)
    {
        auto tag = child.getTag();
        if(tag == DW_TAG_inlined_subroutine || tag == DW_TAG_lexical_block)
        {
            gather_locals(child, cpu, frame, locals);
            continue;
        }
        if(tag != DW_TAG_variable && tag != DW_TAG_formal_parameter) continue;
        auto type = absim::dwarf_type(child);
        auto locations = child.getLocations(DW_AT_location);
        // A default location applies only outside the explicit ranges.
        bool in_range = std::any_of(locations.begin(), locations.end(),
            [pc](auto const& loc) { return loc.range && loc.range->contains(pc); });
        for(auto const& loc : locations)
        {
            if(loc.range ? !loc.range->contains(pc) : in_range) continue;
            auto value = absim::dwarf_evaluate_location(type, loc.expression, *child.unit(), cpu, frame);
            if(value.data.empty()) continue;
            locals.push_back({ absim::dwarf_name(child), uint32_t(child.getOffset()), type, std::move(value) });
            break;
        }
    }
}

void window_locals(bool& open)
{
    using namespace ImGui;
    if(!open) return;
    SetNextWindowSize({ 400 * app.pixel_ratio, 400 * app.pixel_ratio }, ImGuiCond_FirstUseEver);
    ImGuiWindowFlags wflags = 0;
    if(Begin("Locals", &open, wflags) &&
        app.emulator->core_state.cpu.decoded && app.emulator->program_state.elf && app.emulator->debugger_state.paused)
    {
        auto& e = *app.emulator->program_state.elf;
        auto& dwarf = *e.dwarf_ctx;
        auto const& cpu = app.emulator->core_state.cpu;
        uint64_t pc = uint64_t(cpu.pc) * 2;

        std::vector<local_var_t> locals;
        auto function = dwarf.function_at(pc);
        if(function)
            gather_locals(function, cpu, absim::dwarf_frame_at(dwarf, function, pc, cpu), locals);

        ImGuiTableFlags flags = 0;
        flags |= ImGuiTableFlags_ScrollY;
        flags |= ImGuiTableFlags_Resizable;
        flags |= ImGuiTableFlags_RowBg;
        flags |= ImGuiTableFlags_BordersOuter;
        flags |= ImGuiTableFlags_BordersInnerV;
        if(BeginTable("##globals", 3, flags, { -1, -1 }))
        {
            TableSetupColumn("Name",
                ImGuiTableColumnFlags_WidthStretch);
            TableSetupColumn("Value",
                ImGuiTableColumnFlags_WidthStretch);
            TableSetupColumn("Type",
                ImGuiTableColumnFlags_WidthStretch);
            TableHeadersRow();

            for(auto const& local : locals)
            {
                do_var_row(
                    (int)local.id, local.name.c_str(), true, true,
                    absim::to_dwarf_span(local.var_data.data), false, local.type);
            }

            EndTable();
        }
    }
    End();
}

void window_globals(bool& open)
{
    using namespace ImGui;
    if(!open) return;
    SetNextWindowSize({ 400 * app.pixel_ratio, 400 * app.pixel_ratio }, ImGuiCond_FirstUseEver);
    ImGuiWindowFlags wflags = 0;
    if(Begin("Globals", &open, wflags) && app.emulator->core_state.cpu.decoded && app.emulator->program_state.elf)
    {
        if(Button("Add variable..."))
            OpenPopup("##addvar");
        SameLine();
        if(Button("Add PROGMEM object..."))
            OpenPopup("##addprog");
        SameLine();
        if(Button("Add IO register..."))
            OpenPopup("##addio");

        if(BeginPopup("##addvar"))
        {
            for(auto const& kv : app.emulator->program_state.elf->globals)
            {
                auto const& name = kv.first;
                auto const& g = kv.second;
                
                if(g.text || g.addr < 0x100) continue;
                if(MenuItem(name.c_str()))
                    watches.push_back(name);
            }
            EndPopup();
        }
        if(BeginPopup("##addprog"))
        {
            for(auto const& kv : app.emulator->program_state.elf->globals)
            {
                auto const& name = kv.first;
                auto const& g = kv.second;
                if(!g.text) continue;
                if(MenuItem(name.c_str()))
                    watches.push_back(name);
            }
            EndMenu();
        }
        if(BeginPopup("##addio"))
        {
            for(auto const& kv : app.emulator->program_state.elf->globals)
            {
                auto const& name = kv.first;
                auto const& g = kv.second;
                if(g.text || g.addr >= 0x100) continue;
                if(MenuItem(name.c_str()))
                    watches.push_back(name);
            }
            EndMenu();
        }

        ImGuiTableFlags flags = 0;
        flags |= ImGuiTableFlags_ScrollY;
        flags |= ImGuiTableFlags_Resizable;
        flags |= ImGuiTableFlags_RowBg;
        flags |= ImGuiTableFlags_BordersOuter;
        flags |= ImGuiTableFlags_BordersInnerV;
        if(BeginTable("##globals", 3, flags, { -1, -1 }))
        {
            TableSetupColumn("Name",
                ImGuiTableColumnFlags_WidthStretch);
            TableSetupColumn("Value",
                ImGuiTableColumnFlags_WidthStretch);
            TableSetupColumn("Type",
                ImGuiTableColumnFlags_WidthStretch);
            TableHeadersRow();

            for(size_t i = 0; i < watches.size(); ++i)
            {
                auto const& name = watches[i];
                auto it = app.emulator->program_state.elf->globals.find(name);
                if(it == app.emulator->program_state.elf->globals.end())
                {
                    watches.erase(watches.begin() + i);
                    --i;
                    continue;
                }
                auto const& g = it->second;
                bool remove = do_global((int)i, name, g);
                if(remove)
                {
                    watches.erase(watches.begin() + i);
                    --i;
                    continue;
                }
            }

            EndTable();
        }

    }
    End();
}

#endif
