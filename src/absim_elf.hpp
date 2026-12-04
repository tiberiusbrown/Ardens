#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace absim
{

struct avr_elf_section
{
    static constexpr uint32_t nobits = 8;

    std::string_view name;
    std::string_view contents;
    uint32_t type = 0, flags = 0, address = 0, size = 0;
    uint32_t offset = 0, link = 0, entry_size = 0;

    bool has_file_bytes() const { return type != nobits; }
};

struct avr_elf_symbol
{
    std::string_view name;
    uint32_t address, size;
    uint16_t section;
    uint8_t type, binding;
};

class avr_elf
{
public:
    explicit avr_elf(std::string_view bytes);
    std::string_view error() const { return error_; }
    size_t section_index(std::string_view name) const;
    avr_elf_section const& section(size_t index) const { return sections_[index]; }
    std::string_view debug_section(std::string_view name) const;
    uint64_t load_address(avr_elf_section const& section, uint64_t fallback) const;
    std::vector<avr_elf_symbol> symbols() const;

    static constexpr uint32_t ram_offset = 0x800000;
    static constexpr uint8_t symbol_notype = 0, symbol_object = 1, symbol_function = 2;
    static constexpr uint8_t symbol_local = 0, symbol_weak = 2;

private:
    std::string_view bytes_, error_;
    std::vector<avr_elf_section> sections_;
    uint32_t segment_offset_ = 0;
    uint16_t segment_size_ = 0, segment_count_ = 0;
};

std::string avr_symbol_name(std::string_view name);

}
