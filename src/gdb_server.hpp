#pragma once

#include "absim.hpp"

class gdb_server_t
{
public:
    gdb_server_t();
    ~gdb_server_t();

    bool start(int port);
    void stop();
    void disconnect();
    bool listening() const;
    bool connected() const;
    int port() const;
    std::string const& error() const;

    void poll(absim::arduboy_t& target);
    void flush();
    bool step_requested() const;
    void after_step(absim::arduboy_t const& target);
    void after_advance(absim::arduboy_t const& target);
    absim::instruction_breakpoints_t const* breakpoints() const;

private:
    struct impl_t;
    std::unique_ptr<impl_t> impl;
};

extern gdb_server_t gdb_server;
