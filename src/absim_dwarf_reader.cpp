#ifdef ARDENS_ELF_DEBUG

#include "absim_dwarf_reader.hpp"
#include "absim_binary_reader.hpp"
#include "absim_elf.hpp"

#include <algorithm>
#include <unordered_map>

namespace absim
{

using namespace dwarf;
using attribute_kind = dwarf_attribute::kind;

namespace
{
struct attribute_spec
{
    unsigned name, form;
    uint64_t implicit_value;
};

struct abbreviation
{
    unsigned tag;
    bool has_children;
    std::vector<attribute_spec> attributes;
};

using abbreviations = std::unordered_map<uint64_t, abbreviation>;

abbreviations read_abbreviations(std::string_view bytes, uint64_t offset)
{
    if(offset >= bytes.size()) return {};
    binary_reader reader{ bytes, size_t(offset) };
    abbreviations result;
    while(reader.remaining())
    {
        auto code = reader.uleb();
        if(code == 0) return reader.ok ? std::move(result) : abbreviations{};
        auto tag = reader.uleb();
        auto children = reader.read(1);
        if(tag == 0 || tag > UINT32_MAX || children > 1) return {};
        abbreviation entry{ unsigned(tag), children != 0, {} };
        for(;;)
        {
            auto name = reader.uleb();
            auto form = reader.uleb();
            if(!reader.ok || name > UINT32_MAX || form > UINT32_MAX) return {};
            if(name == 0 && form == 0) break;
            if(name == 0 || form == 0) return {};
            auto implicit = form == DW_FORM_implicit_const ? uint64_t(reader.sleb()) : 0;
            entry.attributes.push_back({ unsigned(name), unsigned(form), implicit });
        }
        if(!result.emplace(code, std::move(entry)).second) return {};
    }
    return {};
}

dwarf_attribute read_attribute(binary_reader& reader, dwarf_unit const& unit, attribute_spec spec)
{
    auto form = uint64_t(spec.form);
    if(form == DW_FORM_indirect) form = reader.uleb();
    dwarf_attribute attr;
    attr.name = spec.name;
    switch(form)
    {
    case DW_FORM_addr:
        attr.type = attribute_kind::address;
        attr.value = reader.read(unit.address_size);
        break;
    case DW_FORM_data1: case DW_FORM_data2: case DW_FORM_data4: case DW_FORM_data8:
        attr.type = attribute_kind::unsigned_value;
        attr.value = reader.read(form == DW_FORM_data1 ? 1 : form == DW_FORM_data2 ? 2 :
            form == DW_FORM_data4 ? 4 : 8);
        break;
    case DW_FORM_udata: case DW_FORM_flag: case DW_FORM_flag_present:
        attr.type = attribute_kind::unsigned_value;
        attr.value = form == DW_FORM_udata ? reader.uleb() :
            form == DW_FORM_flag ? reader.read(1) : 1;
        break;
    case DW_FORM_sdata: case DW_FORM_implicit_const:
        attr.type = attribute_kind::signed_value;
        attr.value = form == DW_FORM_sdata || spec.form == DW_FORM_indirect ?
            uint64_t(reader.sleb()) : spec.implicit_value;
        break;
    case DW_FORM_string:
        attr.type = attribute_kind::string;
        attr.bytes = reader.string();
        break;
    case DW_FORM_strp: case DW_FORM_line_strp: case DW_FORM_strp_sup: case DW_FORM_GNU_strp_alt:
    case DW_FORM_sec_offset:
        attr.type = attribute_kind::offset;
        attr.value = reader.read(unit.offset_size);
        break;
    case DW_FORM_strx: case DW_FORM_GNU_str_index:
    case DW_FORM_strx1: case DW_FORM_strx2: case DW_FORM_strx3: case DW_FORM_strx4:
        attr.type = attribute_kind::string_index;
        attr.value = form >= DW_FORM_strx1 && form <= DW_FORM_strx4 ?
            reader.read(unsigned(form - DW_FORM_strx1 + 1)) : reader.uleb();
        break;
    case DW_FORM_addrx: case DW_FORM_GNU_addr_index:
    case DW_FORM_addrx1: case DW_FORM_addrx2: case DW_FORM_addrx3: case DW_FORM_addrx4:
        attr.type = attribute_kind::address_index;
        attr.value = form >= DW_FORM_addrx1 && form <= DW_FORM_addrx4 ?
            reader.read(unsigned(form - DW_FORM_addrx1 + 1)) : reader.uleb();
        break;
    case DW_FORM_ref1: case DW_FORM_ref2: case DW_FORM_ref4: case DW_FORM_ref8: case DW_FORM_ref_udata:
        attr.type = attribute_kind::reference;
        attr.value = form == DW_FORM_ref_udata ? reader.uleb() :
            reader.read(1u << (form - DW_FORM_ref1));
        if(attr.value > UINT64_MAX - unit.offset) reader.fail();
        attr.value += unit.offset;
        break;
    case DW_FORM_ref_addr:
        attr.type = attribute_kind::reference;
        attr.value = reader.read(unit.version == 2 ? unit.address_size : unit.offset_size);
        break;
    case DW_FORM_block1: case DW_FORM_block2: case DW_FORM_block4:
    case DW_FORM_block: case DW_FORM_exprloc:
    {
        auto size = form == DW_FORM_block1 ? reader.read(1) :
            form == DW_FORM_block2 ? reader.read(2) :
            form == DW_FORM_block4 ? reader.read(4) : reader.uleb();
        attr.type = attribute_kind::block;
        attr.bytes = reader.take(size);
        break;
    }
    case DW_FORM_rnglistx: case DW_FORM_loclistx:
        attr.type = form == DW_FORM_rnglistx ? attribute_kind::range_index : attribute_kind::location_index;
        attr.value = reader.uleb();
        break;
    case DW_FORM_data16: reader.take(16); break;
    case DW_FORM_ref_sup4: reader.take(4); break;
    case DW_FORM_ref_sup8: case DW_FORM_ref_sig8: reader.take(8); break;
    case DW_FORM_GNU_ref_alt: reader.take(unit.offset_size); break;
    default: reader.fail(); break;
    }
    // Retain which string section an offset form addresses.
    if(form == DW_FORM_strp || form == DW_FORM_line_strp)
    {
        attr.type = form == DW_FORM_strp ? attribute_kind::string_offset : attribute_kind::line_string_offset;
    }
    return attr;
}

std::optional<uint64_t> indexed_value(std::string_view bytes, uint64_t base, uint64_t index, unsigned width)
{
    if(width == 0 || base > bytes.size() || index >= (bytes.size() - base) / width)
        return {};
    return binary_reader{ bytes, size_t(base + index * width) }.read(width);
}

std::optional<uint64_t> add_offset(uint64_t base, uint64_t offset)
{
    return offset <= UINT64_MAX - base ? std::optional<uint64_t>(base + offset) : std::nullopt;
}

bool absolute_path(std::string_view name)
{
    return !name.empty() && (name.front() == '/' || name.front() == '\\' ||
        (name.size() >= 3 && name[1] == ':' && (name[2] == '/' || name[2] == '\\')));
}

std::string path_join(std::string_view dir, std::string_view name)
{
    if(dir.empty() || absolute_path(name)) return std::string(name);
    if(name.empty()) return std::string(dir);
    std::string path(dir);
    if(path.back() != '/' && path.back() != '\\')
        path += dir.find('\\') != std::string_view::npos ? '\\' : '/';
    path += name;
    return path;
}
}

std::optional<uint64_t> dwarf_attribute::getAsUnsignedConstant() const
{
    if(type == kind::unsigned_value || (type == kind::signed_value && int64_t(value) >= 0))
        return value;
    return {};
}

std::optional<std::string_view> dwarf_attribute::getAsBlock() const
{
    if(type == kind::block) return bytes;
    return {};
}

dwarf_context::dwarf_context(avr_elf const& elf)
    : info_(elf.debug_section(".debug_info")), abbrev_(elf.debug_section(".debug_abbrev")),
      strings_(elf.debug_section(".debug_str")), line_(elf.debug_section(".debug_line")),
      line_strings_(elf.debug_section(".debug_line_str")),
      string_offsets_(elf.debug_section(".debug_str_offsets")), addresses_(elf.debug_section(".debug_addr")),
      ranges_(elf.debug_section(".debug_ranges")), locations_(elf.debug_section(".debug_loc")),
      range_lists_(elf.debug_section(".debug_rnglists")), location_lists_(elf.debug_section(".debug_loclists"))
{
    read_units();
    read_frames(elf.debug_section(".debug_frame"));

    for(auto& unit : units_)
    {
        auto root = unit_die(unit);
        auto value = [&](unsigned key) { auto a = root.find(key); return a ? a->value : 0; };
        unit.address_base = root.find(DW_AT_addr_base) ? value(DW_AT_addr_base) : value(DW_AT_GNU_addr_base);
        unit.string_base = value(DW_AT_str_offsets_base);
        unit.range_base = value(DW_AT_rnglists_base);
        unit.location_base = value(DW_AT_loclists_base);
        unit.gnu_range_base = value(DW_AT_GNU_ranges_base);
        if(auto low = root.find(DW_AT_low_pc)) unit.low_pc = attribute_address(unit, *low).value_or(0);
        if(auto stmt = root.find(DW_AT_stmt_list))
        {
            auto dir = root.find(DW_AT_comp_dir);
            read_lines(unit, stmt->value, dir ? attribute_string(unit, *dir) : std::string_view{});
        }
    }
    for(uint32_t i = 1; i < dies_.size(); ++i)
        if(dies_[i].tag == DW_TAG_subprogram)
            for(auto range : dwarf_die(this, i).getAddressRanges())
                functions_.push_back({ range, i });
    std::stable_sort(functions_.begin(), functions_.end(),
        [](auto const& a, auto const& b) { return a.range.begin < b.range.begin; });
    std::stable_sort(statements_.begin(), statements_.end(),
        [](auto const& a, auto const& b) { return a.address < b.address; });
}

void dwarf_context::read_units()
{
    binary_reader section{ info_ };
    std::unordered_map<uint64_t, abbreviations> cache;
    while(section.remaining() >= 4)
    {
        dwarf_unit unit;
        unit.offset = section.pos;
        auto reader = section.record(unit.offset_size);
        unit.version = unsigned(reader.read(2));
        if(unit.version < 2 || unit.version > 5) continue;
        uint64_t abbrev_offset;
        if(unit.version == 5)
        {
            auto unit_type = reader.read(1);
            unit.address_size = unsigned(reader.read(1));
            abbrev_offset = reader.read(unit.offset_size);
            if(unit_type != DW_UT_compile && unit_type != DW_UT_partial) continue;
        }
        else
        {
            abbrev_offset = reader.read(unit.offset_size);
            unit.address_size = unsigned(reader.read(1));
        }
        if(!reader.ok || unit.address_size == 0 || unit.address_size > 8) continue;

        auto cached = cache.find(abbrev_offset);
        if(cached == cache.end())
            cached = cache.emplace(abbrev_offset, read_abbreviations(abbrev_, abbrev_offset)).first;
        auto const& table = cached->second;
        auto content_offset = unit.offset + (unit.offset_size == 4 ? 4 : 12);
        unit.root = uint32_t(dies_.size());
        auto attr_start = attributes_.size();

        struct child_list { uint32_t parent, last; };
        std::vector<child_list> parents;
        while(reader.remaining())
        {
            auto offset = content_offset + reader.pos;
            auto code = reader.uleb();
            if(code == 0)
            {
                if(parents.empty()) break;
                parents.pop_back();
                continue;
            }
            auto abbrev = table.find(code);
            if(abbrev == table.end() || parents.size() >= 256 ||
                (parents.empty() && dies_.size() != unit.root) ||
                dies_.size() >= UINT32_MAX || attributes_.size() >= UINT32_MAX)
            {
                reader.fail();
                break;
            }
            auto const& entry = abbrev->second;
            die_record die;
            die.offset = offset;
            die.tag = entry.tag;
            die.unit = uint32_t(units_.size());
            die.attribute_begin = uint32_t(attributes_.size());
            for(auto spec : entry.attributes)
            {
                auto attribute = read_attribute(reader, unit, spec);
                if(!reader.ok) break;
                attributes_.push_back(attribute);
            }
            die.attribute_end = uint32_t(attributes_.size());
            auto index = uint32_t(dies_.size());
            if(!parents.empty())
            {
                auto& list = parents.back();
                if(list.last) dies_[list.last].sibling = index;
                else dies_[list.parent].first_child = index;
                list.last = index;
            }
            dies_.push_back(die);
            if(entry.has_children) parents.push_back({ index, 0 });
        }
        if(reader.ok && parents.empty() && dies_.size() > unit.root)
            units_.push_back(unit);
        else
        {
            dies_.resize(unit.root);
            attributes_.resize(attr_start);
        }
    }
}

dwarf_die dwarf_context::die_at(uint64_t offset) const
{
    auto it = std::lower_bound(dies_.begin() + 1, dies_.end(), offset,
        [](auto const& die, auto address) { return die.offset < address; });
    return it != dies_.end() && it->offset == offset ? dwarf_die(this, uint32_t(it - dies_.begin())) : dwarf_die{};
}

dwarf_die dwarf_context::function_at(uint64_t pc) const
{
    auto it = std::upper_bound(functions_.begin(), functions_.end(), pc,
        [](uint64_t address, auto const& entry) { return address < entry.range.begin; });
    while(it != functions_.begin())
    {
        --it;
        if(it->range.contains(pc)) return { this, it->die };
    }
    return {};
}

std::optional<dwarf_line> dwarf_context::line_at(uint64_t pc) const
{
    for(auto const& sequence : sequences_)
    {
        if(!sequence.range.contains(pc)) continue;
        auto it = std::upper_bound(sequence.rows.begin(), sequence.rows.end(), pc,
            [](uint64_t address, dwarf_line const& row) { return address < row.address; });
        if(it != sequence.rows.begin()) return *--it;
    }
    return {};
}

std::optional<uint64_t> dwarf_context::address_at(dwarf_unit const& unit, uint64_t index) const
{
    return indexed_value(addresses_, unit.address_base, index, unit.address_size);
}

std::optional<uint64_t> dwarf_context::attribute_address(dwarf_unit const& unit, dwarf_attribute attr) const
{
    if(attr.type == attribute_kind::address) return attr.value;
    if(attr.type == attribute_kind::address_index) return address_at(unit, attr.value);
    return {};
}

std::string_view dwarf_context::attribute_string(dwarf_unit const& unit, dwarf_attribute attr) const
{
    if(attr.type == attribute_kind::string) return attr.bytes;
    if(attr.type == attribute_kind::string_offset) return binary_string(strings_, attr.value);
    if(attr.type == attribute_kind::line_string_offset) return binary_string(line_strings_, attr.value);
    if(attr.type == attribute_kind::string_index)
        if(auto offset = indexed_value(string_offsets_, unit.string_base, attr.value, unit.offset_size))
            return binary_string(strings_, *offset);
    return {};
}

unsigned dwarf_die::getTag() const { return index_ ? context_->dies_[index_].tag : 0; }
uint64_t dwarf_die::getOffset() const { return index_ ? context_->dies_[index_].offset : 0; }
bool dwarf_die::hasChildren() const { return index_ && context_->dies_[index_].first_child != 0; }
dwarf_unit const* dwarf_die::unit() const
{
    return index_ ? &context_->units_[context_->dies_[index_].unit] : nullptr;
}

dwarf_die::iterator dwarf_die::begin() const
{
    return { dwarf_die(context_, index_ ? context_->dies_[index_].first_child : 0) };
}
dwarf_die::iterator dwarf_die::end() const { return { {} }; }

dwarf_die::iterator& dwarf_die::iterator::operator++()
{
    if(die.index_) die.index_ = die.context_->dies_[die.index_].sibling;
    return *this;
}

std::optional<dwarf_attribute> dwarf_die::find(unsigned name) const
{
    if(!index_) return {};
    auto const& die = context_->dies_[index_];
    for(auto i = die.attribute_begin; i < die.attribute_end; ++i)
        if(context_->attributes_[i].name == name)
            return context_->attributes_[i];
    return {};
}

dwarf_die dwarf_die::getAttributeValueAsReferencedDie(unsigned name) const
{
    if(auto attr = find(name))
        if(attr->type == attribute_kind::reference)
            return context_->die_at(attr->value);
    return {};
}

char const* dwarf_die::getShortName() const
{
    auto die = *this;
    for(unsigned depth = 0; die && depth < 64; ++depth)
    {
        if(auto name = die.find(DW_AT_name))
        {
            auto str = context_->attribute_string(*die.unit(), *name);
            if(!str.empty()) return str.data();
        }
        auto origin = die.getAttributeValueAsReferencedDie(DW_AT_abstract_origin);
        die = origin ? origin : die.getAttributeValueAsReferencedDie(DW_AT_specification);
    }
    return nullptr;
}

std::vector<dwarf_range> dwarf_die::getAddressRanges() const
{
    if(auto ranges = find(DW_AT_ranges))
    {
        std::vector<dwarf_range> result;
        for(auto const& entry : context_->read_list(*unit(), *ranges, false))
            if(entry.range) result.push_back(*entry.range);
        return result;
    }
    auto low = find(DW_AT_low_pc);
    auto high = find(DW_AT_high_pc);
    if(!low || !high) return {};
    auto start = context_->attribute_address(*unit(), *low);
    if(!start) return {};
    auto end = context_->attribute_address(*unit(), *high);
    if(!end)
        if(auto length = high->getAsUnsignedConstant())
            end = add_offset(*start, *length);
    if(end && *end > *start) return { { *start, *end } };
    return {};
}

std::vector<dwarf_location> dwarf_die::getLocations(unsigned name) const
{
    auto attr = find(name);
    if(!attr) return {};
    if(auto expr = attr->getAsBlock()) return { { {}, *expr } };
    std::vector<dwarf_location> result;
    for(auto const& entry : context_->read_list(*unit(), *attr, true))
        result.push_back({ entry.range, entry.expression });
    return result;
}

std::vector<dwarf_context::list_entry> dwarf_context::read_list(
    dwarf_unit const& unit, dwarf_attribute attr, bool locations) const
{
    auto base = std::optional<uint64_t>(unit.low_pc);
    auto offset = std::optional<uint64_t>(attr.value);
    std::vector<list_entry> result;
    if(unit.version < 5)
    {
        if(attr.type != attribute_kind::offset && attr.type != attribute_kind::unsigned_value) return {};
        auto section = locations ? locations_ : ranges_;
        if(!locations) offset = add_offset(unit.gnu_range_base, attr.value);
        if(!offset || *offset >= section.size()) return {};
        binary_reader reader{ section, size_t(*offset) };
        auto max_address = UINT64_MAX >> (64 - unit.address_size * 8);
        while(reader.remaining())
        {
            auto first = reader.read(unit.address_size);
            auto last = reader.read(unit.address_size);
            if(!reader.ok) break;
            if(first == 0 && last == 0) return result;
            if(first == max_address)
            {
                base = last;
                continue;
            }
            auto expression = locations ? reader.take(reader.read(2)) : std::string_view{};
            auto begin = add_offset(*base, first);
            auto end = add_offset(*base, last);
            if(reader.ok && begin && end && *begin < *end)
                result.push_back({ dwarf_range{ *begin, *end }, expression });
        }
        return {};
    }

    auto section = locations ? location_lists_ : range_lists_;
    if(attr.type == attribute_kind::location_index || attr.type == attribute_kind::range_index)
    {
        auto offsets_base = locations ? unit.location_base : unit.range_base;
        auto entry = indexed_value(section, offsets_base, attr.value, unit.offset_size);
        offset = entry ? add_offset(offsets_base, *entry) : std::nullopt;
    }
    else if(attr.type != attribute_kind::offset && attr.type != attribute_kind::unsigned_value)
        return {};
    if(!offset || *offset >= section.size()) return {};
    binary_reader reader{ section, size_t(*offset) };
    while(reader.remaining())
    {
        auto code = reader.read(1);
        std::optional<uint64_t> begin, end;
        bool default_location = locations && code == DW_LLE_default_location;
        if(code == 0) return result;
        if(code == DW_RLE_base_addressx)
        {
            base = address_at(unit, reader.uleb());
            continue;
        }
        if(code == (locations ? unsigned(DW_LLE_base_address) : unsigned(DW_RLE_base_address)))
        {
            base = reader.read(unit.address_size);
            continue;
        }
        if(code == DW_RLE_startx_endx)
        {
            begin = address_at(unit, reader.uleb());
            end = address_at(unit, reader.uleb());
        }
        else if(code == DW_RLE_startx_length)
        {
            begin = address_at(unit, reader.uleb());
            auto length = reader.uleb();
            if(begin) end = add_offset(*begin, length);
        }
        else if(code == DW_RLE_offset_pair)
        {
            auto first = reader.uleb();
            auto last = reader.uleb();
            if(base)
            {
                begin = add_offset(*base, first);
                end = add_offset(*base, last);
            }
        }
        else if(code == (locations ? unsigned(DW_LLE_start_end) : unsigned(DW_RLE_start_end)))
        {
            begin = reader.read(unit.address_size);
            end = reader.read(unit.address_size);
        }
        else if(code == (locations ? unsigned(DW_LLE_start_length) : unsigned(DW_RLE_start_length)))
        {
            begin = reader.read(unit.address_size);
            end = add_offset(*begin, reader.uleb());
        }
        else if(!default_location) return {};
        auto expression = locations ? reader.take(reader.uleb()) : std::string_view{};
        if(!reader.ok) break;
        if(default_location) result.push_back({ {}, expression });
        else if(begin && end && *begin < *end)
            result.push_back({ dwarf_range{ *begin, *end }, expression });
    }
    return {};
}

void dwarf_context::read_lines(dwarf_unit const& unit, uint64_t offset, std::string_view directory)
{
    if(offset >= line_.size()) return;
    binary_reader section{ line_, size_t(offset) };
    auto line_unit = unit;
    auto reader = section.record(line_unit.offset_size);
    line_unit.version = unsigned(reader.read(2));
    if(line_unit.version < 2 || line_unit.version > 5) return;
    bool v5 = line_unit.version == 5;
    if(v5)
    {
        line_unit.address_size = unsigned(reader.read(1));
        if(reader.read(1) != 0 || line_unit.address_size == 0 || line_unit.address_size > 8) return;
    }
    binary_reader header{ reader.take(reader.read(line_unit.offset_size)) };
    auto instruction_size = header.read(1);
    auto max_ops = line_unit.version >= 4 ? header.read(1) : 1;
    bool default_statement = header.read(1) != 0;
    auto line_base = int8_t(header.read(1));
    auto line_range = header.read(1);
    auto opcode_base = header.read(1);
    if(!header.ok || !reader.ok || !instruction_size || !max_ops || !line_range || !opcode_base)
        return;
    auto operands = header.take(opcode_base - 1);
    if(!header.ok) return;

    constexpr auto invalid_file = UINT32_MAX;
    std::vector<std::string> dirs;
    std::vector<uint32_t> file_indices;
    auto add_file = [&](std::string_view name, uint64_t dir)
    {
        if(name.empty() || files_.size() >= invalid_file)
        {
            file_indices.push_back(invalid_file);
            return;
        }
        auto const folder = dir < dirs.size() ? std::string_view(dirs[size_t(dir)]) : directory;
        file_indices.push_back(uint32_t(files_.size()));
        files_.push_back(path_join(folder, name));
    };
    auto read_old_file = [&](binary_reader& input, std::string_view name)
    {
        auto dir = input.uleb();
        input.uleb(); // time
        input.uleb(); // size
        if(input.ok) add_file(name, dir);
    };
    if(v5)
    {
        auto read_table = [&](bool directories)
        {
            auto column_count = header.read(1);
            std::vector<attribute_spec> columns;
            bool has_path = false;
            for(uint64_t i = 0; i < column_count && header.ok; ++i)
            {
                auto field = header.uleb();
                auto form = header.uleb();
                if(field > UINT32_MAX || form > UINT32_MAX ||
                    form == DW_FORM_implicit_const || form == DW_FORM_flag_present)
                {
                    header.fail();
                    break;
                }
                has_path |= field == DW_LNCT_path;
                columns.push_back({ unsigned(field), unsigned(form), 0 });
            }
            auto count = header.uleb();
            if(count > header.remaining() || (count && !has_path)) header.fail();
            for(uint64_t row = 0; row < count && header.ok; ++row)
            {
                std::string_view path;
                uint64_t dir = 0;
                for(auto column : columns)
                {
                    auto attr = read_attribute(header, line_unit, column);
                    if(column.name == DW_LNCT_path) path = attribute_string(line_unit, attr);
                    if(column.name == DW_LNCT_directory_index) dir = attr.value;
                }
                if(!header.ok) break;
                if(directories) dirs.push_back(path_join(directory, path));
                else add_file(path, dir);
            }
        };
        read_table(true);
        read_table(false);
    }
    else
    {
        dirs.emplace_back(directory);
        file_indices.push_back(invalid_file);
        while(header.ok)
        {
            auto dir = header.string();
            if(dir.empty()) break;
            dirs.push_back(path_join(directory, dir));
        }
        while(header.ok)
        {
            auto file = header.string();
            if(file.empty()) break;
            read_old_file(header, file);
        }
    }
    if(!header.ok) return;

    uint64_t address = 0, op_index = 0, file = 1;
    int64_t line = 1;
    bool statement = default_statement;
    std::vector<dwarf_line> rows;
    auto advance = [&](uint64_t operations)
    {
        if(operations > UINT64_MAX - op_index) { reader.fail(); return; }
        auto total = op_index + operations;
        auto instructions = total / max_ops;
        if(instructions > (UINT64_MAX - address) / instruction_size) { reader.fail(); return; }
        address += instructions * instruction_size;
        op_index = total % max_ops;
    };
    auto advance_line = [&](int64_t amount)
    {
        if((amount > 0 && line > INT64_MAX - amount) || (amount < 0 && line < INT64_MIN - amount))
            reader.fail();
        else
            line += amount;
    };
    auto emit = [&]()
    {
        if(!reader.ok) return;
        if(!rows.empty() && address < rows.back().address)
        {
            reader.fail();
            return;
        }
        auto file_index = file < file_indices.size() ? file_indices[size_t(file)] : invalid_file;
        auto line_number = line > 0 && line <= INT32_MAX ? uint32_t(line) : 0;
        rows.push_back({ address, file_index, line_number, statement });
    };
    while(reader.remaining())
    {
        auto opcode = reader.read(1);
        if(opcode >= opcode_base)
        {
            auto adjusted = opcode - opcode_base;
            advance(adjusted / line_range);
            advance_line(line_base + int64_t(adjusted % line_range));
            emit();
            continue;
        }
        switch(opcode)
        {
        case 0:
        {
            binary_reader ext{ reader.take(reader.uleb()) };
            switch(ext.read(1))
            {
            case DW_LNE_end_sequence:
                if(!rows.empty() && address > rows.front().address && address >= rows.back().address)
                {
                    uint64_t previous = UINT64_MAX;
                    for(auto const& row : rows)
                    {
                        if(row.address < address && row.address != previous && row.statement &&
                            row.line && row.file != invalid_file)
                            statements_.push_back(row);
                        previous = row.address;
                    }
                    auto begin = rows.front().address;
                    sequences_.push_back({ { begin, address }, std::move(rows) });
                }
                rows.clear();
                address = op_index = 0;
                line = 1;
                file = 1;
                statement = default_statement;
                break;
            case DW_LNE_set_address:
                address = ext.read(line_unit.address_size);
                op_index = 0;
                break;
            case DW_LNE_define_file:
                if(!v5)
                {
                    auto name = ext.string();
                    read_old_file(ext, name);
                }
                break;
            default:
                break;
            }
            if(!ext.ok) reader.fail();
            break;
        }
        case DW_LNS_copy: emit(); break;
        case DW_LNS_advance_pc: advance(reader.uleb()); break;
        case DW_LNS_advance_line: advance_line(reader.sleb()); break;
        case DW_LNS_set_file: file = reader.uleb(); break;
        case DW_LNS_negate_stmt: statement = !statement; break;
        case DW_LNS_const_add_pc: advance((255 - opcode_base) / line_range); break;
        case DW_LNS_fixed_advance_pc:
        {
            auto next = add_offset(address, reader.read(2));
            if(!next) reader.fail();
            else address = *next;
            op_index = 0;
            break;
        }
        default:
            for(unsigned n = uint8_t(operands[size_t(opcode - 1)]); n > 0 && reader.ok; --n)
                reader.uleb();
            break;
        }
    }
}

bool dwarf_expression::next(dwarf_operation& op)
{
    if(bytes_.empty() || !valid_) return false;
    binary_reader reader{ bytes_ };
    op = {};
    op.code = unsigned(reader.read(1));
    if(op.code >= DW_OP_breg0 && op.code <= DW_OP_breg31)
        op.operand[0] = uint64_t(reader.sleb());
    else if(op.code < DW_OP_lit0 || op.code > DW_OP_reg31)
    {
        switch(op.code)
        {
        case DW_OP_addr: op.operand[0] = reader.read(unit_.address_size); break;
        case DW_OP_const1u: case DW_OP_pick: case DW_OP_deref_size: case DW_OP_xderef_size:
            op.operand[0] = reader.read(1); break;
        case DW_OP_const2u: case DW_OP_call2: op.operand[0] = reader.read(2); break;
        case DW_OP_const4u: case DW_OP_call4: op.operand[0] = reader.read(4); break;
        case DW_OP_const8u: case DW_OP_const8s: op.operand[0] = reader.read(8); break;
        case DW_OP_const1s: op.operand[0] = uint64_t(int8_t(reader.read(1))); break;
        case DW_OP_const2s: case DW_OP_skip: case DW_OP_bra:
            op.operand[0] = uint64_t(int16_t(reader.read(2))); break;
        case DW_OP_const4s: op.operand[0] = uint64_t(int32_t(reader.read(4))); break;
        case DW_OP_consts: case DW_OP_fbreg: op.operand[0] = uint64_t(reader.sleb()); break;
        case DW_OP_constu: case DW_OP_regx: case DW_OP_plus_uconst: case DW_OP_piece:
        case DW_OP_addrx: case DW_OP_constx: case DW_OP_GNU_addr_index: case DW_OP_GNU_const_index:
        case DW_OP_convert: case DW_OP_reinterpret:
            op.operand[0] = reader.uleb(); break;
        case DW_OP_bregx:
            op.operand[0] = reader.uleb();
            op.operand[1] = uint64_t(reader.sleb());
            break;
        case DW_OP_bit_piece: case DW_OP_regval_type:
            op.operand[0] = reader.uleb();
            op.operand[1] = reader.uleb();
            break;
        case DW_OP_const_type:
            op.operand[0] = reader.uleb();
            op.bytes = reader.take(reader.read(1));
            break;
        case DW_OP_deref_type: case DW_OP_xderef_type:
            op.operand[0] = reader.read(1);
            op.operand[1] = reader.uleb();
            break;
        case DW_OP_call_ref: op.operand[0] = reader.read(unit_.offset_size); break;
        case DW_OP_implicit_pointer: case DW_OP_GNU_implicit_pointer:
            op.operand[0] = reader.read(unit_.offset_size);
            op.operand[1] = uint64_t(reader.sleb());
            break;
        case DW_OP_implicit_value: case DW_OP_entry_value: case DW_OP_GNU_entry_value:
            op.bytes = reader.take(reader.uleb());
            break;
        case DW_OP_deref: case DW_OP_dup: case DW_OP_drop: case DW_OP_over: case DW_OP_swap:
        case DW_OP_rot: case DW_OP_xderef: case DW_OP_abs: case DW_OP_and: case DW_OP_div:
        case DW_OP_minus: case DW_OP_mod: case DW_OP_mul: case DW_OP_neg: case DW_OP_not:
        case DW_OP_or: case DW_OP_plus: case DW_OP_shl: case DW_OP_shr: case DW_OP_shra:
        case DW_OP_xor: case DW_OP_eq: case DW_OP_ge: case DW_OP_gt: case DW_OP_le:
        case DW_OP_lt: case DW_OP_ne: case DW_OP_nop: case DW_OP_push_object_address:
        case DW_OP_form_tls_address: case DW_OP_GNU_push_tls_address: case DW_OP_call_frame_cfa:
        case DW_OP_stack_value:
            break;
        default: reader.fail(); break;
        }
    }
    valid_ = reader.ok;
    if(valid_) bytes_.remove_prefix(reader.pos);
    return valid_;
}

}
#endif
