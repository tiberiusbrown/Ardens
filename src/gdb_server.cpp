#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "gdb_server.hpp"

#include <charconv>
#include <optional>
#include <string_view>
#include <system_error>

namespace
{

#ifdef _WIN32
using socket_t = SOCKET;
constexpr socket_t INVALID = INVALID_SOCKET;
int socket_error() { return WSAGetLastError(); }
bool socket_retry() { return socket_error() == WSAEWOULDBLOCK || socket_error() == WSAEINTR; }
void socket_close(socket_t socket) { closesocket(socket); }
bool nonblocking(socket_t socket)
{
    unsigned long mode = 1;
    return ioctlsocket(socket, FIONBIO, &mode) == 0;
}
#else
using socket_t = int;
constexpr socket_t INVALID = -1;
int socket_error() { return errno; }
bool socket_retry() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
void socket_close(socket_t socket) { close(socket); }
bool nonblocking(socket_t socket)
{
    int flags = fcntl(socket, F_GETFL, 0);
    return flags >= 0 && fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
}
#endif

constexpr size_t PACKET_SIZE = 0x1000;
constexpr size_t MAX_OUTPUT = 16 * PACKET_SIZE;
constexpr uint32_t DATA_BASE = 0x800000;
constexpr uint32_t SRAM_START = 0x100;
constexpr unsigned SREG = 32, SP = 33, PC = 34;
constexpr size_t REGISTER_BYTES = 39;

using cpu_t = absim::atmega32u4_t;
using registers_t = std::array<uint8_t, REGISTER_BYTES>;

char hex_digit(unsigned value) { return "0123456789abcdef"[value & 15]; }

void append_hex(std::string& out, uint8_t byte)
{
    out += hex_digit(byte >> 4);
    out += hex_digit(byte);
}

std::string encode_hex(uint8_t const* bytes, size_t size)
{
    std::string text;
    text.reserve(2 * size);
    for(size_t i = 0; i < size; ++i)
        append_hex(text, bytes[i]);
    return text;
}

bool parse_hex(std::string_view text, uint32_t& value)
{
    if(text.empty()) return false;
    auto const end = text.data() + text.size();
    auto const result = std::from_chars(text.data(), end, value, 16);
    return result.ec == std::errc{} && result.ptr == end;
}

bool decode_hex(std::string_view text, uint8_t* bytes, size_t size)
{
    if(text.size() != size * 2) return false;
    for(size_t i = 0; i < size; ++i)
    {
        uint32_t byte = 0;
        if(!parse_hex(text.substr(i * 2, 2), byte)) return false;
        bytes[i] = uint8_t(byte);
    }
    return true;
}

bool starts_with(std::string_view text, std::string_view prefix)
{
    return text.substr(0, prefix.size()) == prefix;
}

std::string_view split_at(std::string_view& text, char separator)
{
    auto const i = text.find(separator);
    auto const part = text.substr(0, i);
    text.remove_prefix(i == text.npos ? text.size() : i + 1);
    return part;
}

std::optional<uint16_t> word_pc(uint32_t address)
{
    if(address >= cpu_t::PROG_SIZE_BYTES || address % 2 != 0)
        return std::nullopt;
    return uint16_t(address / 2);
}

registers_t read_registers(cpu_t const& cpu)
{
    registers_t bytes{};
    std::copy_n(cpu.data.begin(), SREG, bytes.begin());
    bytes[32] = cpu.data[absim::reg::addr::SREG];
    bytes[33] = uint8_t(cpu.sp());
    bytes[34] = uint8_t(cpu.sp() >> 8);
    auto const address = uint32_t(cpu.pc) * 2;
    for(unsigned i = 0; i < 4; ++i)
        bytes[35 + i] = uint8_t(address >> (i * 8));
    return bytes;
}

bool write_registers(cpu_t& cpu, registers_t const& bytes)
{
    uint32_t address = 0;
    for(unsigned i = 0; i < 4; ++i)
        address |= uint32_t(bytes[35 + i]) << (i * 8);
    auto const pc = word_pc(address);
    if(!pc) return false;

    std::copy_n(bytes.begin(), SREG, cpu.data.begin());
    auto& sreg = cpu.data[absim::reg::addr::SREG];
    constexpr auto interrupt_bit = absim::reg::bit::SREG::I;
    if((~sreg & bytes[32] & interrupt_bit) != 0)
        cpu.peripheral_queue.schedule(cpu.cycle_count, absim::PQ_INTERRUPT);
    sreg = bytes[32];
    cpu.prev_sreg = sreg;
    cpu.data[absim::reg::addr::SPL] = bytes[33];
    cpu.data[absim::reg::addr::SPH] = bytes[34];
    cpu.pc = *pc;
    return true;
}

bool in_range(uint32_t address, uint32_t length, size_t size)
{
    return address <= size && length <= size - address;
}

} // namespace

