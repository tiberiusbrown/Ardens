#ifdef ARDENS_ELF_DEBUG

#include "absim_elf.hpp"
#include "absim_binary_reader.hpp"

namespace absim
{

namespace
{
constexpr uint32_t sht_symtab = 2, sht_strtab = 3;
constexpr uint32_t shf_compressed = 0x800, pt_load = 1;

bool table_fits(std::string_view bytes, uint32_t offset, uint32_t count, uint32_t stride)
{
    return stride != 0 && offset <= bytes.size() && count <= (bytes.size() - offset) / stride;
}
}

avr_elf::avr_elf(std::string_view bytes) : bytes_(bytes)
{
    binary_reader header{ bytes };
    error_ = "ELF: invalid header";
    if(header.take(4) != std::string_view("\177ELF", 4)) return;
    if(header.read(1) != 1 || header.read(1) != 1 || header.read(1) != 1)
    {
        error_ = "ELF: expected little-endian ELF32";
        return;
    }
    header.take(9);
    auto file_type = header.read(2);
    if(header.read(2) != 83)
    {
        error_ = "ELF: machine not EM_AVR";
        return;
    }
    if(file_type != 2)
    {
        error_ = "ELF: expected a linked AVR executable";
        return;
    }
    if(header.read(4) != 1) return;
    header.read(4); // entry point
    segment_offset_ = uint32_t(header.read(4));
    auto section_offset = uint32_t(header.read(4));
    header.read(4); // flags
    auto header_size = header.read(2);
    segment_size_ = uint16_t(header.read(2));
    segment_count_ = uint16_t(header.read(2));
    auto section_size = uint32_t(header.read(2));
    auto section_count = uint32_t(header.read(2));
    auto names = uint32_t(header.read(2));
    if(!header.ok || header_size < 52 || header_size > bytes.size()) return;
    error_ = "ELF: invalid section table";
    if(section_size < 40 || !table_fits(bytes, section_offset, 1, section_size)) return;
    binary_reader section_zero{ bytes.substr(section_offset, section_size), 20 };
    if(section_count == 0) section_count = uint32_t(section_zero.read(4));
    if(names == 0xffff)
    {
        section_zero.pos = 24;
        names = uint32_t(section_zero.read(4));
    }
    if(names == 0 || names >= section_count ||
        !table_fits(bytes, section_offset, section_count, section_size)) return;
    if(segment_count_ && (segment_size_ < 32 ||
        !table_fits(bytes, segment_offset_, segment_count_, segment_size_)))
    {
        error_ = "ELF: invalid program header table";
        return;
    }

    sections_.resize(section_count);
    std::vector<uint32_t> name_offsets(section_count);
    for(size_t i = 1; i < section_count; ++i)
    {
        binary_reader entry{ bytes.substr(section_offset + i * section_size, section_size) };
        auto& section = sections_[i];
        name_offsets[i] = uint32_t(entry.read(4));
        section.type = uint32_t(entry.read(4));
        section.flags = uint32_t(entry.read(4));
        section.address = uint32_t(entry.read(4));
        section.offset = uint32_t(entry.read(4));
        section.size = uint32_t(entry.read(4));
        section.link = uint32_t(entry.read(4));
        entry.take(8);
        section.entry_size = uint32_t(entry.read(4));
        if(section.has_file_bytes() && section.offset <= bytes.size() &&
            section.size <= bytes.size() - section.offset)
            section.contents = bytes.substr(section.offset, section.size);
    }
    auto table = sections_[names].contents;
    if(sections_[names].type != sht_strtab || table.empty() || table.front() != '\0') return;
    for(size_t i = 1; i < sections_.size(); ++i)
        sections_[i].name = binary_string(table, name_offsets[i]);
    error_ = {};
}

size_t avr_elf::section_index(std::string_view name) const
{
    for(size_t i = 1; i < sections_.size(); ++i)
        if(sections_[i].name == name)
            return i;
    return 0;
}

std::string_view avr_elf::debug_section(std::string_view name) const
{
    auto index = section_index(name);
    if(!index || (sections_[index].flags & shf_compressed)) return {};
    return sections_[index].contents;
}

uint64_t avr_elf::load_address(avr_elf_section const& section, uint64_t fallback) const
{
    for(size_t i = 0; i < segment_count_; ++i)
    {
        binary_reader entry{ bytes_.substr(segment_offset_ + i * segment_size_, segment_size_) };
        if(entry.read(4) != pt_load) continue;
        auto offset = entry.read(4);
        auto address = entry.read(4);
        auto physical = entry.read(4);
        auto filesz = entry.read(4);
        if(section.offset < offset || section.address < address) continue;
        auto delta = section.offset - offset;
        if(delta == section.address - address && delta <= filesz && section.size <= filesz - delta)
            return physical + delta;
    }
    return fallback;
}

std::vector<avr_elf_symbol> avr_elf::symbols() const
{
    std::vector<avr_elf_symbol> result;
    for(auto const& table : sections_)
    {
        if(table.type != sht_symtab || table.entry_size < 16 || table.link >= sections_.size())
            continue;
        auto const& strings = sections_[table.link];
        if(strings.type != sht_strtab) continue;
        binary_reader entries{ table.contents };
        while(entries.remaining() >= table.entry_size)
        {
            binary_reader entry{ entries.take(table.entry_size) };
            auto name = binary_string(strings.contents, entry.read(4));
            auto address = uint32_t(entry.read(4));
            auto size = uint32_t(entry.read(4));
            auto info = uint8_t(entry.read(1));
            entry.read(1); // visibility
            auto section = uint16_t(entry.read(2));
            if(!name.empty() && section > 0 && section < sections_.size())
                result.push_back({ name, address, size, section, uint8_t(info & 15), uint8_t(info >> 4) });
        }
    }
    return result;
}

namespace
{

// Decode the Itanium names commonly produced by avr-g++. Leave an unfamiliar
// encoding intact so it can still be located in the ELF symbol table.
class symbol_decoder
{
public:
    explicit symbol_decoder(std::string_view encoded) : input_(encoded) {}

