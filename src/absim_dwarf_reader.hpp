#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absim_dwarf_constants.hpp"

namespace absim
{

class avr_elf;
class dwarf_context;
struct dwarf_unit;

struct dwarf_range
{
    uint64_t begin, end;
    bool contains(uint64_t pc) const { return pc >= begin && pc < end; }
};

struct dwarf_location
{
    std::optional<dwarf_range> range;
    std::string_view expression;
};

struct dwarf_attribute
{
    enum class kind { none, unsigned_value, signed_value, address, reference, offset,
        string, string_offset, line_string_offset, block, string_index, address_index, range_index, location_index };

    unsigned name = 0;
    kind type = kind::none;
    uint64_t value = 0;
    std::string_view bytes;

    std::optional<uint64_t> getAsUnsignedConstant() const;
    std::optional<std::string_view> getAsBlock() const;
};

class dwarf_die
{
public:
    dwarf_die() = default;
    bool isValid() const { return index_ != 0; }
    explicit operator bool() const { return isValid(); }
    bool hasChildren() const;
    unsigned getTag() const;
    uint64_t getOffset() const;
    dwarf_unit const* unit() const;
    std::optional<dwarf_attribute> find(unsigned name) const;
    dwarf_die getAttributeValueAsReferencedDie(unsigned name) const;
    char const* getShortName() const;
    std::vector<dwarf_range> getAddressRanges() const;
    std::vector<dwarf_location> getLocations(unsigned name) const;

    struct iterator;
    iterator begin() const;
    iterator end() const;
    dwarf_die children() const { return *this; }

private:
    friend class dwarf_context;
    dwarf_die(dwarf_context const* context, uint32_t index) : context_(context), index_(index) {}
    dwarf_context const* context_ = nullptr;
    uint32_t index_ = 0;
};

struct dwarf_die::iterator
{
    dwarf_die die;
    dwarf_die operator*() const { return die; }
    iterator& operator++();
    bool operator!=(iterator const& other) const { return die.index_ != other.die.index_; }
};

struct dwarf_unit
{
    uint64_t offset = 0;
    uint32_t root = 0;
    unsigned version = 0, address_size = 0, offset_size = 0;
    uint64_t address_base = 0, string_base = 0, range_base = 0, location_base = 0;
    uint64_t low_pc = 0, gnu_range_base = 0;
};

struct dwarf_line
{
    uint64_t address;
    uint32_t file; // index into dwarf_context::source_paths()
    uint32_t line; // one-based
    bool statement;
};

struct dwarf_cfa_rule
{
    uint64_t reg;
    int64_t offset;
};

class dwarf_context
{
public:
    explicit dwarf_context(avr_elf const& elf);
    dwarf_die die_at(uint64_t offset) const;
    dwarf_die unit_die(dwarf_unit const& unit) const { return { this, unit.root }; }
    dwarf_die function_at(uint64_t pc) const;
    std::optional<dwarf_cfa_rule> cfa_at(uint64_t pc) const;
    std::optional<dwarf_line> line_at(uint64_t pc) const;
    std::vector<dwarf_line> const& statement_lines() const { return statements_; }
    std::vector<std::string> const& source_paths() const { return files_; }
    std::vector<dwarf_unit> const& units() const { return units_; }

private:
    friend class dwarf_die;
    struct die_record
    {
        uint64_t offset = 0;
        unsigned tag = 0;
        uint32_t unit = 0, first_child = 0, sibling = 0;
        uint32_t attribute_begin = 0, attribute_end = 0;
    };
    struct range_entry { dwarf_range range; uint32_t die; };
    struct cfa_row { dwarf_range range; dwarf_cfa_rule rule; };
    struct sequence
    {
        dwarf_range range;
        std::vector<dwarf_line> rows;
    };
    struct list_entry
    {
        std::optional<dwarf_range> range;
        std::string_view expression;
    };

    void read_units();
    void read_frames(std::string_view section);
    void read_lines(dwarf_unit const& unit, uint64_t offset, std::string_view directory);
    std::optional<uint64_t> address_at(dwarf_unit const& unit, uint64_t index) const;
    std::optional<uint64_t> attribute_address(dwarf_unit const& unit, dwarf_attribute attr) const;
    std::vector<list_entry> read_list(dwarf_unit const& unit, dwarf_attribute attr, bool locations) const;
    std::string_view attribute_string(dwarf_unit const& unit, dwarf_attribute attr) const;

    std::string_view info_, abbrev_, strings_, line_, line_strings_, string_offsets_, addresses_,
        ranges_, locations_, range_lists_, location_lists_;
    std::vector<dwarf_unit> units_;
    std::vector<die_record> dies_{ 1 }; // index zero is the invalid DIE
    std::vector<dwarf_attribute> attributes_;
    std::vector<range_entry> functions_;
    std::vector<cfa_row> cfa_rows_;
    std::vector<sequence> sequences_;
    std::vector<dwarf_line> statements_;
    std::vector<std::string> files_;
};

struct dwarf_operation
{
    unsigned code = 0;
    uint64_t operand[2]{};
    std::string_view bytes;
};

// Expressions use the address and offset sizes of the unit that supplied them.
class dwarf_expression
{
public:
    dwarf_expression(std::string_view bytes, dwarf_unit const& unit)
        : bytes_(bytes), unit_(unit) {}
    bool next(dwarf_operation& operation);
    bool valid() const { return valid_; }

private:
    std::string_view bytes_;
    dwarf_unit const& unit_;
    bool valid_ = true;
};

}