struct gdb_server_t::impl_t
{
    socket_t listener = INVALID;
    socket_t client = INVALID;
    int listening_port = 0;
#ifdef _WIN32
    bool winsock_started = false;
#endif
    std::string error;
    absim::instruction_breakpoints_t breakpoints;

    enum class execution_t { stopped, running, stepping } execution = execution_t::stopped;
    struct step_range_t { uint32_t begin, end; };
    std::optional<step_range_t> step_range;
    unsigned stop_signal = 5;
    std::optional<uint16_t> stopped_at_breakpoint;
    bool detaching = false;

    enum class receive_t { idle, packet, checksum_high, checksum_low } receive = receive_t::idle;
    std::string packet;
    char checksum_high = 0;
    std::string output;
    std::string last_reply;

    void enqueue(std::string_view bytes)
    {
        if(output.size() + bytes.size() > MAX_OUTPUT)
            close_client();
        else
            output.append(bytes);
    }

    void reply(std::string_view payload)
    {
        uint8_t checksum = 0;
        for(unsigned char byte : payload) checksum += byte;
        last_reply = '$';
        last_reply.append(payload);
        last_reply += '#';
        append_hex(last_reply, checksum);
        enqueue(last_reply);
    }

    void reply_stop()
    {
        reply(stop_signal == 2 ? "T02thread:1;" : "T05thread:1;");
    }

    void close_client()
    {
        if(client != INVALID) socket_close(client);
        client = INVALID;
        execution = execution_t::stopped;
        step_range.reset();
        stop_signal = 5;
        stopped_at_breakpoint.reset();
        breakpoints.reset();
        detaching = false;
        receive = receive_t::idle;
        packet.clear();
        output.clear();
        last_reply.clear();
    }

    void flush()
    {
#ifdef MSG_NOSIGNAL
        constexpr int flags = MSG_NOSIGNAL;
#else
        constexpr int flags = 0;
#endif
        if(!output.empty())
        {
            auto const sent = send(client, output.data(), int(output.size()), flags);
            if(sent > 0) output.erase(0, size_t(sent));
            else if(sent == 0 || !socket_retry()) close_client();
        }
    }

    void stop_execution(unsigned signal, std::optional<uint16_t> breakpoint = std::nullopt)
    {
        execution = execution_t::stopped;
        step_range.reset();
        stopped_at_breakpoint = breakpoint;
        stop_signal = signal;
        reply_stop();
    }

    void resume(absim::arduboy_t& target, std::string_view address, bool step,
        std::optional<step_range_t> range = std::nullopt)
    {
        auto& cpu = target.core_state.cpu;
        if(!address.empty())
        {
            uint32_t byte_address = 0;
            auto const pc = parse_hex(address, byte_address) ? word_pc(byte_address) : std::nullopt;
            if(!pc)
            {
                reply("E01");
                return;
            }
            cpu.pc = *pc;
        }
        if(!step && cpu.pc != stopped_at_breakpoint && is_breakpoint(cpu.pc))
        {
            stop_execution(5, cpu.pc);
            return;
        }

        stopped_at_breakpoint.reset();
        step_range = range;
        execution = step ? execution_t::stepping : execution_t::running;
        target.debugger_state.paused = step;
        target.debugger_state.break_step = 0xffffffff;
        target.core_state.ps_rem = 0;
    }

