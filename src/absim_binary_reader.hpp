#pragma once

#include <cstdint>
#include <string_view>

namespace absim
{

// ELF and DWARF fields may be unaligned. Read each one within its own section
// or record, and keep the first error sticky.
struct binary_reader
{
    std::string_view bytes;
    size_t pos = 0;
    bool ok = true;

    size_t remaining() const { return ok && pos <= bytes.size() ? bytes.size() - pos : 0; }
    uint64_t fail() { ok = false; return 0; }

    std::string_view take(uint64_t count)
    {
        if(!ok || pos > bytes.size() || count > remaining())
        {
            fail();
            return {};
        }
        auto result = bytes.substr(pos, size_t(count));
        pos += size_t(count);
        return result;
    }

    uint64_t read(unsigned width)
    {
        if(width > 8) return fail();
        auto view = take(width);
        uint64_t value = 0;
        for(unsigned i = 0; i < view.size(); ++i)
            value |= uint64_t(uint8_t(view[i])) << (8 * i);
        return value;
    }

    uint64_t uleb() { return leb(false); }
    int64_t sleb() { return int64_t(leb(true)); }

    std::string_view string()
    {
        if(!ok || pos > bytes.size()) { fail(); return {}; }
        auto end = bytes.find('\0', pos);
        if(end == std::string_view::npos) { fail(); return {}; }
        auto result = bytes.substr(pos, end - pos);
        pos = end + 1;
        return result;
    }

    binary_reader record(unsigned& offset_size)
    {
        auto length = read(4);
        offset_size = 4;
        if(length == 0xffffffff)
        {
            offset_size = 8;
            length = read(8);
        }
        else if(length >= 0xfffffff0)
            fail();
        auto view = take(length);
        return { view, 0, ok };
    }

private:
    uint64_t leb(bool signed_value)
    {
        uint64_t result = 0;
        for(unsigned shift = 0; shift < 64 && ok; shift += 7)
        {
            auto byte = read(1);
            if(shift == 63 && byte != 0 && byte != (signed_value ? 0x7f : 1))
                return fail();
            result |= (byte & 0x7f) << shift;
            if((byte & 0x80) == 0)
            {
                if(signed_value && shift < 57 && (byte & 0x40))
                    result |= UINT64_MAX << (shift + 7);
                return result;
            }
        }
        return fail();
    }
};

// Return a view only for a NUL-terminated string within the given table.
inline std::string_view binary_string(std::string_view bytes, uint64_t offset)
{
    if(offset >= bytes.size()) return {};
    return binary_reader{ bytes, size_t(offset) }.string();
}

}
