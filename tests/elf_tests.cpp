#ifdef ARDENS_ELF_DEBUG

#include "absim.hpp"
#include "absim_binary_reader.hpp"
#include "absim_dwarf.hpp"
#include "absim_elf.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>

namespace
{
using namespace absim;
using namespace absim::dwarf;

std::string fixture(char const* name)
{
    std::ifstream input(std::string(TESTS_DIR "/avr_elf/") + name + ".elf", std::ios::binary);
    return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
}

std::string load(arduboy_t& arduboy, std::string const& bytes)
{
    std::istringstream stream(bytes);
    return arduboy.load_file("fixture.elf", stream);
}

bool check_nobits_data(arduboy_t& arduboy, std::string bytes)
{
    // Model a firmware whose linker placed a one-byte NOBITS .data in SRAM.
    avr_elf image(bytes);
    auto data = image.section_index(".data");
    if(!data) return false;
    auto phoff = binary_reader{ bytes, 28 }.read(4);
    auto shoff = binary_reader{ bytes, 32 }.read(4);
    auto phsize = binary_reader{ bytes, 42 }.read(2);
    auto shsize = binary_reader{ bytes, 46 }.read(2);
    auto write_u32 = [&](size_t field, uint32_t value)
    {
        for(unsigned i = 0; i < 4; ++i)
            bytes[field + i] = char(value >> (8 * i));
    };
    auto header = shoff + data * shsize;
    write_u32(header + 4, avr_elf_section::nobits);
    write_u32(header + 12, 0x800a0b);
    write_u32(header + 20, 1);
    auto segment = phoff + phsize;
    write_u32(segment + 8, 0x800a0b);
    write_u32(segment + 16, 0);
    write_u32(segment + 20, 1);

    if(!load(arduboy, bytes).empty()) return false;
    auto const& elf = *arduboy.program_state.elf;
    auto const& cpu = arduboy.core_state.cpu;
    return elf.data_begin == 0xa0b && elf.data_end == 0xa0c && cpu.stack_check == 0xa0c &&
        cpu.last_addr == 0x166 && cpu.prog[0x166] == 0;
}

char const* check_debug_fixture(arduboy_t& arduboy, std::string const& bytes,
    atmega32u4_t const& stripped_cpu, unsigned version)
{
    if(!load(arduboy, bytes).empty()) return "could not load debug fixture";
    auto const& elf = *arduboy.program_state.elf;
    auto const& ctx = *elf.dwarf_ctx;
    auto& cpu = arduboy.core_state.cpu;
    if(cpu.last_addr != stripped_cpu.last_addr || cpu.prog != stripped_cpu.prog)
        return "debug sections changed executable bytes";
    auto function = elf.text_symbols.find(0xee);
    if(function == elf.text_symbols.end() || function->second.name != "demo::sum(int)")
        return "missing demangled function symbol";
    auto symbol = elf.data_symbols.find(0x100);
    if(symbol == elf.data_symbols.end() || symbol->second.name != "demo::counter")
        return "missing demangled data symbol";

    auto global = elf.globals.find("object");
    if(global == elf.globals.end() || global->second.addr != 0x102 || global->second.text)
        return "incorrect global address";
    auto object_type = ctx.die_at(global->second.type);
    auto members = dwarf_members(dwarf_type(object_type));
    if(dwarf_size(object_type) != 3 || members.size() != 2 || members[0].bit_size != 3 ||
        members[1].offset != 1 || dwarf_array_bounds(dwarf_type(members[1].die)) != std::vector<uint32_t>{ 2 })
        return "incorrect global type, bitfield or array layout";
    auto sample = elf.globals.find("sample");
    if(sample == elf.globals.end() || !sample->second.text || sample->second.addr != 0xac)
        return "missing program-memory global";

    auto debug_function = ctx.function_at(0xee);
    if(!debug_function || dwarf_name(debug_function) != "sum" || debug_function.unit()->version != version)
        return "incorrect function lookup";
    auto ranges = ctx.unit_die(*debug_function.unit()).getAddressRanges();
    if(std::none_of(ranges.begin(), ranges.end(),
        [](auto const& range) { return range.contains(0xee) && !range.contains(0); }))
        return "incorrect compilation-unit range list";
    auto row = ctx.line_at(0x119);
    if(!row || row->line != 12 || row->file >= ctx.source_paths().size() ||
        ctx.source_paths()[row->file].find("fixture.cpp") == std::string::npos)
        return "incorrect source lookup between instructions";
    auto const& statements = ctx.statement_lines();
    if(std::none_of(statements.begin(), statements.end(),
        [](auto const& stmt) { return stmt.address == 0xee && stmt.line == 9; }))
        return "missing exact statement row";
    if(ctx.line_at(cpu.last_addr)) return "line sequence continued past firmware";

    auto parameter = *debug_function.begin();
    if(parameter.getTag() != DW_TAG_formal_parameter || dwarf_name(parameter) != "input")
        return "missing function parameter";
    auto locations = parameter.getLocations(DW_AT_location);
    auto location = std::find_if(locations.begin(), locations.end(),
        [](auto const& loc) { return loc.range && loc.range->contains(0xee); });
    if(location == locations.end() || location->range->contains(0x102))
        return "incorrect optimized location range";
    cpu.data[24] = 0x34;
    cpu.data[25] = 0x12;
    auto value = dwarf_evaluate_location(dwarf_type(parameter), location->expression, *parameter.unit(), cpu);
    if(value.data != std::vector<uint8_t>{ 0x34, 0x12 }) return "incorrect register pieces";

    // GCC emits a frame-base location list for DWARF 2 and call_frame_cfa for DWARF 4/5.
    cpu.data[reg::addr::SPH] = 2;
    cpu.data[reg::addr::SPL] = 0;
    cpu.data[29] = 3;
    cpu.data[28] = 0;
    for(auto [pc, expected] : { std::pair{ 0xee, 0x202 }, { 0xf0, 0x203 },
        { 0xf2, 0x204 }, { 0xf4, 0x206 }, { 0xf8, 0x306 } })
    {
        auto frame = dwarf_frame_at(ctx, debug_function, pc, cpu);
        if(frame.base != expected || frame.cfa != expected) return "incorrect frame base during prologue";
    }
    auto frame = dwarf_frame_at(ctx, debug_function, 0xf8, cpu);
    cpu.data[0x301] = 0x78;
    cpu.data[0x302] = 0x56;
    const char fbreg[] = { char(DW_OP_fbreg), 0x7b, char(DW_OP_stack_value) }; // Y + 6 - 5
    auto type = dwarf_type(parameter);
    auto& unit = *parameter.unit();
    auto stack = dwarf_evaluate_location(type, { fbreg, 2 }, unit, cpu, frame);
    auto address = dwarf_evaluate_location(type, { fbreg, 3 }, unit, cpu, frame);
    if(stack.data != std::vector<uint8_t>{ 0x78, 0x56 } ||
        address.data != std::vector<uint8_t>{ 0x01, 0x03 })
        return "incorrect frame-relative location or stack value";
    if(!dwarf_evaluate_location(type, { fbreg, 2 }, unit, cpu).data.empty())
        return "frame-relative location accepted without a frame base";

    return nullptr;
}
}