    void verbose_resume(absim::arduboy_t& target, std::string_view actions)
    {
        while(!actions.empty())
        {
            auto action = split_at(actions, ';');
            auto const id_separator = action.find(':');
            if(id_separator != action.npos)
            {
                auto const id = action.substr(id_separator + 1);
                if(id != "1" && id != "0" && id != "-1") continue;
                action = action.substr(0, id_separator);
            }
            if(action == "c" || action == "s")
            {
                resume(target, {}, action == "s");
                return;
            }
            if(action.size() == 3 && (action.front() == 'C' || action.front() == 'S'))
            {
                uint32_t signal = 0;
                if(!parse_hex(action.substr(1), signal)) break;
                // The AVR target has no OS signal delivery.
                resume(target, {}, action.front() == 'S');
                return;
            }
            if(starts_with(action, "r"))
            {
                action.remove_prefix(1);
                auto const begin = split_at(action, ',');
                step_range_t range{};
                if(!parse_hex(begin, range.begin) || !parse_hex(action, range.end) ||
                    range.begin > range.end)
                    break;
                resume(target, {}, true, range);
                return;
            }
            break;
        }
        reply("E01");
    }

    bool is_breakpoint(uint16_t pc) const
    {
        return pc < breakpoints.size() && breakpoints.test(pc);
    }

    void memory(cpu_t& cpu, char operation, std::string_view args)
    {
        uint32_t address = 0, length = 0;
        auto const pos = split_at(args, ',');
        auto const count = operation == 'M' ? split_at(args, ':') : args;
        if(!parse_hex(pos, address) || !parse_hex(count, length) || length > PACKET_SIZE / 2)
        {
            reply("E01");
            return;
        }
        if(address >= DATA_BASE)
        {
            auto const offset = address - DATA_BASE;
            if(in_range(offset, length, cpu.data.size()))
            {
                if(operation == 'm')
                {
                    reply(encode_hex(cpu.data.data() + offset, length));
                    return;
                }
                if(offset >= SRAM_START)
                {
                    std::array<uint8_t, PACKET_SIZE / 2> bytes;
                    if(decode_hex(args, bytes.data(), length))
                    {
                        std::copy_n(bytes.begin(), length, cpu.data.begin() + offset);
                        reply("OK");
                        return;
                    }
                }
            }
        }
        else if(operation == 'm' && in_range(address, length, cpu.prog.size()))
        {
            reply(encode_hex(cpu.prog.data() + address, length));
            return;
        }
        reply("E01");
    }

    void registers(cpu_t& cpu, char operation, std::string_view args)
    {
        auto bytes = read_registers(cpu);
        if(operation == 'g')
        {
            reply(encode_hex(bytes.data(), bytes.size()));
            return;
        }
        if(operation == 'G')
        {
            reply(decode_hex(args, bytes.data(), bytes.size()) && write_registers(cpu, bytes) ? "OK" : "E01");
            return;
        }
        uint32_t reg = 0;
        auto const name = operation == 'P' ? split_at(args, '=') : args;
        if(!parse_hex(name, reg) || reg > PC)
        {
            reply("E01");
            return;
        }
        size_t const offset = reg == PC ? 35 : reg;
        size_t const size = reg == PC ? 4 : reg == SP ? 2 : 1;
        auto* data = bytes.data() + offset;
        if(operation == 'p')
            reply(encode_hex(data, size));
        else
            reply(decode_hex(args, data, size) && write_registers(cpu, bytes) ? "OK" : "E01");
    }

    void set_breakpoint(bool enable, std::string_view args)
    {
        auto const type = split_at(args, ',');
        if(type != "0" && type != "1")
        {
            reply("");
            return;
        }
        uint32_t address = 0, kind = 0;
        auto const pos = split_at(args, ',');
        auto const pc = parse_hex(pos, address) ? word_pc(address) : std::nullopt;
        if(!pc || !parse_hex(args, kind) || kind != 2)
        {
            reply("E01");
            return;
        }
        breakpoints.set(*pc, enable);
        reply("OK");
    }

