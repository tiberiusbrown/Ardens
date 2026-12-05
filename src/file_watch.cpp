#include "common.hpp"

#ifdef __EMSCRIPTEN__

void file_watch(std::string const& filename) { (void)filename; }
void file_watch_clear() {}
void file_watch_check() {}

#else

#include <chrono>
#include <fstream>
#include <mutex>

#ifdef _WIN32
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <optional>
#include <string_view>
#endif

#include <filewatch/FileWatch.hpp>

constexpr uint64_t RELOAD_AFTER_MS = 500;

using Watch = filewatch::FileWatch<std::string>;

#ifdef _WIN32
constexpr uint64_t POLL_INTERVAL_MS = 500;
using FileStamp = std::pair<std::filesystem::file_time_type, uintmax_t>;

static bool is_wsl_path(std::string path)
{
    std::replace(path.begin(), path.end(), '/', '\\');
    std::transform(path.begin(), path.end(), path.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });

    std::string_view unc(path);
    if(unc.substr(0, 8) == R"(\\?\unc\)")
        unc.remove_prefix(8);
    else if(unc.substr(0, 2) == R"(\\)")
        unc.remove_prefix(2);
    else
        return false;

    auto const host = unc.substr(0, unc.find('\\'));
    return host == "wsl.localhost" || host == "wsl$";
}

static std::optional<FileStamp> file_stamp(std::filesystem::path const& path)
{
    std::error_code ec;
    auto const modified = std::filesystem::last_write_time(path, ec);
    if(ec)
        return std::nullopt;
    auto const size = std::filesystem::file_size(path, ec);
    if(ec)
        return std::nullopt;
    return FileStamp{modified, size};
}
#endif

struct WatchedFile
{
    std::string filename;
    uint64_t reload_at = 0;
#ifdef _WIN32
    std::filesystem::path poll_path;
    std::optional<FileStamp> stamp;
    uint64_t poll_at = 0;
#endif
    std::unique_ptr<Watch> watch;
};

static std::mutex reload_mutex;
static WatchedFile hex_file;
static WatchedFile bin_file;

static uint64_t monotonic_ms()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

static void clear_watch(WatchedFile& file)
{
    file.watch.reset();
    file = {};
}

static void set_watch(WatchedFile& file, std::string const& filename)
{
    if(file.filename == filename)
        return;

    clear_watch(file);
    file.filename = filename;
#ifdef _WIN32
    // WSL shares do not support ReadDirectoryChangesW. A pending watch can
    // block when FileWatch waits for cancellation during replacement or exit.
    if(is_wsl_path(filename))
    {
        file.poll_path = std::filesystem::u8path(filename);
        file.stamp = file_stamp(file.poll_path);
        file.poll_at = monotonic_ms() + POLL_INTERVAL_MS;
        return;
    }
#endif
    file.watch = std::make_unique<Watch>(filename, [&file](std::string const&, filewatch::Event event) {
        if(event != filewatch::Event::modified &&
            event != filewatch::Event::added &&
            event != filewatch::Event::renamed_new) return;
        std::lock_guard<std::mutex> lock(reload_mutex);
        file.reload_at = monotonic_ms() + RELOAD_AFTER_MS;
    });
}

void file_watch(std::string const& filename)
{
    if(ends_with(filename, ".hex")
#ifdef ARDENS_ELF_DEBUG
        || ends_with(filename, ".elf")
#endif
        )
        set_watch(hex_file, filename);
    if(ends_with(filename, ".bin"))
        set_watch(bin_file, filename);
#ifndef ARDENS_NO_ARDUBOY_FILE
    if(ends_with(filename, ".arduboy"))
    {
        clear_watch(bin_file);
        set_watch(hex_file, filename);
    }
#endif
}

void file_watch_clear()
{
    clear_watch(hex_file);
    clear_watch(bin_file);
}

static bool check_file(WatchedFile& file, uint64_t now)
{
#ifdef _WIN32
    if(!file.poll_path.empty() && now >= file.poll_at)
    {
        file.poll_at = now + POLL_INTERVAL_MS;
        auto stamp = file_stamp(file.poll_path);
        if(stamp != file.stamp)
        {
            file.stamp = stamp;
            file.reload_at = stamp ? now + RELOAD_AFTER_MS : 0;
        }
    }
#endif
    {
        std::lock_guard<std::mutex> lock(reload_mutex);
        if(!file.reload_at || now < file.reload_at)
            return false;
        file.reload_at = 0;
    }

#ifdef _WIN32
    auto f = file.poll_path.empty()
        ? std::ifstream(file.filename, std::ios::binary)
        : std::ifstream(file.poll_path, std::ios::binary);
#else
    std::ifstream f(file.filename, std::ios::binary);
#endif
    if(!f)
    {
        std::lock_guard<std::mutex> lock(reload_mutex);
        if(!file.reload_at)
            file.reload_at = monotonic_ms();
        return false;
    }
    disconnect_linked_secondary_arduboy();
    app.dropfile_err = load_primary_file(file.filename.c_str(), f);
    return true;
}

void file_watch_check()
{
    // Keep pending notifications and polling timestamps for after detach.
    if(gdb_controls_target()) return;
    auto const now = monotonic_ms();
    if(check_file(hex_file, now))
    {
        // Keep the user's current rotation on hot reload.
        app.emulator->program_state.orientation.clear();
    }
    check_file(bin_file, now);
}

#endif