int elf_tests()
{
    using namespace absim;
    if(avr_symbol_name("_ZTV7Serial_") != "vtable for Serial_" ||
        avr_symbol_name("_ZGVZ12PluggableUSBvE3obj") != "guard variable for PluggableUSB()::obj" ||
        avr_symbol_name("_ZL6sample") != "sample")
    {
        puts("  FAIL: AVR C++ symbol demangling");
        return 1;
    }
    auto stripped = std::make_unique<arduboy_t>();
    auto arduboy = std::make_unique<arduboy_t>();
    auto const stripped_bytes = fixture("stripped");
    auto const& cpu = stripped->core_state.cpu;
    if(!load(*stripped, stripped_bytes).empty())
    {
        puts("  FAIL: stripped AVR ELF load");
        return 1;
    }
    auto const& elf = *stripped->program_state.elf;
    if(cpu.last_addr != 0x16e || elf.data_begin != 0x100 || elf.data_end != 0x108 ||
        elf.bss_begin != 0x108 || elf.bss_end != 0x10a || cpu.stack_check != 0x10a ||
        cpu.prog[0x166] != 7 || !elf.text_symbols.empty() || !elf.dwarf_ctx->units().empty())
    {
        puts("  FAIL: stripped AVR ELF image layout");
        return 1;
    }

    int result = 0;
    auto check = [&](char const* name, unsigned version)
    {
        if(auto error = check_debug_fixture(*arduboy, fixture(name), cpu, version))
        {
            printf("  FAIL: %s: %s\n", name, error);
            result = 1;
        }
    };
    check("default", 5);
    check("dwarf2", 2);
    check("dwarf4", 4);
    if(!check_nobits_data(*arduboy, stripped_bytes))
    {
        puts("  FAIL: NOBITS .data should reserve SRAM without adding flash bytes");
        result = 1;
    }

    auto damaged = fixture("default");
    {
        avr_elf image(damaged);
        auto section = image.debug_section(".debug_info");
        if(section.empty()) return 1;
        std::fill_n(damaged.begin() + (section.data() - damaged.data()), section.size(), char(0xff));
    }
    if(!load(*arduboy, damaged).empty() || !arduboy->program_state.elf->dwarf_ctx->units().empty() ||
        arduboy->core_state.cpu.prog != cpu.prog)
    {
        puts("  FAIL: malformed debug data should leave firmware loadable");
        result = 1;
    }
    auto truncated = stripped_bytes.substr(0, stripped_bytes.size() / 2);
    if(load(*arduboy, truncated).empty() || arduboy->core_state.cpu.prog != cpu.prog)
    {
        puts("  FAIL: truncated ELF should be rejected without changing flash");
        result = 1;
    }
    if(!result) puts("  PASS: AVR ELF, DWARF 2/4/5 and stripped firmware");
    return result;
}

#endif
