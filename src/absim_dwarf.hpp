#pragma once

#ifdef ARDENS_ELF_DEBUG

#include <string>
#include <vector>
#include <array>
#include <assert.h>

#include "absim_dwarf_reader.hpp"

namespace absim
{

struct dwarf_span
{
    uint8_t const* begin;
    uint8_t const* end;
    dwarf_span offset(size_t offset)
    {
        return { offset < size() ? begin + offset : end, end };
    }
    uint8_t operator[](size_t i) const
    {
        assert(i < size());
        return begin[i];
    }
    size_t size() const
    {
        return begin == end ? 0 : size_t(end - begin);
    }
};
template<size_t N> dwarf_span to_dwarf_span(std::array<uint8_t, N> const& a)
{
    return dwarf_span{ a.data(), a.data() + a.size() };
}
template<class... R> dwarf_span to_dwarf_span(std::vector<uint8_t, R...> const& v)
{
    return dwarf_span{ v.data(), v.data() + v.size() };
}

uint32_t dwarf_size(dwarf_die die);
std::string dwarf_name(dwarf_die die);
dwarf_die dwarf_type(dwarf_die die);

struct dwarf_member_t
{
    uint32_t offset;
    uint32_t bit_offset;
    uint32_t bit_size;
    dwarf_die die;
};
std::vector<dwarf_member_t> dwarf_members(dwarf_die die);

// on success, add member offset to addr and return true
// on failure, return false
bool dwarf_member_addr(
    uint32_t& addr, uint32_t& bit_offset, uint32_t& bit_size,
    dwarf_die die);

std::vector<uint32_t> dwarf_array_bounds(dwarf_die die);

std::vector<uint32_t> dwarf_array_index(dwarf_die die, uint32_t index);

std::string dwarf_type_string(dwarf_die die);

enum class dwarf_value_base { dec, bin, hex };

std::string dwarf_value_string(
    dwarf_die die, dwarf_span mem,
    uint32_t bit_offset = 0, uint32_t bit_size = 0,
    dwarf_value_base base = dwarf_value_base::dec);

struct dwarf_var_data
{
    std::vector<uint8_t> data;
    std::vector<uint8_t> unavailable; // mask: 1 bits mean optimized out

    // int: how many bytes
    // str: expression for those bytes
    std::vector<std::pair<int, std::string>> formulas;
};

struct dwarf_frame
{
    std::optional<uint16_t> base;
    std::optional<uint16_t> cfa;
};

dwarf_frame dwarf_frame_at(dwarf_context const& debug, dwarf_die function,
    uint64_t pc, struct atmega32u4_t const& cpu);

dwarf_var_data dwarf_evaluate_location(dwarf_die type, std::string_view loc,
    dwarf_unit const& unit, struct atmega32u4_t const& cpu, dwarf_frame frame = {});

struct dwarf_primitive_t
{
    dwarf_die die;
    uint32_t offset;
    uint32_t bit_offset;
    uint32_t bit_size;
    std::string expr;
};
// on success, find the die for the primitive member type at offset
bool dwarf_find_primitive(dwarf_die die, uint32_t offset, dwarf_primitive_t& prim);

std::string dwarf_function_args_string(dwarf_die die);

int recurse_varname(std::string& expr, uint16_t offset, dwarf_die die);

}

#endif
