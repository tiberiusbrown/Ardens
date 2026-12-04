#ifndef _SILENCE_CXX17_STRSTREAM_DEPRECATION_WARNING
#define _SILENCE_CXX17_STRSTREAM_DEPRECATION_WARNING
#endif

#include "absim.hpp"

#include <string>
#include <fstream>
#include <sstream>
#include <iterator>
#include <vector>
#include <algorithm>
#include <cctype>
#include <limits>

#include "absim_strstream.hpp"

#ifndef ARDENS_NO_ARDUBOY_FILE
#include <yyjson/yyjson.h>
#include <miniz.h>
#include <miniz_zip.h>
#endif

#ifdef ARDENS_ELF_DEBUG
#include "absim_dwarf.hpp"
#include "absim_elf.hpp"
#endif

namespace absim
{

static bool icompare(std::string const& a, std::string const& b)
{
    std::string ta = a, tb = b;
    for(char& c : ta) if(c >= 'A' && c <= 'Z') c += 'a' - 'A';
    for(char& c : tb) if(c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return ta < tb;
}

size_t elf_data_t::addr_to_disassembled_index(uint16_t addr)
{
    disassembled_instr_t temp;
    temp.addr = addr;
    auto it = std::lower_bound(
        asm_with_source.begin(),
        asm_with_source.end(),
        temp,
        [](auto const& a, auto const& b) { return a.addr < b.addr; }
    );

    auto index = std::distance(asm_with_source.begin(), it);

    return (size_t)index;
}

elf_data_t::~elf_data_t() {}

static int convert_hex_char(int c)
{
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static int get_hex_byte(std::istream& f)
{
    if(f.eof()) return -1;
    int hi = convert_hex_char(f.get());
    if(hi < 0) return -1;
    if(f.eof()) return -1;
    int lo = convert_hex_char(f.get());
    if(lo < 0) return -1;
    return lo + hi * 16;
}

struct hex_record_t
{
    uint8_t count = 0;
    uint16_t address = 0;
    uint8_t type = 0;
    std::vector<uint8_t> data;
};

static bool find_next_hex_record(std::istream& f)
{
    while(!f.eof())
    {
        if(f.get() == ':')
            return true;
    }
    return false;
}

static std::string read_hex_record(std::istream& f, hex_record_t& record)
{
    uint8_t checksum = 0;

    int count = get_hex_byte(f);
    if(count < 0)
        return "HEX bad byte count";
    checksum += (uint8_t)count;

    int addr_hi = get_hex_byte(f);
    int addr_lo = get_hex_byte(f);
    if(addr_hi < 0 || addr_lo < 0)
        return "HEX: bad address";
    checksum += (uint8_t)addr_hi;
    checksum += (uint8_t)addr_lo;

    int type = get_hex_byte(f);
    if(type < 0 || type > 5)
        return "HEX: bad type";
    checksum += (uint8_t)type;

    record.count = (uint8_t)count;
    record.address = (uint16_t)(((uint16_t)addr_hi << 8) | (uint16_t)addr_lo);
    record.type = (uint8_t)type;
    record.data.clear();
    record.data.reserve(record.count);

    for(uint8_t i = 0; i < record.count; ++i)
    {
        int data = get_hex_byte(f);
        if(data < 0)
            return "HEX: bad data";
        checksum += (uint8_t)data;
        record.data.push_back((uint8_t)data);
    }

    checksum = uint8_t(-checksum);
    int check = get_hex_byte(f);
    if(checksum != check)
        return "HEX: bad checksum";

    return "";
}

static void find_stack_check_data(atmega32u4_t& cpu, uint16_t n)
{
    if(n + 11u >= cpu.decoded_prog.size()) return;
    uint8_t first_reg;
    uint32_t val;
    auto const* i = &cpu.decoded_prog[n];
    if(i->func != INSTR_LDI) return;
    first_reg = i->dst;
    val = (uint32_t(i->src) << 8);
    i = &cpu.decoded_prog[n + 1];
    if(i->func != INSTR_LDI || i->dst != 26) return;
    i = &cpu.decoded_prog[n + 2];
    if(i->func != INSTR_LDI || i->dst != 27) return;
    i = &cpu.decoded_prog[n + 3];
    if(i->func != INSTR_LDI || i->dst != 30) return;
    i = &cpu.decoded_prog[n + 4];
    if(i->func != INSTR_LDI || i->dst != 31) return;
    i = &cpu.decoded_prog[n + 5];
    if(i->func != INSTR_RJMP || i->word != 2) return;
    i = &cpu.decoded_prog[n + 6];
    if(i->func != INSTR_LPM || i->word != 1 || i->dst != 0) return;
    i = &cpu.decoded_prog[n + 7];
    if(i->func != INSTR_LD_ST || i->dst <= 10 || i->word == 0 || i->src != 0) return;
    i = &cpu.decoded_prog[n + 8];
    if(i->func != INSTR_CPI || i->dst != 26) return;
    val |= i->src;
    i = &cpu.decoded_prog[n + 9];
    if(i->func != INSTR_CPC || i->dst != 27 || i->src != first_reg) return;
    i = &cpu.decoded_prog[n + 10];
    if(i->func != INSTR_BRBC || i->src != 1) return;
    cpu.stack_check = std::max(cpu.stack_check, val);
}

static void find_stack_check_bss(atmega32u4_t& cpu, uint16_t n)
{
    if(n + 8u >= cpu.decoded_prog.size()) return;
    uint8_t first_reg;
    uint32_t val;
    auto const* i = &cpu.decoded_prog[n];
    if(i->func != INSTR_LDI) return;
    first_reg = i->dst;
    val = (uint32_t(i->src) << 8);
    i = &cpu.decoded_prog[n + 1];
    if(i->func != INSTR_LDI || i->dst != 26) return;
    i = &cpu.decoded_prog[n + 2];
    if(i->func != INSTR_LDI || i->dst != 27) return;
    i = &cpu.decoded_prog[n + 3];
    if(i->func != INSTR_RJMP || i->word != 1) return;
    i = &cpu.decoded_prog[n + 4];
    if(i->func != INSTR_LD_ST || i->dst <= 10 || i->word == 0 || i->src != 1) return;
    i = &cpu.decoded_prog[n + 5];
    if(i->func != INSTR_CPI || i->dst != 26) return;
    val |= i->src;
    i = &cpu.decoded_prog[n + 6];
    if(i->func != INSTR_CPC || i->dst != 27 || i->src != first_reg) return;
    i = &cpu.decoded_prog[n + 7];
    if(i->func != INSTR_BRBC || i->src != 1) return;
    cpu.stack_check = std::max(cpu.stack_check, val);
}

// try to extract stack limit from disassembly
static void find_stack_check(atmega32u4_t& cpu)
{
    cpu.decode();
    cpu.stack_check = 0x100;

    uint16_t reset_instr = 0;

    {
        auto const& i = cpu.decoded_prog[0];
        if(i.func == INSTR_JMP)
            reset_instr = i.word;
        else if(i.func == INSTR_RJMP)
            reset_instr = i.word - 1;
        else
            return;
    }

    for(uint16_t n = reset_instr; n < reset_instr + 32; ++n)
    {
        if(n >= cpu.decoded_prog.size())
            return;
        find_stack_check_data(cpu, n);
        find_stack_check_bss(cpu, n);
    }
}

static std::string load_hex(arduboy_t& a, std::istream& f, bool bootloader = false)
{
    auto& cpu = a.core_state.cpu;
    if(!bootloader)
    {
        memset(&cpu.prog, 0, atmega32u4_t::PROGRAM_FLASH_BYTES);
        memset(&cpu.decoded_prog, 0, sizeof(cpu.decoded_prog));
        memset(&cpu.disassembled_prog, 0, sizeof(cpu.disassembled_prog));
        memset(&cpu.eeprom, 0xff, sizeof(cpu.eeprom));
        cpu.eeprom_modified = false;

        a.debugger_state.breakpoints.reset();
        a.debugger_state.breakpoints_rd.reset();
        a.debugger_state.breakpoints_wr.reset();
    }

    uint32_t addr_upper = 0;
    uint32_t num_records = 0;

    while(find_next_hex_record(f))
    {
        ++num_records;

        hex_record_t record;
        std::string err = read_hex_record(f, record);
        if(!err.empty())
            return err;

        uint32_t addr = record.address + (addr_upper << 16);
        if(record.type == 0)
        {
            for(size_t i = 0; i < record.data.size(); ++i)
            {
                if(addr >= 0x800000)
                    continue;
                uint32_t write_addr = addr + (uint32_t)i;
                if(write_addr >= cpu.prog.size())
                    return "Too many instructions!";
                if(!bootloader && write_addr > cpu.last_addr)
                    cpu.last_addr = (uint16_t)write_addr;
                cpu.prog[write_addr] = record.data[i];
            }
        }
        else if(record.type == 1)
        {
            if(record.count != 0)
                return "HEX: non-zero byte count at end-of-file record";
            break;
        }
        else if(record.type == 4)
        {
            addr_upper = 0;
            for(uint8_t data : record.data)
            {
                addr_upper <<= 8;
                addr_upper |= data;
            }
        }
        else if(record.type == 3)
        {
            // ignore
        }
        else
        {
            return "HEX: unsupported type";
        }
    }

    if(num_records == 0)
        return "HEX: no records found";

    if(!bootloader)
        find_stack_check(cpu);

    return "";
}

static std::string load_hex(arduboy_t& a, std::string const& fname)
{
    std::ifstream f(fname, std::ios::in);

    if(f.fail())
        return "HEX: Unable to open file";

    return load_hex(a, f);
}

#ifdef ARDENS_ELF_DEBUG
static void try_insert_symbol(elf_data_t::map_type& m, elf_data_symbol_t& sym)
{
    auto it = m.find(sym.addr);
    if(it == m.end())
    {
        m[sym.addr] = std::move(sym);
        return;
    }
    // if new is WEAK don't replace old with it
    if(sym.weak)
        return;
    auto& oldsym = it->second;
    // if new is NOTYPE and old is not NOTYPE don't replace
    if(sym.notype && !oldsym.notype)
        return;
    // if old is GLOBAL don't replace it
    if(oldsym.global)
        return;
    m[sym.addr] = std::move(sym);
}

static void add_file_to_elf(elf_data_t& elf,
    uint16_t addr, std::string const& filename, int line)
{
    if(elf.source_lines.count(addr) != 0) return;
    if(elf.source_file_names.count(filename) == 0)
    {
        // load file contents
        std::ifstream f(filename);
        if(f.fail()) return;
        int i = (int)elf.source_files.size();
        elf.source_files.resize(i + 1);
        auto& sf = elf.source_files.back();
        sf.filename = filename;
        elf.source_file_names[filename] = i;
        std::string linestr;
        while(std::getline(f, linestr))
        {
            //trim(linestr);
            sf.lines.push_back(linestr);
        }
        elf.source_lines[addr] = { i, line };
    }
    else
        elf.source_lines[addr] = { elf.source_file_names[filename], line };
}

static void load_elf_globals(
    arduboy_t& a, elf_data_t& elf, std::string const& prefix, dwarf_die die)
{
    using namespace dwarf;
    if(die.getTag() == DW_TAG_namespace || die.getTag() == DW_TAG_subprogram)
    {
        auto name = die.getTag() == DW_TAG_namespace ? dwarf_name(die) : dwarf_function_args_string(die);
        auto scope = prefix + name + "::";
        for(auto child : die)
            load_elf_globals(a, elf, scope, child);
        return;
    }
    if(die.getTag() != DW_TAG_variable) return;
    auto name = die.getShortName();
    auto type = die.getAttributeValueAsReferencedDie(DW_AT_type);
    if(!name || !type) return;

    auto qualified = prefix + name;
    std::optional<uint64_t> address;
    if(auto location = die.find(DW_AT_location))
        if(auto block = location->getAsBlock())
        {
            dwarf_expression expression(*block, *die.unit());
            dwarf_operation op;
            while(expression.next(op))
                if(op.code == DW_OP_addr)
                    address = op.operand[0];
            if(!expression.valid()) address.reset();
        }
    if(!address)
        for(auto const& symbol : elf.data_symbols)
            if(symbol.second.name == qualified)
            {
                address = avr_elf::ram_offset + symbol.second.addr;
                break;
            }
    if(!address) return;
    elf_data_t::global_t global{};
    global.type = type.getOffset();
    if(auto attr = die.find(DW_AT_decl_file))
        global.file = int(attr->getAsUnsignedConstant().value_or(0));
    if(auto attr = die.find(DW_AT_decl_line))
        global.line = int(attr->getAsUnsignedConstant().value_or(0));
    global.text = *address < avr_elf::ram_offset;
    auto offset = global.text ? *address : *address - avr_elf::ram_offset;
    auto const& cpu = a.core_state.cpu;
    if(offset >= (global.text ? cpu.prog.size() : cpu.data.size())) return;
    global.addr = uint32_t(offset);
    elf.globals[qualified] = global;
}

static void load_elf_debug(arduboy_t& a, elf_data_t& elf, dwarf_context const& debug)
{
    auto& cpu = a.core_state.cpu;
    for(auto const& row : debug.statement_lines())
        if(row.address < cpu.last_addr && row.address % 2 == 0)
            add_file_to_elf(elf, uint16_t(row.address), debug.source_paths()[row.file], int(row.line) - 1);

    // create intermixed asm with source/symbols
    {
        auto& v = elf.asm_with_source;
        for(uint16_t i = 0; i < cpu.num_instrs; ++i)
        {
            auto const& di = cpu.disassembled_prog[i];
            uint16_t addr = di.addr;
            disassembled_instr_t instr;

            if(di.type == disassembled_instr_t::OBJECT)
            {
                instr.obj_bytes = 1;
                for(int j = 0; j < di.obj_bytes; ++j)
                {
                    auto its = elf.text_symbols.find(addr + j);
                    instr.addr = addr + j;
                    if(its != elf.text_symbols.end())
                    {
                        instr.type = disassembled_instr_t::SYMBOL;
                        v.push_back(instr);
                    }
                    instr.type = disassembled_instr_t::OBJECT;
                    v.push_back(instr);
                }
                continue;
            }

            instr.addr = addr;
            auto its = elf.text_symbols.find(addr);
            if(its != elf.text_symbols.end())
            {
                instr.type = disassembled_instr_t::SYMBOL;
                v.push_back(instr);
            }
            auto it = elf.source_lines.find(addr);
            if(it != elf.source_lines.end())
            {
                instr.type = disassembled_instr_t::SOURCE;
                v.push_back(instr);
            }
            v.push_back(cpu.disassembled_prog[i]);
        }
    }

    // merge adjacent object types
    constexpr int MAX_OBJ_BYTES = 8;
    for(size_t m, n = 0; n < elf.asm_with_source.size(); ++n)
    {
        auto& i = elf.asm_with_source[n];
        if(i.type != disassembled_instr_t::OBJECT) continue;
        for(m = n + 1; m < elf.asm_with_source.size(); ++m)
        {
            auto& j = elf.asm_with_source[m];
            if(j.type != disassembled_instr_t::OBJECT) break;
            i.obj_bytes += j.obj_bytes;
            j.obj_bytes = 0;
            j.addr = i.addr + i.obj_bytes;
            if(i.obj_bytes > MAX_OBJ_BYTES)
            {
                j.obj_bytes = i.obj_bytes - MAX_OBJ_BYTES;
                i.obj_bytes = MAX_OBJ_BYTES;
                j.addr = i.addr + i.obj_bytes;
                break;
            }
        }
        auto bytes = i.obj_bytes;
        {
            elf.asm_with_source.erase(
                elf.asm_with_source.begin() + (n + 1),
                elf.asm_with_source.begin() + m);
        }
        if(bytes == 0)
        {
            elf.asm_with_source.erase(elf.asm_with_source.begin() + n);
            --n;
        }
    }

    // track globals
    for(auto const& unit : debug.units())
        for(auto die : debug.unit_die(unit))
            load_elf_globals(a, elf, "", die);
}

static std::string load_elf(arduboy_t& a, std::istream& f)
{
    auto elf_ptr = std::make_unique<elf_data_t>();
    auto& elf = *elf_ptr;
    elf.fdata.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    avr_elf image(elf.fdata);
    if(!image.error().empty()) return std::string(image.error());

    auto& cpu = a.core_state.cpu;
    auto text_index = image.section_index(".text");
    auto data_index = image.section_index(".data");
    auto bss_index = image.section_index(".bss");
    if(!text_index) return "ELF: No .text section";
    auto const& text = image.section(text_index);
    auto const& data = image.section(data_index);
    auto const& bss = image.section(bss_index);
    auto text_load = image.load_address(text, text.address);
    if(text.contents.size() != text.size || text_load > cpu.prog.size() ||
        text.size > cpu.prog.size() - text_load)
        return "ELF: invalid .text section";
    // A linker script may emit .data as NOBITS when it only reserves SRAM.
    auto text_end = text_load + text.size;
    auto data_size = data.has_file_bytes() ? data.size : 0;
    auto data_load = data_size ? image.load_address(data, text_end) : text_end;
    if(data.contents.size() != data_size || data_load > cpu.prog.size() ||
        data_size > cpu.prog.size() - data_load || data_load < text_end)
        return "ELF: invalid .data load address";

    auto ram_bounds = [&](avr_elf_section const& section, uint16_t& begin, uint16_t& end)
    {
        if(section.address < avr_elf::ram_offset) return false;
        auto start = section.address - avr_elf::ram_offset;
        if(start > cpu.data.size() || section.size > cpu.data.size() - start) return false;
        begin = uint16_t(start);
        end = uint16_t(start + section.size);
        return true;
    };
    if(data_index && !ram_bounds(data, elf.data_begin, elf.data_end)) return "ELF: invalid .data bounds";
    if(bss_index && !ram_bounds(bss, elf.bss_begin, elf.bss_end)) return "ELF: invalid .bss bounds";

    a.debugger_state.breakpoints = {};
    a.debugger_state.breakpoints_rd = {};
    a.debugger_state.breakpoints_wr = {};
    cpu.prog.fill(0);
    cpu.decoded_prog.fill({});
    cpu.disassembled_prog.fill({});
    cpu.stack_check = std::max<uint32_t>({ 0x100, elf.data_end, elf.bss_end });
    if(!text.contents.empty())
        memcpy(cpu.prog.data() + text_load, text.contents.data(), text.contents.size());
    if(!data.contents.empty())
        memcpy(cpu.prog.data() + data_load, data.contents.data(), data.contents.size());
    cpu.last_addr = uint16_t(data_load + data_size);
    cpu.decode();

    for(auto const& symbol : image.symbols())
    {
        if(symbol.section != text_index && symbol.section != data_index && symbol.section != bss_index)
            continue;
        if(symbol.type != avr_elf::symbol_notype && symbol.type != avr_elf::symbol_object &&
            symbol.type != avr_elf::symbol_function)
            continue;

        bool is_text = symbol.section == text_index;
        auto addr = uint64_t(symbol.address);
        if(!is_text)
        {
            if(addr < avr_elf::ram_offset) continue;
            addr -= avr_elf::ram_offset;
        }
        auto limit = is_text ? cpu.prog.size() : cpu.data.size();
        if(addr >= limit || symbol.size > limit - addr) continue;

        elf_data_symbol_t sym{};
        sym.name = avr_symbol_name(symbol.name);
        sym.addr = uint16_t(addr);
        sym.size = uint16_t(symbol.size);
        sym.global = symbol.binding != avr_elf::symbol_local;
        sym.weak = symbol.binding == avr_elf::symbol_weak;
        sym.notype = symbol.type == avr_elf::symbol_notype;
        sym.object = symbol.type == avr_elf::symbol_object;
        try_insert_symbol(is_text ? elf.text_symbols : elf.data_symbols, sym);
    }

    // assign incrementing color indices to data and text symbols
    {
        uint16_t index = 0;
        for(auto& sym : elf.data_symbols)
            sym.second.color_index = index++;
    }
    {
        uint16_t index = 0;
        for(auto& sym : elf.text_symbols)
            if(sym.second.object)
                sym.second.color_index = index++;
    }

    // sort symbols by name
    for(auto const& kv : elf.text_symbols)
        elf.text_symbols_sorted.push_back(kv.first);
    for(auto const& kv : elf.data_symbols)
        elf.data_symbols_sorted.push_back(kv.first);
    for(auto const& kv : elf.data_symbols)
        elf.data_symbols_sorted_size.push_back(kv.first);
    std::sort(elf.text_symbols_sorted.begin(), elf.text_symbols_sorted.end(),
        [&](uint16_t a, uint16_t b) { return icompare(elf.text_symbols[a].name, elf.text_symbols[b].name); });
    std::sort(elf.data_symbols_sorted.begin(), elf.data_symbols_sorted.end(),
        [&](uint16_t a, uint16_t b) { return icompare(elf.data_symbols[a].name, elf.data_symbols[b].name); });
    std::sort(elf.data_symbols_sorted_size.begin(), elf.data_symbols_sorted_size.end(),
        [&](uint16_t a, uint16_t b) { return elf.data_symbols[a].size > elf.data_symbols[b].size; });

    // note object text symbols in disassembly
    for(auto const& kv : elf.text_symbols)
    {
        auto const& sym = kv.second;
        if(!sym.object) continue;
        auto addr = sym.addr;
        auto addr_end = addr + sym.size;
        while(addr < addr_end)
        {
            auto i = cpu.addr_to_disassembled_index(addr & ~1);
            cpu.disassembled_prog[i].type = disassembled_instr_t::OBJECT;
            cpu.disassembled_prog[i].obj_bytes = (
                instr_is_two_words(cpu.decoded_prog[addr / 2]) ? 4 : 2);
            addr += 2;
        }
    }

    elf.dwarf_ctx = std::make_unique<dwarf_context>(image);
    load_elf_debug(a, elf, *elf.dwarf_ctx);
    a.program_state.elf = std::move(elf_ptr);
    return {};
}

#endif

static bool fx_payload_too_large(size_t fxdata_size, size_t fxsave_size)
{
    w25q128_t::fx_data_save_layout_t layout{};
    return !w25q128_t::make_data_save_layout(
        fxdata_size, fxsave_size, layout);
}

static std::string load_bin(arduboy_t& a, std::istream& f, bool save)
{
    auto& d = save ? a.program_state.fxsave : a.program_state.fxdata;
    d = std::vector<uint8_t>(
        (std::istreambuf_iterator<char>(f)),
        std::istreambuf_iterator<char>());
    if(fx_payload_too_large(a.program_state.fxdata.size(), a.program_state.fxsave.size()))
        return "BIN: FX data too large";

    // analyze data to determine if the binfile was a flashcart
    a.program_state.flashcart_loaded = false;
    if(save) goto not_flashcart;

    if(d.size() < 1024) goto not_flashcart;
    if(0 != memcmp(d.data() + 0x00, "ARDUBOY", 8)) goto not_flashcart;
    if(d[8] != 0xff) goto not_flashcart;
    if(d[9] != 0xff) goto not_flashcart;
    for(int i = 0x0f; i < 0x39; ++i)
        if(d[i] != 0xff) goto not_flashcart;
    if(0 != memcmp(d.data() + 0x39, "Bootloader", 10)) goto not_flashcart;
    a.program_state.flashcart_loaded = true;

not_flashcart:
    return "";
}

static std::string load_bin(arduboy_t& a, std::string const& fname, bool save)
{
    std::ifstream f(fname, std::ios::binary);
    if(f.fail())
        return "BIN: Unable to open file";
    return load_bin(a, f, save);
}

#ifndef ARDENS_NO_ARDUBOY_FILE

static constexpr size_t ARDUBOY_INFO_JSON_MAX_BYTES = 1024 * 1024;
static constexpr size_t ARDUBOY_HEX_MAX_BYTES = 512 * 1024;

static bool zip_uncomp_size_too_large(mz_uint64 uncomp_size, size_t max_size)
{
    return
        uncomp_size > max_size ||
        uncomp_size > (mz_uint64)std::numeric_limits<size_t>::max();
}

static std::string extract_zip_file(
    mz_zip_archive* z,
    char const* filename,
    char const* missing_error,
    char const* stat_error,
    char const* too_large_error,
    char const* extract_error,
    size_t max_size,
    std::vector<uint8_t>& out)
{
    int i = mz_zip_reader_locate_file(z, filename, nullptr, 0);
    if(i == -1)
        return missing_error;

    mz_zip_archive_file_stat stat{};
    if(MZ_FALSE == mz_zip_reader_file_stat(z, i, &stat))
        return stat_error;

    if(zip_uncomp_size_too_large(stat.m_uncomp_size, max_size))
        return too_large_error;

    out.resize((size_t)stat.m_uncomp_size);
    if(MZ_FALSE == mz_zip_reader_extract_to_mem(
        z, i, out.empty() ? nullptr : out.data(), out.size(), 0))
    {
        return extract_error;
    }

    return "";
}

static std::string load_arduboy(arduboy_t& a, std::istream& f)
{
    std::vector<uint8_t> fdata(
        (std::istreambuf_iterator<char>(f)),
        std::istreambuf_iterator<char>());

    struct zip_t
    {
        mz_zip_archive z = {};
        ~zip_t() { mz_zip_reader_end(&z); }
    };
    zip_t zip;
    auto* z = &zip.z;
    if(MZ_FALSE == mz_zip_reader_init_mem(z, fdata.data(), fdata.size(), 0))
        return "ARDUBOY: could not open archive";

    std::vector<uint8_t> info;
    {
        auto err = extract_zip_file(
            z,
            "info.json",
            "ARDUBOY: No info.json file",
            "ARDUBOY: could not stat info.json",
            "ARDUBOY: info.json too large",
            "ARDUBOY: could not extract info.json",
            ARDUBOY_INFO_JSON_MAX_BYTES,
            info);
        if(!err.empty()) return err;
    }

    yyjson_read_err json_err{};
    yyjson_doc* doc;
    {
        // yyjson doesn't like BOM
        char* raw_info = (char*)info.data();
        size_t raw_size = info.size();
        if(raw_size >= 3 &&
            raw_info[0] == (char)0xef &&
            raw_info[1] == (char)0xbb &&
            raw_info[2] == (char)0xbf)
        {
            raw_size -= 3;
            raw_info += 3;
        }
        doc = yyjson_read_opts(raw_info, raw_size,
            YYJSON_READ_STOP_WHEN_DONE |
            YYJSON_READ_ALLOW_TRAILING_COMMAS |
            YYJSON_READ_ALLOW_COMMENTS |
            0,
            nullptr,
            &json_err);
    }
    if(!doc)
        return std::string("ARDUBOY: ") + json_err.msg;

    struct doc_deleter {
        yyjson_doc* doc;
        ~doc_deleter() { yyjson_doc_free(doc); }
    } doc_deleter_obj = { doc };

    yyjson_val* root = yyjson_doc_get_root(doc);
    yyjson_val* bins = yyjson_obj_get(root, "binaries");
    if(!bins)
        return "ARDUBOY: info.json missing 'binaries'";
    if(!yyjson_is_arr(bins))
        return "ARDUBOY: 'binaries' not array";
    yyjson_val* bin = yyjson_arr_get_first(bins);
    if(!bin)
        return "ARDUBOY: empty 'binaries'";
    yyjson_val* hexfile = yyjson_obj_get(bin, "filename");
    if(!hexfile)
        return "ARDUBOY: primary binary missing 'filename'";
    if(!yyjson_is_str(hexfile))
        return "ARDUBOY: primary binary filename not string type";

    a.program_state.title.clear();
    yyjson_val* title = yyjson_obj_get(root, "title");
    if(title && yyjson_is_str(title))
        a.program_state.title = yyjson_get_str(title);

    std::vector<uint8_t> data;
    {
        auto err = extract_zip_file(
            z,
            yyjson_get_str(hexfile),
            "ARDUBOY: missing hex file indicated in info.json",
            "ARDUBOY: could not stat hex file",
            "ARDUBOY: hex file too large",
            "ARDUBOY: could not extract hex file",
            ARDUBOY_HEX_MAX_BYTES,
            data);
        if(!err.empty()) return err;
    }

    {
        std::stringstream ss(std::string(data.begin(), data.end()));
        std::string err = load_hex(a, ss);
        if(!err.empty()) return err;
    }

    a.program_state.orientation.clear();
    {
        // optional display orientation: string ("cw", "180", ...) or integer (0-3, 90, 180, 270)
        yyjson_val* ori = yyjson_obj_get(root, "orientation");
        if(!ori) ori = yyjson_obj_get(root, "ori");
        if(ori && yyjson_is_str(ori))
            a.program_state.orientation = yyjson_get_str(ori);
        else if(ori && yyjson_is_int(ori))
            a.program_state.orientation = std::to_string(yyjson_get_int(ori));
    }

    a.program_state.fxdata.clear();
    a.program_state.fxsave.clear();
    a.program_state.device_type.clear();
    yyjson_val* device = yyjson_obj_get(bin, "device");
    if(device && yyjson_is_str(device))
        a.program_state.device_type = yyjson_get_str(device);
    yyjson_val* binfile = yyjson_obj_get(bin, "flashdata");
    if(binfile)
    {
        if(!yyjson_is_str(binfile))
            return "ARDUBOY: FX data filename not string type";

        {
            auto err = extract_zip_file(
                z,
                yyjson_get_str(binfile),
                "ARDUBOY: missing FX data file indicated in info.json",
                "ARDUBOY: could not stat FX data file",
                "ARDUBOY: FX data file too large",
                "ARDUBOY: could not extract FX data file",
                w25q128_t::DATA_BYTES,
                a.program_state.fxdata);
            if(!err.empty()) return err;
        }

        // check for save bin
        yyjson_val* savefile = yyjson_obj_get(bin, "flashsave");
        if(savefile)
        {
            if(!yyjson_is_str(savefile))
                return "ARDUBOY: FX save filename not string type";

            {
                w25q128_t::fx_data_save_layout_t layout{};
                if(!w25q128_t::make_data_save_layout(
                    a.program_state.fxdata.size(), 0, layout))
                {
                    return "ARDUBOY: FX data file too large";
                }

                auto err = extract_zip_file(
                    z,
                    yyjson_get_str(savefile),
                    "ARDUBOY: missing FX save file indicated in info.json",
                    "ARDUBOY: could not stat FX save file",
                    "ARDUBOY: FX save file too large",
                    "ARDUBOY: could not extract FX save file",
                    layout.data_offset,
                    a.program_state.fxsave);
                if(!err.empty()) return err;
            }
        }

        if(fx_payload_too_large(a.program_state.fxdata.size(), a.program_state.fxsave.size()))
            return "BIN: FX data too large";
    }
    else
    {
        // this game has no FX data.
        // erase any existing data to ensure correct game hash
        a.peripherals.fx.erase_all_data();
    }

    return "";
}

static std::string load_arduboy(arduboy_t& a, std::string const& fname)
{
    std::ifstream f(fname, std::ios::binary);
    if(f.fail())
        return "ARDUBOY: Unable to open file";
    return load_arduboy(a, f);
}
#endif

enum class load_file_type_t
{
    UNKNOWN,
    SAVE,
    HEX,
    BIN,
    ELF,
    ARDUBOY,
    SNAPSHOT,
};

static std::string strip_url_query(std::string const& filename)
{
    auto query = filename.find_first_of("?#");
    return query == std::string::npos ? filename : filename.substr(0, query);
}

static std::string lowercase_ascii(std::string str)
{
    for(char& c : str)
        if(c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    return str;
}

static std::string file_extension(std::string const& filename)
{
    auto without_query = strip_url_query(filename);
    auto slash = without_query.find_last_of("/\\");
    auto dot = without_query.find_last_of('.');
    if(dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return "";
    return lowercase_ascii(without_query.substr(dot));
}

static load_file_type_t detect_load_file_type(std::string const& filename)
{
    auto ext = file_extension(filename);
    if(ext == ".save") return load_file_type_t::SAVE;
    if(ext == ".hex") return load_file_type_t::HEX;
    if(ext == ".bin") return load_file_type_t::BIN;
#ifdef ARDENS_ELF_DEBUG
    if(ext == ".elf") return load_file_type_t::ELF;
#endif
#ifndef ARDENS_NO_ARDUBOY_FILE
    if(ext == ".arduboy") return load_file_type_t::ARDUBOY;
#endif
#ifndef ARDENS_NO_SNAPSHOTS
    if(ext == ".snapshot") return load_file_type_t::SNAPSHOT;
#endif
    return load_file_type_t::UNKNOWN;
}

// returns true if fx usage detected
static bool check_for_fx_usage_in_prog_helper(arduboy_t& a, uint8_t fxport, uint8_t fxbit)
{
    // analyze instructions to detect FX usage.
    // if none, erase FX data to ensure correct game hash
    bool found_sbi = false;
    bool found_cbi = false;
    auto const& p = a.core_state.cpu.decoded_prog;
    for(size_t i = 0; i < p.size(); ++i)
    {

        // check for instruction sequence in FX::begin
        //     lpm  r18, Z+
        //     lpm  r19, Z+
        //     lpm  r21, Z+
        //     lpm  r20, Z+
        //     subi r18, 0x18
        //     sbci r19, 0x95
        //     brne .+2
        if(i + 6 < p.size() &&
            p[i + 0].func == INSTR_LPM  && p[i + 0].word == 1 && p[i + 0].dst == 18 &&
            p[i + 1].func == INSTR_LPM  && p[i + 1].word == 1 && p[i + 1].dst == 19 &&
            p[i + 2].func == INSTR_LPM  && p[i + 2].word == 1 && p[i + 2].dst == 21 &&
            p[i + 3].func == INSTR_LPM  && p[i + 3].word == 1 && p[i + 3].dst == 20 &&
            p[i + 4].func == INSTR_SUBI && p[i + 4].dst == 18 && p[i + 4].src == 0x18 &&
            p[i + 5].func == INSTR_SBCI && p[i + 5].dst == 19 && p[i + 5].src == 0x95 &&
            p[i + 6].func == INSTR_BRBC && p[i + 6].src == 1  && p[i + 6].word == 1 &&
            true)
        {
            return true;
        }

        // check for BOTH cbi/sbi %[fxport], %[fxbit]
        {
            auto const& di = p[i];
            if(di.dst == fxport && di.src == fxbit)
            {
                if(di.func == INSTR_CBI) found_cbi = true;
                if(di.func == INSTR_SBI) found_sbi = true;
            }
            if(found_cbi && found_sbi)
                return true;
        }
    }
    a.peripherals.fx.erase_all_data();
    return false;
}

static void check_for_fx_usage_in_prog(arduboy_t& a)
{
    if(check_for_fx_usage_in_prog_helper(a, reg::addr::PORTD, reg::bit::PORTD::PORTD1))
    {
        a.program_state.device_type = "ArduboyFX";
        return;
    }
    else if(check_for_fx_usage_in_prog_helper(a, reg::addr::PORTE, reg::bit::PORTE::PORTE2))
    {
        a.program_state.device_type = "ArduboyMini";
        return;
    }
    else if(check_for_fx_usage_in_prog_helper(a, reg::addr::PORTD, reg::bit::PORTD::PORTD2))
    {
        a.program_state.device_type = "ArduboyFXDevKit";
        return;
    }
}

std::string arduboy_t::load_bootloader_hex(std::istream& f)
{
    return load_hex(*this, f, true);
}

std::string arduboy_t::load_bootloader_hex(uint8_t const* data, size_t size)
{
    istrstream f((char const*)data, (int)size);
    return load_bootloader_hex(f);
}

std::string arduboy_t::load_flashcart_zip(uint8_t const* data, size_t size)
{
    auto& cpu = core_state.cpu;
    auto& fx = peripherals.fx;
    auto& fxdata = program_state.fxdata;
    auto& fxsave = program_state.fxsave;
    auto& flashcart_loaded = program_state.flashcart_loaded;

    cpu.program_loaded = false;
    fxdata.clear();
    fxsave.clear();
    fx.erase_all_data();
    reset();

    struct zip_t
    {
        mz_zip_archive z = {};
        ~zip_t() { mz_zip_reader_end(&z); }
    };
    zip_t zip;
    auto* z = &zip.z;
    if(MZ_FALSE == mz_zip_reader_init_mem(z, data, size, 0))
        return "FLASHCART: could not open archive";

    if(0 == mz_zip_reader_get_num_files(z))
        return "FLASHCART: no file in archive";

    mz_zip_archive_file_stat stat{};
    if(MZ_FALSE == mz_zip_reader_file_stat(z, 0, &stat))
        return "FLASHCART: could not stat file";

    if(stat.m_uncomp_size > fx.DATA_BYTES)
        return "FLASHCART: data file too large";

    std::vector<uint8_t> fdata;
    fdata.resize((size_t)stat.m_uncomp_size);
    if(MZ_FALSE == mz_zip_reader_extract_to_mem(z, 0, fdata.data(), fdata.size(), 0))
        return "FLASHCART: could not extract data file";

    istrstream f((char const*)fdata.data(), (int)fdata.size());
    auto r = load_bin(*this, f, false);
    if(!r.empty()) return r;

    if(!flashcart_loaded)
        return "FLASHCART: not a valid flashcart";

    cpu.program_loaded = true;
    reload_fx();

    // add instruction to jump to bootloader
    uint16_t w0 = 0x940c;
    uint16_t w1 = cpu.bootloader_address();
    cpu.prog[0] = uint8_t(w0 >> 0);
    cpu.prog[1] = uint8_t(w0 >> 8);
    cpu.prog[2] = uint8_t(w1 >> 0);
    cpu.prog[3] = uint8_t(w1 >> 8);

    reset();

    return "";
}

std::string arduboy_t::load_file(char const* filename, std::istream& f, bool save)
{
    auto& cpu = core_state.cpu;
    auto& flashcart_loaded = program_state.flashcart_loaded;
    auto& elf = program_state.elf;
    auto& device_type = program_state.device_type;
    auto& prog_filename = program_state.prog_filename;
    auto& prog_filedata = program_state.prog_filedata;
    auto& savedata_dirty = save_data_state.dirty;

    if(f.fail())
        return "Failed to open file";

    std::string fname(filename);
    std::string r;
    auto type = detect_load_file_type(fname);

    switch(type)
    {
    case load_file_type_t::SAVE:
        if(cpu.decoded)
        {
            reset();
            if(load_savedata(f))
                savedata_dirty = true;
        }
        return "";

    case load_file_type_t::HEX:
        flashcart_loaded = false;
        reset();
        elf.reset();
        device_type.clear();
        r = load_hex(*this, f);
        if(r.empty())
        {
            check_for_fx_usage_in_prog(*this);
            cpu.program_loaded = true;
        }
        reset();
        break;

    case load_file_type_t::BIN:
        reset();
        r = load_bin(*this, f, save);
        reload_fx();
        if(flashcart_loaded)
        {
            // add instruction to jump to bootloader
            uint16_t w0 = 0x940c;
            uint16_t w1 = cpu.bootloader_address();
            cpu.prog[0] = uint8_t(w0 >> 0);
            cpu.prog[1] = uint8_t(w0 >> 8);
            cpu.prog[2] = uint8_t(w1 >> 0);
            cpu.prog[3] = uint8_t(w1 >> 8);
            cpu.program_loaded = true;
            reset();
        }
        return r;

#ifdef ARDENS_ELF_DEBUG
    case load_file_type_t::ELF:
        flashcart_loaded = false;
        reset();
        device_type.clear();
        r = load_elf(*this, f);
        if(r.empty())
        {
            check_for_fx_usage_in_prog(*this);
            cpu.program_loaded = true;
        }
        reset();
        break;
#endif

#ifndef ARDENS_NO_ARDUBOY_FILE
    case load_file_type_t::ARDUBOY:
        flashcart_loaded = false;
        reset();
        elf.reset();
        device_type.clear();
        r = load_arduboy(*this, f);
        reload_fx();
        if(r.empty())
            cpu.program_loaded = true;
        reset();
        break;
#endif

#ifndef ARDENS_NO_SNAPSHOTS
    case load_file_type_t::SNAPSHOT:
        r = load_snapshot(f);
        return r;
#endif

    case load_file_type_t::UNKNOWN:
        return "Unsupported file type";
    }

    if(r.empty())
    {
        f.clear();
        f.seekg(0);
        prog_filename = filename;
        prog_filedata = std::vector<uint8_t>(
            (std::istreambuf_iterator<char>(f)),
            std::istreambuf_iterator<char>());
        reload_fx();
    }

    return r;
}

}
