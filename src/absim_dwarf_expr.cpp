#include "absim_dwarf.hpp"

#ifdef ARDENS_ELF_DEBUG

#include "absim.hpp"

namespace absim
{
namespace
{

struct stack_item
{
    uint16_t data;
    bool is_addr;
};

struct expr_stack
{
    std::vector<stack_item> data;
    void push(stack_item x) { data.push_back(x); }
    template<class T> void push_data(T x) { data.push_back({ (uint16_t)x, false }); }
    template<class T> void push_addr(T x) { data.push_back({ (uint16_t)x, true }); }
    stack_item pop() { auto x = data.back(); data.pop_back(); return x; }
    stack_item top() { return data.back(); }
    bool has_two() const { return data.size() >= 2; }
    bool empty() const { return data.empty(); }
    stack_item pick(size_t i) const { return data[data.size() - i - 1]; }
    size_t size() const { return data.size(); }
};

uint16_t regval(atmega32u4_t const& cpu, uint64_t i)
{
    if(i < 31)
    {
        uint16_t x = cpu.data[size_t(i + 1)];
        x = (x << 8) + cpu.data[size_t(i)];
        return x;
    }
    else if(i == 31)
        return cpu.data[size_t(i)];
    return cpu.sp(); // DWARF register 32 is the AVR stack pointer.
}

std::optional<uint16_t> add_address(uint16_t base, int64_t offset)
{
    if(offset < -int64_t(base) || offset > int64_t(UINT16_MAX) - base) return {};
    return uint16_t(base + offset);
}

void write_piece(dwarf_var_data& output, size_t offset, size_t size,
    std::optional<stack_item> item, atmega32u4_t const& cpu)
{
    for(size_t i = 0; i < size; ++i)
    {
        if(!item)
            output.unavailable[offset + i] = 0xff;
        else if(item->is_addr)
        {
            auto address = size_t(item->data) + i;
            if(address < cpu.data.size())
                output.data[offset + i] = cpu.data[address];
            else
                output.unavailable[offset + i] = 0xff;
        }
        else
        {
            output.data[offset + i] = uint8_t(item->data);
            item->data >>= 8;
        }
    }
}

struct expression_result
{
    std::optional<stack_item> top;
    size_t written = 0;
};

#define CHECK(cond) do { if(!(cond)) return {}; } while(0)

std::optional<expression_result> evaluate_expression(std::string_view loc,
    dwarf_unit const& unit, atmega32u4_t const& cpu, dwarf_frame frame, dwarf_var_data* output = nullptr)
{
    if(loc.empty()) return {};
    expression_result result;
    expr_stack stack;
    using namespace dwarf;
    dwarf_expression expression(loc, unit);
    dwarf_operation op;
    while(expression.next(op))
    {
        auto code = op.code;
        if(code >= DW_OP_lit0 && code <= DW_OP_lit31)
            stack.push_data(code - DW_OP_lit0);
        else if(
            code == DW_OP_const1u ||
            code == DW_OP_const1s ||
            code == DW_OP_const2u ||
            code == DW_OP_const2s ||
            code == DW_OP_const4u ||
            code == DW_OP_const4s ||
            code == DW_OP_const8u ||
            code == DW_OP_const8s ||
            code == DW_OP_constu ||
            code == DW_OP_consts ||
            0)
        {
            stack.push_data(op.operand[0]);
        }
        else if((code >= DW_OP_breg0 && code <= DW_OP_breg31) || code == DW_OP_bregx)
        {
            auto reg = code == DW_OP_bregx ? op.operand[0] : code - DW_OP_breg0;
            auto offset = int64_t(op.operand[code == DW_OP_bregx ? 1 : 0]);
            CHECK(reg <= 32);
            auto address = add_address(regval(cpu, reg), offset);
            CHECK(address);
            stack.push_addr(*address);
        }
        else if((code >= DW_OP_reg0 && code <= DW_OP_reg31) || code == DW_OP_regx)
        {
            auto reg = code == DW_OP_regx ? op.operand[0] : code - DW_OP_reg0;
            CHECK(reg <= (output ? 31u : 32u));
            // A frame base expressed as a register uses its contents as the address.
            if(output) stack.push_addr(reg);
            else stack.push_addr(regval(cpu, reg));
        }
        else if(code == DW_OP_fbreg)
        {
            CHECK(frame.base);
            auto address = add_address(*frame.base, int64_t(op.operand[0]));
            CHECK(address);
            stack.push_addr(*address);
        }
        else if(code == DW_OP_call_frame_cfa)
        {
            CHECK(frame.cfa);
            stack.push_addr(*frame.cfa);
        }
        else if(code == DW_OP_dup)
        {
            CHECK(!stack.empty());
            stack.push(stack.top());
        }
        else if(code == DW_OP_drop)
        {
            CHECK(!stack.empty());
            stack.pop();
        }
        else if(code == DW_OP_pick)
        {
            auto i = op.operand[0];
            CHECK(i < stack.size());
            stack.push(stack.pick(size_t(i)));
        }
        else if(code == DW_OP_swap)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push(a);
            stack.push(b);
        }
        else if(code == DW_OP_rot)
        {
            CHECK(stack.size() >= 3);
            auto a = stack.pop();
            auto b = stack.pop();
            auto c = stack.pop();
            stack.push(a);
            stack.push(c);
            stack.push(b);
        }
        else if(code == DW_OP_deref)
        {
            CHECK(!stack.empty());
            auto t = stack.pop();
            CHECK(t.data + 1u < cpu.data.size());
            uint64_t x = cpu.data[t.data + 1];
            x = (x << 8) + cpu.data[t.data];
            stack.push_data(x);
        }
        else if(code == DW_OP_deref_size)
        {
            CHECK(!stack.empty());
            auto t = stack.pop();
            auto n = op.operand[0];
            CHECK(n > 0 && n <= 2);
            CHECK(t.data + n <= cpu.data.size());
            uint64_t x = 0;
            if(n == 2) x = cpu.data[t.data + 1];
            x = (x << 8) + cpu.data[t.data];
            stack.push_data(x);
        }
        else if(code == DW_OP_abs)
        {
            CHECK(!stack.empty());
            auto td = stack.pop();
            int16_t t = (int16_t)td.data;
            stack.push({ uint16_t(t < 0 ? -t : t), td.is_addr });
        }
        else if(code == DW_OP_neg)
        {
            CHECK(!stack.empty());
            auto a = stack.pop();
            stack.push({ uint16_t(-a.data), a.is_addr });
        }
        else if(code == DW_OP_not)
        {
            CHECK(!stack.empty());
            auto a = stack.pop();
            stack.push({ uint16_t(~a.data), a.is_addr });
        }
        else if(code == DW_OP_and)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push({ uint16_t(a.data & b.data), a.is_addr || b.is_addr });
        }
        else if(code == DW_OP_or)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push({ uint16_t(a.data | b.data), a.is_addr || b.is_addr });
        }
        else if(code == DW_OP_xor)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push({ uint16_t(a.data ^ b.data), a.is_addr || b.is_addr });
        }
        else if(code == DW_OP_plus)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push({ uint16_t(a.data + b.data), a.is_addr || b.is_addr });
        }
        else if(code == DW_OP_plus_uconst)
        {
            CHECK(!stack.empty());
            auto a = stack.pop();
            stack.push({ uint16_t(a.data + op.operand[0]), a.is_addr });
        }
        else if(code == DW_OP_mul)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push({ uint16_t((int16_t)a.data * (int16_t)b.data),
                a.is_addr || b.is_addr });
        }
        else if(code == DW_OP_minus)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push({ uint16_t(b.data - a.data), a.is_addr || b.is_addr });
        }
        else if(code == DW_OP_mod)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            CHECK(a.data != 0);
            stack.push({ uint16_t(b.data % a.data), a.is_addr || b.is_addr });
        }
        else if(code == DW_OP_shl)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            CHECK(a.data < 16);
            stack.push({ uint16_t(uint32_t(b.data) << a.data), a.is_addr || b.is_addr });
        }
        else if(code == DW_OP_shr)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            CHECK(a.data < 16);
            stack.push({ uint16_t(b.data >> a.data), a.is_addr || b.is_addr });
        }
        else if(code == DW_OP_shra)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            CHECK(a.data < 16);
            stack.push({ uint16_t((int16_t)b.data >> a.data), a.is_addr || b.is_addr });
        }
        else if(code == DW_OP_le)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push_data((int16_t)b.data <= (int16_t)a.data);
        }
        else if(code == DW_OP_ge)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push_data((int16_t)b.data >= (int16_t)a.data);
        }
        else if(code == DW_OP_eq)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push_data((int16_t)b.data == (int16_t)a.data);
        }
        else if(code == DW_OP_lt)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push_data((int16_t)b.data < (int16_t)a.data);
        }
        else if(code == DW_OP_gt)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push_data((int16_t)b.data > (int16_t)a.data);
        }
        else if(code == DW_OP_ne)
        {
            CHECK(stack.has_two());
            auto a = stack.pop();
            auto b = stack.pop();
            stack.push_data((int16_t)b.data != (int16_t)a.data);
        }
        else if(code == DW_OP_nop)
        {
            // nothing
        }
        else if(code == DW_OP_stack_value)
        {
            CHECK(!stack.empty());
            stack.data.back().is_addr = false;
        }
        else if(code == DW_OP_piece)
        {
            CHECK(output);
            auto size = size_t(std::min<uint64_t>(op.operand[0], output->data.size() - result.written));
            auto item = stack.empty() ? std::nullopt : std::optional<stack_item>(stack.pop());
            write_piece(*output, result.written, size, item, cpu);
            result.written += size;
        }
        else if(code == DW_OP_addr)
        {
            auto t = op.operand[0];
            stack.push_addr(t);
        }
        else
            return {};
    }


    if(!expression.valid()) return {};
    if(!stack.empty()) result.top = stack.top();
    return result;
}