    void command(absim::arduboy_t& target, std::string_view request)
    {
        auto& cpu = target.core_state.cpu;
        if(request.empty()) { reply(""); return; }
        auto const args = request.substr(1);
        switch(request.front())
        {
        case '?': reply_stop(); return;
        case 'g': case 'G': case 'p': case 'P': registers(cpu, request.front(), args); return;
        case 'm': case 'M': memory(cpu, request.front(), args); return;
        case 'Z': case 'z': set_breakpoint(request.front() == 'Z', args); return;
        case 'c': case 's': resume(target, args, request.front() == 's'); return;
        case 'D':
            breakpoints.reset();
            reply("OK");
            // Keep the connection open for the reply acknowledgment or a retry.
            detaching = client != INVALID;
            target.debugger_state.paused = false;
            return;
        case 'k':
            target.debugger_state.paused = true;
            close_client();
            return;
        case 'H':
            reply(args == "g0" || args == "g1" || args == "g-1" ||
                args == "c0" || args == "c1" || args == "c-1" ? "OK" : "E01");
            return;
        case 'T': reply(args == "1" ? "OK" : "E01"); return;
        default: break;
        }
        if(request == "vCont?") reply("vCont;c;C;s;S;r");
        else if(starts_with(request, "vCont;")) verbose_resume(target, request.substr(6));
        else if(request == "qSupported" || starts_with(request, "qSupported:"))
            reply("PacketSize=1000;vContSupported+");
        else if(request == "qfThreadInfo") reply("m1");
        else if(request == "qsThreadInfo") reply("l");
        else if(request == "qC") reply("QC1");
        else if(request == "qAttached") reply("1");
        else reply("");
    }

    void receive_byte(absim::arduboy_t& target, char byte)
    {
        if(byte == '$')
        {
            packet.clear();
            receive = receive_t::packet;
            return;
        }
        switch(receive)
        {
        case receive_t::idle:
            if(byte == '+')
            {
                if(detaching) close_client();
                else last_reply.clear();
            }
            else if(byte == '-') enqueue(last_reply);
            else if(byte == '\x03' && execution != execution_t::stopped)
            {
                target.debugger_state.paused = true;
                stop_execution(2);
            }
            break;
        case receive_t::packet:
            if(byte == '#') receive = receive_t::checksum_high;
            else if(packet.size() < PACKET_SIZE) packet += byte;
            else close_client();
            break;
        case receive_t::checksum_high:
            checksum_high = byte;
            receive = receive_t::checksum_low;
            break;
        case receive_t::checksum_low:
            receive = receive_t::idle;
            char const check[] = {checksum_high, byte};
            uint32_t supplied = 0;
            uint8_t computed = 0;
            for(unsigned char value : packet) computed += value;
            if(parse_hex({check, 2}, supplied) && computed == supplied)
            {
                enqueue("+");
                if(client != INVALID)
                {
                    if(detaching && packet == "D") enqueue(last_reply);
                    else if(!detaching && execution == execution_t::stopped) command(target, packet);
                }
            }
            else enqueue("-");
            break;
        }
    }
};

gdb_server_t gdb_server;

gdb_server_t::gdb_server_t() : impl(std::make_unique<impl_t>()) {}
gdb_server_t::~gdb_server_t() { stop(); }

