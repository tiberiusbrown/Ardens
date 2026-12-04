#ifdef ARDENS_ELF_DEBUG

#include "absim_dwarf.hpp"

#include <fmt/format.h>

namespace absim
{

std::vector<dwarf_member_t> dwarf_members(dwarf_die die)
{
    using namespace dwarf;

    std::vector<dwarf_member_t> r;

    if(die.getTag() != DW_TAG_structure_type && die.getTag() != DW_TAG_union_type)
        return r;

    for(auto child : die)
    {
        if(child.getTag() != DW_TAG_member) continue;
        uint32_t offset = 0;
        uint32_t bit_offset = 0;
        uint32_t bit_size = 0;
        if(!dwarf_member_addr(offset, bit_offset, bit_size, child)) continue;
        if(dwarf_name(child).empty())
        {
            // anonymous union
            auto type = dwarf_type(child);
            if(!type.isValid()) continue;
            if(type.getTag() == DW_TAG_union_type)
            {
                for(auto gchild : type)
                {
                    if(gchild.getTag() != DW_TAG_member) continue;
                    r.push_back({ offset, bit_offset, bit_size, gchild });
                }
            }
            // anonymous struct
            if(type.getTag() == DW_TAG_structure_type)
            {
                for(auto gchild : type)
                {
                    if(gchild.getTag() != DW_TAG_member) continue;
                    uint32_t toff = offset;
                    if(!dwarf_member_addr(toff, bit_offset, bit_size, gchild)) continue;
                    r.push_back({ toff, bit_offset, bit_size, gchild });
                }
            }
            continue;
        }
        r.push_back({ offset, bit_offset, bit_size, child });
    }

    return r;
}

bool dwarf_member_addr(
    uint32_t& addr, uint32_t& bit_offset, uint32_t& bit_size,
    dwarf_die die)
{
    using namespace dwarf;
    if(auto a = die.find(DW_AT_bit_size))
        if(auto v = a->getAsUnsignedConstant())
        {
            if(*v > 64) return false;
            bit_size = uint32_t(*v);
        }
    if(bit_size)
    {
        if(auto attr = die.find(DW_AT_data_bit_offset))
            if(auto offset = attr->getAsUnsignedConstant())
            {
                if(*offset / 8 > UINT32_MAX - addr) return false;
                addr += uint32_t(*offset / 8);
                bit_offset = uint32_t(*offset % 8);
                return true;
            }
        if(auto attr = die.find(DW_AT_bit_offset))
            if(auto offset = attr->getAsUnsignedConstant())
            {
                auto bits = uint64_t(dwarf_size(die)) * 8;
                if(*offset > bits || bit_size > bits - *offset || bits > UINT32_MAX) return false;
                bit_offset = uint32_t(bits - *offset - bit_size);
            }
    }
    if(auto tloc = die.find(absim::dwarf::DW_AT_data_member_location))
    {
        if(auto offset = tloc->getAsUnsignedConstant())
        {
            if(*offset > UINT32_MAX - addr) return false;
            addr += uint32_t(*offset);
        }
        else if(auto block = tloc->getAsBlock())
        {
            dwarf_expression expression(*block, *die.unit());
            dwarf_operation op;
            while(expression.next(op))
            {
                if(op.code != dwarf::DW_OP_plus_uconst || op.operand[0] > UINT32_MAX - addr)
                    return false;
                addr += uint32_t(op.operand[0]);
            }
            if(!expression.valid()) return false;
        }
        else return false;
    }
    return true;
}

std::vector<uint32_t> dwarf_array_bounds(dwarf_die die)
{
    using namespace dwarf;

    std::vector<uint32_t> r;

    if(die.getTag() != DW_TAG_array_type)
        return r;

    for(auto child : die)
    {
        if(child.getTag() != DW_TAG_subrange_type)
            continue;

        uint64_t n = 0;
        if(auto elem_count_attr = child.find(DW_AT_count))
            if(auto elem_count = elem_count_attr->getAsUnsignedConstant())
                n = *elem_count;
        if(auto upper_bound_attr = child.find(DW_AT_upper_bound))
        {
            if(auto upper_bound = upper_bound_attr->getAsUnsignedConstant())
            {
                uint64_t lower_bound = 0;
                if(auto lower_bound_attr = child.find(DW_AT_lower_bound))
                    lower_bound = lower_bound_attr->getAsUnsignedConstant().value_or(0);
                if(*upper_bound >= lower_bound && *upper_bound - lower_bound < UINT32_MAX)
                    n = *upper_bound - lower_bound + 1;
            }
        }
        r.push_back(n <= UINT32_MAX ? uint32_t(n) : 0);
    }

    return r;
}

std::vector<uint32_t> dwarf_array_index(dwarf_die die, uint32_t index)
{
    auto v = dwarf_array_bounds(die);
    if(v.empty()) return {};

    {
        uint32_t t = 1;
        for(auto n : v)
            t *= n;
        if(t != 0 && index >= t)
            return {};
    }

    for(uint32_t i = uint32_t(v.size()); i != 0; )
    {
        --i;
        uint32_t t = v[i];
        if(t == 0)
        {
            v[i] = index;
            break;
        }
        v[i] = index % t;
        index /= t;
    }

    return v;
}

static uint32_t dwarf_size(dwarf_die die, unsigned depth)
{
    using namespace dwarf;
    if(!die || depth >= 64) return 0;
    if(auto attr = die.find(DW_AT_byte_size))
        if(auto size = attr->getAsUnsignedConstant())
            return *size <= UINT32_MAX ? uint32_t(*size) : 0;

    constexpr uint32_t pointer_size = 2;
    switch(die.getTag())
    {
    case DW_TAG_pointer_type:
    case DW_TAG_reference_type:
    case DW_TAG_rvalue_reference_type:
        return pointer_size;
    case DW_TAG_ptr_to_member_type:
        return dwarf_type(die).getTag() == DW_TAG_subroutine_type ? 2 * pointer_size : pointer_size;
    case DW_TAG_array_type:
    {
        auto size = dwarf_size(dwarf_type(die), depth + 1);
        for(auto count : dwarf_array_bounds(die))
        {
            if(count == 0 || size > UINT32_MAX / count) return 0;
            size *= count;
        }
        return size;
    }
    default:
        return dwarf_size(dwarf_type(die), depth + 1);
    }
}

uint32_t dwarf_size(dwarf_die die)
{
    return dwarf_size(die, 0);
}

std::string dwarf_name(dwarf_die die)
{
    for(unsigned depth = 0; die && depth < 64; ++depth)
    {
        if(auto name = die.getShortName()) return name;
        die = dwarf_type(die);
    }
    return {};
}

dwarf_die dwarf_type(dwarf_die die)
{
    for(unsigned depth = 0; die && depth < 64; ++depth)
    {
        auto type = die.getAttributeValueAsReferencedDie(dwarf::DW_AT_type);
        if(type) return type;
        auto origin = die.getAttributeValueAsReferencedDie(dwarf::DW_AT_abstract_origin);
        die = origin ? origin : die.getAttributeValueAsReferencedDie(dwarf::DW_AT_specification);
    }
    return {};
}

static std::string recurse_varname(dwarf_die die, unsigned depth = 0)
{
    if(depth >= 32) return "<unknown>";
    if(!die.isValid()) return "void";
    switch(die.getTag())
    {
    case absim::dwarf::DW_TAG_base_type:
    case absim::dwarf::DW_TAG_typedef:
    case absim::dwarf::DW_TAG_enumeration_type:
        return dwarf_name(die);
    case absim::dwarf::DW_TAG_structure_type:
        return fmt::format("struct {}", dwarf_name(die));
    case absim::dwarf::DW_TAG_union_type:
        return fmt::format("union {}", dwarf_name(die));
    case absim::dwarf::DW_TAG_const_type:
        return recurse_varname(dwarf_type(die), depth + 1) + " const";
    case absim::dwarf::DW_TAG_volatile_type:
        return recurse_varname(dwarf_type(die), depth + 1) + " volatile";
    case absim::dwarf::DW_TAG_pointer_type:
    {
        auto type = dwarf_type(die);
        if(type.isValid() && type.getTag() == absim::dwarf::DW_TAG_subroutine_type)
        {
            std::string r = recurse_varname(dwarf_type(type), depth + 1);
            r += "(*)(";
            bool found = false;
            bool first = true;
            for(auto p : type.children())
            {
                if(p.getTag() != absim::dwarf::DW_TAG_formal_parameter)
                    continue;
                if(!first) r += ", ";
                first = false;
                r += recurse_varname(p, depth + 1);
            }
            if(!found) r += "void";
            r += ")";
            return r;
        }
        return recurse_varname(type, depth + 1) + "*";
    }
    case absim::dwarf::DW_TAG_reference_type:
        return recurse_varname(dwarf_type(die), depth + 1) + "&";
    case absim::dwarf::DW_TAG_array_type:
    {
        std::string brackets;
        for(auto child : die.children())
        {
            if(!child.isValid()) break;

            uint64_t n = 0;
            if(child.getTag() == absim::dwarf::DW_TAG_subrange_type)
            {
                if(auto tf = child.find(absim::dwarf::DW_AT_upper_bound))
                    if(auto tn = tf.value().getAsUnsignedConstant())
                        n = tn.value() < UINT32_MAX ? tn.value() + 1 : 0;
            }
            if(n == 0)
                brackets += "[]";
            else
                brackets += fmt::format("[{}]", n);
        }
        return recurse_varname(dwarf_type(die), depth + 1) + brackets;
    }
    default:
        break;
    }
    return "<unknown>";
}

std::string dwarf_type_string(dwarf_die die)
{
    return recurse_varname(die);
}

static std::string recurse_value(
    dwarf_die die, dwarf_span mem, unsigned& budget,
    dwarf_value_base base = dwarf_value_base::dec,
    uint32_t bit_offset = 0, uint32_t bit_size = 0)
{
    std::string const FMT =
        base == dwarf_value_base::dec ? "{:d}" :
        base == dwarf_value_base::hex ? "{:#x}" :
        base == dwarf_value_base::bin ? "{:#b}" :
        "";
    if(!die || budget == 0) return "<unknown>";
    --budget;
    switch(die.getTag())
    {
    case absim::dwarf::DW_TAG_const_type:
    case absim::dwarf::DW_TAG_volatile_type:
    case absim::dwarf::DW_TAG_typedef:
        return recurse_value(dwarf_type(die), mem, budget, base, bit_offset, bit_size);
    case absim::dwarf::DW_TAG_structure_type:
    case absim::dwarf::DW_TAG_union_type:
    {
        std::string r;
        r += "{";
        bool first = true;
        uint64_t size = 0;
        for(auto const& child : dwarf_members(die))
        {
            if(size >= 8 || budget == 0)
            {
                r += ", ...";
                break;
            }
            if(!first) r += ", ";
            r += recurse_value(
                dwarf_type(child.die), mem.offset(child.offset), budget, base,
                child.bit_offset, child.bit_size);
            first = false;
            size += dwarf_size(child.die);
        }
        r += "}";
        return r;
    }
    case absim::dwarf::DW_TAG_array_type:
    {
        auto type = dwarf_type(die);
        auto size = dwarf_size(type);
        auto total_size = dwarf_size(die);
        if(size == 0 || total_size == 0) return "{...}";
        auto count = total_size / size;
        auto shown = std::min<uint32_t>(count, 1 + 7 / size);
        std::string r = "{";
        for(uint32_t i = 0; i < shown; ++i)
        {
            if(i) r += ", ";
            r += recurse_value(type, mem.offset(size_t(size) * i), budget, base);
        }
        if(shown < count) r += ", ...";
        return r + "}";
    }
    case absim::dwarf::DW_TAG_base_type:
    case absim::dwarf::DW_TAG_pointer_type:
    case absim::dwarf::DW_TAG_reference_type:
    case absim::dwarf::DW_TAG_enumeration_type:
    {
        unsigned bits = bit_size, enc = absim::dwarf::DW_ATE_unsigned;
        bool is_enum =
            (die.getTag() == absim::dwarf::DW_TAG_enumeration_type);
        auto old_die = die;
        if(is_enum) die = dwarf_type(die);
        if(bits == 0)
        {
            auto size = dwarf_size(die ? die : old_die);
            if(size > 8) break;
            bits = size * 8;
        }
        if(auto a = die.find(absim::dwarf::DW_AT_encoding))
            if(auto v = a->getAsUnsignedConstant())
                enc = (int)v.value();
        if(bits == 0 || bits > 64)
            break;
        mem = mem.offset(bit_offset / 8);
        bit_offset %= 8;
        auto bytes = (bits + 7) / 8;
        if((bits + bit_offset + 7) / 8 > mem.size()) break;
        uint64_t x = 0;

        // extract data bits from RAM
        // (may not be byte-aligned for bitfields)
        for(unsigned i = 0, j = 0; i < bits; ++j)
        {
            uint8_t byte = mem[j];
            byte >>= bit_offset;
            if(bits - i < 8)
                byte &= ((1 << (bits - i)) - 1);
            x |= (uint64_t(byte) << i);
            i += (8 - bit_offset);
            bit_offset = 0;
        }

        if(die.getTag() == absim::dwarf::DW_TAG_pointer_type ||
            die.getTag() == absim::dwarf::DW_TAG_reference_type)
            return fmt::format("{:#06x}", x);
        if(is_enum)
        {
            for(auto child : old_die)
            {
                if(child.getTag() != absim::dwarf::DW_TAG_enumerator)
                    continue;
                if(auto t = child.find(absim::dwarf::DW_AT_const_value))
                    if(auto v = t.value().getAsUnsignedConstant())
                        if(v == x) return fmt::format("{} (" + FMT + ")", dwarf_name(child), x);
            }
            return fmt::format("<invalid> (" + FMT + ")", x);
        }
        switch(enc)
        {
        case absim::dwarf::DW_ATE_boolean:
            return x != 0 ? "true" : "false";
        case absim::dwarf::DW_ATE_address:
            return fmt::format("{:#06x}", x);
        case absim::dwarf::DW_ATE_float:
            if(bytes == 4)
            {
                union { uint32_t x; float f; } u;
                u.x = (uint32_t)x;
                return
                    base == dwarf_value_base::dec ? fmt::format("{}", u.f) :
                    base == dwarf_value_base::hex ? fmt::format("{:#x}", u.x) :
                    base == dwarf_value_base::bin ? fmt::format("{:#b}", u.x) :
                    "";
            }
            if(bytes == 8)
            {
                union { uint64_t x; double f; } u;
                u.x = x;
                return
                    base == dwarf_value_base::dec ? fmt::format("{}", u.f) :
                    base == dwarf_value_base::hex ? fmt::format("{:#x}", u.x) :
                    base == dwarf_value_base::bin ? fmt::format("{:#b}", u.x) :
                    "";
            }
            break;
        case absim::dwarf::DW_ATE_signed_char:
            //if(x >= 32 && x < 127)
            //    return fmt::format("'{}'", (char)x);
            //return fmt::format("(char){}", (int)x);
            return base == dwarf_value_base::dec ?
                fmt::format(FMT, (int8_t)x) :
                fmt::format(FMT, (uint8_t)x);
        case absim::dwarf::DW_ATE_signed:
            if(bits < 64)
            {
                uint64_t mask = 1ull << (bits - 1);
                if(x & mask)
                    x |= ~(mask - 1);
            }
            if(base == dwarf_value_base::dec)
                return fmt::format(FMT, (int64_t)x);
            if(bits < 64)
                x &= ((1ull << bits) - 1);
            return fmt::format(FMT, x);
        case absim::dwarf::DW_ATE_unsigned:
        case absim::dwarf::DW_ATE_unsigned_char:
            return fmt::format(FMT, x);
        default: break;
        }
        return fmt::format(FMT, x);
        break;
    }
    default:
        break;
    }
    return "<unknown>";
}

std::string dwarf_value_string(
    dwarf_die die, dwarf_span mem,
    uint32_t bit_offset, uint32_t bit_size,
    dwarf_value_base base)
{
    unsigned budget = 64;
    return recurse_value(die, mem, budget, base, bit_offset, bit_size);
}

static bool dwarf_find_primitive(dwarf_die die, uint32_t offset, dwarf_primitive_t& prim, unsigned depth)
{
    if(!die || depth >= 64) return false;
    switch(die.getTag())
    {
    case absim::dwarf::DW_TAG_const_type:
    case absim::dwarf::DW_TAG_volatile_type:
        return dwarf_find_primitive(dwarf_type(die), offset, prim, depth + 1);
    case absim::dwarf::DW_TAG_structure_type:
    case absim::dwarf::DW_TAG_union_type:
        for(auto const& p : dwarf_members(die))
        {
            auto size = dwarf_size(p.die);
            if(!(offset >= p.offset && offset < p.offset + size)) continue;
            prim.expr += fmt::format(".{}", dwarf_name(p.die));
            prim.bit_offset = p.bit_offset;
            prim.bit_size = p.bit_size;
            return dwarf_find_primitive(dwarf_type(p.die), offset - p.offset, prim, depth + 1);
        }
        return false;
    case absim::dwarf::DW_TAG_array_type:
    {
        auto type = dwarf_type(die);
        auto size = dwarf_size(type);
        if(size <= 0) break;
        size_t i = offset / size;
        offset %= size;
        prim.expr += fmt::format("[{}]", i);
        return dwarf_find_primitive(type, offset, prim, depth + 1);
    }
    default:
        prim.die = die;
        prim.offset = offset;
        return true;
    }
    return false;
}

bool dwarf_find_primitive(dwarf_die die, uint32_t offset, dwarf_primitive_t& prim)
{
    return dwarf_find_primitive(die, offset, prim, 0);
}

std::string dwarf_function_args_string(dwarf_die die)
{
    std::string r;

    r += dwarf_name(die);
    r += "(";
    bool first = true;
    for(auto child : die)
    {
        if(child.getTag() != absim::dwarf::DW_TAG_formal_parameter)
            continue;
        if(!first) r += ", ";
        first = false;
        r += dwarf_type_string(dwarf_type(child));
    }
    r += ")";
    return r;
}

int recurse_varname(std::string& expr, uint16_t offset, dwarf_die die)
{
    if(!die.isValid()) return -1;
    switch(die.getTag())
    {
    case absim::dwarf::DW_TAG_const_type:
    case absim::dwarf::DW_TAG_volatile_type:
        return recurse_varname(expr, offset, dwarf_type(die));
    case absim::dwarf::DW_TAG_structure_type:
        for(auto const& p : dwarf_members(die))
        {
            auto size = dwarf_size(p.die);
            if(!(offset >= p.offset && offset < p.offset + size)) continue;
            expr += fmt::format(".{}", dwarf_name(p.die));
            return recurse_varname(expr, offset - p.offset, dwarf_type(p.die));
        }
        return offset;
    case absim::dwarf::DW_TAG_array_type:
    {
        auto type = dwarf_type(die);
        auto size = dwarf_size(type);
        if(size <= 0) break;
        size_t i = offset / size;
        offset %= size;
        expr += fmt::format("[{}]", i);
        return recurse_varname(expr, offset, type);
    }
    default:
        if(dwarf_size(die) == 1) return -1;
        break;
    }
    return offset;
}

}

#endif
