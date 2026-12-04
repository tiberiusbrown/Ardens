#ifdef ARDENS_ELF_DEBUG

#include "absim_dwarf_reader.hpp"
#include "absim_binary_reader.hpp"

#include <algorithm>
#include <unordered_map>

namespace absim
{
namespace
{

// .debug_frame call frame instructions, DWARF 5 section 7.24.
enum : unsigned
{
    cfa_nop = 0x00, cfa_set_loc = 0x01,
    cfa_advance_loc1 = 0x02, cfa_advance_loc2 = 0x03, cfa_advance_loc4 = 0x04,
    cfa_offset_extended = 0x05, cfa_restore_extended = 0x06,
    cfa_undefined = 0x07, cfa_same_value = 0x08, cfa_register = 0x09,
    cfa_remember_state = 0x0a, cfa_restore_state = 0x0b,
    cfa_def = 0x0c, cfa_def_register = 0x0d, cfa_def_offset = 0x0e,
    cfa_def_expression = 0x0f, cfa_expression = 0x10,
    cfa_offset_extended_sf = 0x11, cfa_def_sf = 0x12, cfa_def_offset_sf = 0x13,
    cfa_val_offset = 0x14, cfa_val_offset_sf = 0x15, cfa_val_expression = 0x16,
    cfa_gnu_args_size = 0x2e, cfa_gnu_negative_offset_extended = 0x2f,
    cfa_advance_loc = 0x40, cfa_offset = 0x80, cfa_restore = 0xc0,
};

struct frame_cie
{
    uint64_t code_alignment = 0;
    int64_t data_alignment = 0;
    unsigned address_size = 4; // AVR ELF32 addresses in version 1/3 CIEs
    std::optional<dwarf_cfa_rule> initial_rule;
};

// Only the CFA column is needed. Read past the saved-register columns.
template<class Emit>
bool read_cfi(binary_reader reader, frame_cie const& cie, std::optional<dwarf_cfa_rule>& rule,
    uint64_t start, uint64_t end, Emit emit)
{
    auto pc = start;
    std::vector<std::optional<dwarf_cfa_rule>> saved;
    auto set_pc = [&](uint64_t next)
    {
        if(next < pc || next > end) { reader.fail(); return; }
        if(rule && pc < next) emit(dwarf_range{ pc, next }, *rule);
        pc = next;
    };
    auto advance = [&](uint64_t delta)
    {
        if(delta > (end - pc) / cie.code_alignment) { reader.fail(); return; }
        set_pc(pc + delta * cie.code_alignment);
    };
    auto read_offset = [&]() -> int64_t
    {
        auto offset = reader.uleb();
        if(offset > INT64_MAX) reader.fail();
        return reader.ok ? int64_t(offset) : 0;
    };
    auto read_factored_offset = [&]() -> int64_t
    {
        auto factor = reader.sleb();
        // An AVR frame offset outside this range cannot address any AVR memory.
        if(factor < INT32_MIN || factor > INT32_MAX ||
            cie.data_alignment < INT32_MIN || cie.data_alignment > INT32_MAX)
            reader.fail();
        return reader.ok ? factor * cie.data_alignment : 0;
    };

    while(reader.remaining())
    {
        auto op = unsigned(reader.read(1));
        switch(op & 0xc0)
        {
        case cfa_advance_loc: advance(op & 0x3f); continue;
        case cfa_offset: reader.uleb(); continue;
        case cfa_restore: continue;
        default: break;
        }
        switch(op)
        {
        case cfa_nop: break;
        case cfa_set_loc: set_pc(reader.read(cie.address_size)); break;
        case cfa_advance_loc1: case cfa_advance_loc2: case cfa_advance_loc4:
            advance(reader.read(1u << (op - cfa_advance_loc1)));
            break;
        case cfa_def: case cfa_def_sf:
        {
            auto reg = reader.uleb();
            auto offset = op == cfa_def ? read_offset() : read_factored_offset();
            rule = dwarf_cfa_rule{ reg, offset };
            break;
        }
        case cfa_def_register:
        {
            auto reg = reader.uleb();
            if(rule) rule->reg = reg;
            break;
        }
        case cfa_def_offset: case cfa_def_offset_sf:
        {
            auto offset = op == cfa_def_offset ? read_offset() : read_factored_offset();
            if(rule) rule->offset = offset;
            break;
        }
        case cfa_def_expression:
            reader.take(reader.uleb());
            rule.reset(); // This CFA row is unavailable until a supported rule is established.
            break;
        case cfa_remember_state:
            saved.push_back(rule);
            break;
        case cfa_restore_state:
            if(saved.empty()) return false;
            rule = saved.back();
            saved.pop_back();
            break;
        case cfa_offset_extended: case cfa_register: case cfa_val_offset:
        case cfa_gnu_negative_offset_extended:
            reader.uleb();
            reader.uleb();
            break;
        case cfa_offset_extended_sf: case cfa_val_offset_sf:
            reader.uleb();
            reader.sleb();
            break;
        case cfa_restore_extended: case cfa_undefined: case cfa_same_value: case cfa_gnu_args_size:
            reader.uleb();
            break;
        case cfa_expression: case cfa_val_expression:
            reader.uleb();
            reader.take(reader.uleb());
            break;
        default: return false;
        }
    }
    if(reader.ok && rule && pc < end) emit(dwarf_range{ pc, end }, *rule);
    return reader.ok;
}

std::optional<frame_cie> read_cie(binary_reader reader)
{
    auto version = reader.read(1);
    if(version != 1 && version != 3 && version != 4) return {};
    if(!reader.string().empty()) return {};
    frame_cie cie;
    if(version == 4)
    {
        cie.address_size = unsigned(reader.read(1));
        if(cie.address_size == 0 || cie.address_size > 8 || reader.read(1) != 0) return {};
    }
    cie.code_alignment = reader.uleb();
    cie.data_alignment = reader.sleb();
    if(version == 1) reader.read(1); // return address register
    else reader.uleb();
    if(!reader.ok || !cie.code_alignment) return {};
    if(!read_cfi(reader, cie, cie.initial_rule, 0, UINT64_MAX,
        [](dwarf_range, dwarf_cfa_rule) {})) return {};
    return cie;
}

}

void dwarf_context::read_frames(std::string_view section)
{
    binary_reader stream{ section };
    std::unordered_map<uint64_t, frame_cie> cies;
    while(stream.remaining() >= 4)
    {
        auto entry_offset = stream.pos;
        unsigned offset_size = 0;
        auto reader = stream.record(offset_size);
        if(reader.bytes.empty()) continue;
        auto cie_offset = reader.read(offset_size);
        if(!reader.ok) continue;
        auto cie_id = offset_size == 8 ? UINT64_MAX : UINT32_MAX;
        if(cie_offset == cie_id)
        {
            if(auto cie = read_cie(reader)) cies.emplace(entry_offset, *cie);
            continue;
        }
        auto entry = cies.find(cie_offset);
        if(entry == cies.end()) continue;
        auto const& cie = entry->second;
        auto first = reader.read(cie.address_size);
        auto length = reader.read(cie.address_size);
        if(!reader.ok || !length || length > UINT64_MAX - first) continue;
        auto rule = cie.initial_rule;
        auto previous_size = cfa_rows_.size();
        if(!read_cfi(reader, cie, rule, first, first + length,
            [&](dwarf_range range, dwarf_cfa_rule cfa) { cfa_rows_.push_back({ range, cfa }); }))
            cfa_rows_.resize(previous_size);
    }
    std::stable_sort(cfa_rows_.begin(), cfa_rows_.end(),
        [](auto const& a, auto const& b) { return a.range.begin < b.range.begin; });
}

std::optional<dwarf_cfa_rule> dwarf_context::cfa_at(uint64_t pc) const
{
    auto row = std::upper_bound(cfa_rows_.begin(), cfa_rows_.end(), pc,
        [](uint64_t value, cfa_row const& entry) { return value < entry.range.begin; });
    if(row != cfa_rows_.begin() && (--row)->range.contains(pc)) return row->rule;
    return {};
}

}

#endif