bool gdb_server_t::start(int port)
{
    if(listening()) return true;
    impl->error.clear();
    if(port < 0 || port > 65535)
    {
        impl->error = "The GDB server port must be between 0 and 65535.";
        return false;
    }

    auto fail = [&](char const* operation, int error) {
        impl->error = std::string(operation) + ": " + std::system_category().message(error);
        stop();
        return false;
    };
#ifdef _WIN32
    WSADATA data;
    if(int const error = WSAStartup(MAKEWORD(2, 2), &data))
        return fail("Could not initialize Winsock", error);
    impl->winsock_started = true;
#endif
    auto const listener = impl->listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if(listener == INVALID) return fail("Could not create the GDB listener", socket_error());

    int const one = 1;
#ifdef _WIN32
    constexpr int option = SO_EXCLUSIVEADDRUSE;
#else
    constexpr int option = SO_REUSEADDR;
#endif
    if(setsockopt(listener, SOL_SOCKET, option, reinterpret_cast<char const*>(&one), sizeof(one)) != 0 ||
        !nonblocking(listener))
        return fail("Could not configure the GDB listener", socket_error());

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(uint16_t(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
        return fail("Could not bind the GDB port", socket_error());
    if(port == 0)
    {
#ifdef _WIN32
        int size = sizeof(address);
#else
        socklen_t size = sizeof(address);
#endif
        if(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) != 0)
            return fail("Could not read the assigned GDB port", socket_error());
    }
    if(listen(listener, 1) != 0) return fail("Could not listen for GDB", socket_error());
    impl->listening_port = ntohs(address.sin_port);
    return true;
}

void gdb_server_t::stop()
{
    disconnect();
    if(listening()) socket_close(impl->listener);
    impl->listener = INVALID;
    impl->listening_port = 0;
#ifdef _WIN32
    if(impl->winsock_started) WSACleanup();
    impl->winsock_started = false;
#endif
}

void gdb_server_t::disconnect() { impl->close_client(); }
bool gdb_server_t::listening() const { return impl->listener != INVALID; }
bool gdb_server_t::connected() const { return impl->client != INVALID; }
int gdb_server_t::port() const { return impl->listening_port; }
std::string const& gdb_server_t::error() const { return impl->error; }

void gdb_server_t::poll(absim::arduboy_t& target)
{
    if(!listening()) return;
    if(connected())
    {
        char buffer[8192];
        auto const received = recv(impl->client, buffer, sizeof(buffer), 0);
        if(received == 0 || (received < 0 && !socket_retry())) disconnect();
        for(int i = 0; i < received && connected(); ++i)
            impl->receive_byte(target, buffer[i]);
        flush();
        // Finish a detach before taking a new connection. The worker must
        // also see the disconnect before accepting another client.
        if(!connected() || impl->detaching) return;
    }

    auto const incoming = accept(impl->listener, nullptr, nullptr);
    if(incoming == INVALID) return;
    if(connected() || !target.core_state.cpu.decoded || !nonblocking(incoming))
    {
        socket_close(incoming);
        return;
    }

    int const one = 1;
    setsockopt(incoming, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char const*>(&one), sizeof(one));
#ifdef SO_NOSIGPIPE
    if(setsockopt(incoming, SOL_SOCKET, SO_NOSIGPIPE,
        reinterpret_cast<char const*>(&one), sizeof(one)) != 0)
    {
        socket_close(incoming);
        return;
    }
#endif
    impl->client = incoming;
    if(!target.is_present_state()) target.travel_to_present();
    target.debugger_state.paused = true;
    target.debugger_state.break_step = 0xffffffff;
    target.core_state.ps_rem = 0;
}

void gdb_server_t::flush()
{
    if(connected()) impl->flush();
}

bool gdb_server_t::step_requested() const { return impl->execution == impl_t::execution_t::stepping; }

void gdb_server_t::after_step(absim::arduboy_t const& target)
{
    if(!impl->step_range)
    {
        impl->stop_execution(5);
        return;
    }

    auto const& cpu = target.core_state.cpu;
    auto const pc = cpu.pc;
    auto const byte_address = uint32_t(pc) * 2;
    auto const& range = *impl->step_range;
    bool const remote_break = impl->is_breakpoint(pc);
    if(remote_break || cpu.should_autobreak() || pc >= cpu.decoded_prog.size() ||
        byte_address < range.begin || byte_address >= range.end)
        impl->stop_execution(5, remote_break ? std::optional<uint16_t>{pc} : std::nullopt);
}

void gdb_server_t::after_advance(absim::arduboy_t const& target)
{
    if(impl->execution != impl_t::execution_t::running || !target.debugger_state.paused) return;
    auto const pc = target.core_state.cpu.pc;
    impl->stop_execution(5, impl->is_breakpoint(pc) ? std::optional<uint16_t>{pc} : std::nullopt);
}

absim::instruction_breakpoints_t const* gdb_server_t::breakpoints() const
{
    return connected() ? &impl->breakpoints : nullptr;
}