#undef CHECK

}

dwarf_frame dwarf_frame_at(dwarf_context const& debug, dwarf_die function,
    uint64_t pc, atmega32u4_t const& cpu)
{
    dwarf_frame frame;
    if(auto cfa = debug.cfa_at(pc))
        if(cfa->reg <= 32)
            frame.cfa = add_address(regval(cpu, cfa->reg), cfa->offset);

    std::optional<std::string_view> expression;
    for(auto const& location : function.getLocations(dwarf::DW_AT_frame_base))
    {
        if(!location.range)
            expression = location.expression;
        else if(location.range->contains(pc))
        {
            expression = location.expression;
            break;
        }
    }
    if(expression)
        if(auto result = evaluate_expression(*expression, *function.unit(), cpu, frame))
            if(result->top) frame.base = result->top->data;
    return frame;
}

dwarf_var_data dwarf_evaluate_location(dwarf_die type, std::string_view loc,
    dwarf_unit const& unit, atmega32u4_t const& cpu, dwarf_frame frame)
{
    auto size = dwarf_size(type);
    if(loc.empty() || size == 0 || size > cpu.prog.size()) return {};
    dwarf_var_data value;
    value.data.resize(size);
    value.unavailable.resize(size);
    auto result = evaluate_expression(loc, unit, cpu, frame, &value);
    if(!result || (!result->top && !result->written)) return {};
    write_piece(value, result->written, size - result->written, result->top, cpu);
    return value;
}

}

#endif