    std::string encoding(unsigned depth = 0)
    {
        if(depth >= depth_limit) return {};
        std::string qualifiers;
        bool function_template = false;
        if(input_.substr(0, 2) == "GV")
        {
            input_.remove_prefix(2);
            auto object = name(depth + 1, qualifiers, function_template);
            return object.empty() ? std::string{} : "guard variable for " + object;
        }
        if(peek() == 'T')
        {
            pop();
            auto kind = pop();
            auto prefix = kind == 'V' ? "vtable for " : kind == 'T' ? "VTT for " :
                kind == 'I' ? "typeinfo for " : kind == 'S' ? "typeinfo name for " : nullptr;
            if(!prefix) return {};
            auto object = type(depth + 1);
            return object.empty() ? std::string{} : prefix + object;
        }
        auto result = name(depth + 1, qualifiers, function_template);
        if(result.empty()) return {};
        if(!peek() || peek() == 'E' || peek() == '.') return result;

        std::string return_type;
        if(function_template)
        {
            return_type = type(depth + 1);
            if(return_type.empty()) return {};
        }
        std::string parameters;
        if(peek() == 'v') pop();
        else
        {
            while(peek() && peek() != 'E' && peek() != '.')
            {
                auto parameter = type(depth + 1);
                if(parameter.empty()) return {};
                if(!parameters.empty()) parameters += ", ";
                if(parameter.size() + parameters.size() > output_limit) return {};
                parameters += parameter;
            }
        }
        if(!return_type.empty()) result.insert(0, return_type + ' ');
        return result + '(' + parameters + ')' + qualifiers;
    }

    std::string_view rest() const { return input_; }

private:
    static constexpr unsigned depth_limit = 32;
    static constexpr size_t output_limit = 4096;
    std::string_view input_;
    std::vector<std::string> substitutions_;
    std::vector<std::string> template_arguments_;

    char peek() const { return input_.empty() ? '\0' : input_.front(); }
    char pop() { auto c = peek(); if(c) input_.remove_prefix(1); return c; }
    bool eat(char c) { if(peek() != c) return false; pop(); return true; }

    std::string identifier()
    {
        size_t length = 0;
        while(peek() >= '0' && peek() <= '9')
        {
            if(length > input_.size()) return {};
            length = 10 * length + size_t(pop() - '0');
        }
        if(length == 0 || length > input_.size()) return {};
        std::string result(input_.substr(0, length));
        input_.remove_prefix(length);
        if(result.compare(0, 10, "_GLOBAL__N") == 0) result = "(anonymous namespace)";
        return result;
    }

    std::string substitution()
    {
        if(eat('t')) return "std";
        size_t index = 0;
        if(!eat('_'))
        {
            do
            {
                auto c = pop();
                unsigned digit = c >= '0' && c <= '9' ? unsigned(c - '0') :
                    c >= 'A' && c <= 'Z' ? unsigned(c - 'A' + 10) : 36;
                if(digit == 36 || index >= substitutions_.size()) return {};
                index = 36 * index + digit;
            } while(!eat('_'));
            ++index;
        }
        return index < substitutions_.size() ? substitutions_[index] : std::string{};
    }

    std::string name(unsigned depth, std::string& qualifiers, bool& is_template)
    {
        if(depth >= depth_limit) return {};
        if(eat('Z'))
        {
            auto scope = encoding(depth + 1);
            if(scope.empty() || !eat('E')) return {};
            auto local = name(depth + 1, qualifiers, is_template);
            if(local.empty()) return {};
            if(eat('_'))
            {
                bool long_discriminator = eat('_');
                while(peek() >= '0' && peek() <= '9') pop();
                if(long_discriminator && !eat('_')) return {};
            }
            return scope + "::" + local;
        }

        bool nested = eat('N');
        if(nested)
        {
            bool is_const = eat('K'), is_volatile = eat('V');
            if(is_const) qualifiers += " const";
            if(is_volatile) qualifiers += " volatile";
            if(eat('R')) qualifiers += " &";
            else if(eat('O')) qualifiers += " &&";
        }
        std::string result, previous;
        if(!nested && input_.substr(0, 2) == "St")
        {
            input_.remove_prefix(2);
            result = "std";
        }
        do
        {
            std::string part;
            bool substituted = eat('S');
            if(!substituted && peek() == 'L') pop(); // internal linkage
            bool constructor = peek() == 'C' || peek() == 'D';
            if(substituted) part = substitution();
            else if(constructor && !previous.empty())
            {
                bool destructor = pop() == 'D';
                auto form = pop();
                if(form < '0' || form > '5') return {};
                part = destructor ? "~" + previous : previous;
            }
            else part = identifier();
            if(part.empty() || result.size() + part.size() > output_limit) return {};
            if(!result.empty()) result += "::";
            result += part;
            previous = part;
            is_template = eat('I');
            if(is_template)
            {
                if(!substituted) substitutions_.push_back(result);
                std::vector<std::string> args;
                result += '<';
                while(!eat('E'))
                {
                    auto argument = type(depth + 1);
                    if(argument.empty() || result.size() + argument.size() > output_limit) return {};
                    if(!args.empty()) result += ", ";
                    result += argument;
                    args.push_back(std::move(argument));
                }
                if(args.empty()) return {};
                result += '>';
                template_arguments_ = std::move(args);
            }
            if(nested && peek() != 'E' && !substituted) substitutions_.push_back(result);
        } while(nested && !eat('E'));
        return result;
    }

    std::string type(unsigned depth)
    {
        if(depth >= depth_limit) return {};
        auto code = pop();
        switch(code)
        {
        case 'v': return "void";
        case 'b': return "bool";
        case 'c': return "char";
        case 'a': return "signed char";
        case 'h': return "unsigned char";
        case 's': return "short";
        case 't': return "unsigned short";
        case 'i': return "int";
        case 'j': return "unsigned int";
        case 'l': return "long";
        case 'm': return "unsigned long";
        case 'x': return "long long";
        case 'y': return "unsigned long long";
        case 'f': return "float";
        case 'd': return "double";
        case 'e': return "long double";
        case 'w': return "wchar_t";
        case 'z': return "...";
        case 'P': case 'R': case 'O': case 'K': case 'V':
        {
            auto base = type(depth + 1);
            if(base.empty()) return {};
            base += code == 'P' ? "*" : code == 'R' ? "&" : code == 'O' ? "&&" :
                code == 'K' ? " const" : " volatile";
            substitutions_.push_back(base);
            return base;
        }
        case 'T':
        {
            size_t index = 0;
            if(!eat('_'))
            {
                while(peek() >= '0' && peek() <= '9')
                {
                    if(index >= template_arguments_.size()) return {};
                    index = index * 10 + size_t(pop() - '0');
                }
                if(!eat('_')) return {};
                ++index;
            }
            return index < template_arguments_.size() ? template_arguments_[index] : std::string{};
        }
        case 'S':
            if(peek() != 't') return substitution();
            break;
        default:
            if(code != 'N' && !(code >= '1' && code <= '9')) return {};
            break;
        }
        // Put the first byte back for the name grammar.
        input_ = std::string_view(input_.data() - 1, input_.size() + 1);
        std::string qualifiers;
        bool is_template = false;
        auto result = name(depth + 1, qualifiers, is_template);
        if(!result.empty()) substitutions_.push_back(result);
        return result;
    }
};

}

std::string avr_symbol_name(std::string_view name)
{
    if(name.substr(0, 2) != "_Z" || name.size() > 4096) return std::string(name);
    symbol_decoder decoder(name.substr(2));
    auto result = decoder.encoding();
    if(result.empty() || (!decoder.rest().empty() && decoder.rest().front() != '.'))
        return std::string(name);
    if(!decoder.rest().empty()) result += " (" + std::string(decoder.rest()) + ')';
    return result;
}

}
#endif
