// The game card's ROM, rebuilt from the extracted data (rom.h): read through the card bus as on the DS,
// each file through the VFS so a mod replaces it. The layout is the original's (a bigger mod file past
// the end, the FAT patched); gaps read 0xff; the three ranges the extraction drops stop the process.
#include "rom.h"
#ifndef _WIN32
#include "../../host/app/cartridge.h"
static const unsigned char *cartridge;
static size_t cartridge_size;
#endif
#include "enemy_overlays.h"
#include "text_patches.h"

extern "C" {
#include "../../host/app/host.h"     // khdays_host_tell_no_data
#include "../../host/app/instance.h" // khdays_host_user_folder
#include "../../host/app/files.h"    // khdays_host_write_file_atomic
#include "../mods/days.h"
#include "../mods/list.h"
#include "origin.h"
#include "session_log.h"
}
#include "../menus/saveworld.h"
#include "../rooms/added.h"

#include "khdays/assets/message.h" // lz_decompress
#include "khdays/vfs/filesystem.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <list>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;

// A path from UTF-8 text (fs::u8path's, deprecated in C++20).
fs::path utf8_path(std::string_view text)
{
    return fs::path(std::u8string(text.begin(), text.end()));
}

struct Region {
    u32 start;
    u32 end;
    int kind;  // what serves it: see read_region
    int index; // file id for kind GAME_FILE
};

enum { HEADER, SYSTEM_BLOB, FAT, GAME_FILE, UNEXTRACTED };

std::vector<u8> header;
std::vector<u8> fat; // as the game reads it (moved mod files patched in)
struct Blob {
    u32 start;
    std::vector<u8> bytes;
};
std::vector<Blob> blobs; // arm9, arm7, overlay table, fnt
constexpr int OVERLAY_TABLE_BLOB = 2;

// The header's game code and ROM version of the US release whose layout rom.h describes.
constexpr char US_GAME_CODE[] = "YKGE";
constexpr u32 GAME_CODE_AT = 0x0c;
constexpr u32 ROM_VERSION_AT = 0x1e;
constexpr u8 US_ROM_VERSION = 0;
bool us_card;
#ifndef _WIN32
// A mapped cartridge's overlay table as the game reads it (khdays_rom_init), and where it is on the card.
std::vector<u8> cartridge_overlays;
u32 cartridge_overlays_at;
#endif

// A US card's overlay table at the EU build's addresses: each 32-byte entry's RAM address and its
// static initializers' start and end (fields 1, 4 and 5; an empty one stays 0). Its file id and
// compressed size are the card's own.
void move_us_overlay_table(std::vector<u8> &table)
{
    constexpr u32 ENTRY = 32;
    constexpr int SHIFTED[] = {1, 4, 5};
    for (size_t at = 0; at + ENTRY <= table.size(); at += ENTRY) {
        for (const int field : SHIFTED) {
            u32 value;
            std::memcpy(&value, table.data() + at + 4 * field, 4);
            if (value != 0) {
                value += KHDAYS_US_SHIFT;
                std::memcpy(table.data() + at + 4 * field, &value, 4);
            }
        }
    }
}

// The enemies' overlays each at its own place (enemy_overlays.h): their RAM address and static initializers moved
// in the table, the DS's address kept (khdays_rom_overlay_home).
std::vector<u32> overlay_homes; // by overlay id; 0: not moved
void move_enemy_overlays(std::vector<u8> &table)
{
    constexpr u32 ENTRY = 32;
    for (size_t at = 0; at + ENTRY <= table.size(); at += ENTRY) {
        u32 entry[8];
        std::memcpy(entry, table.data() + at, sizeof(entry));
        if (entry[0] < KHDAYS_ENEMY_OVERLAY_FIRST || entry[0] > KHDAYS_ENEMY_OVERLAY_LAST) {
            continue;
        }
        const u32 home = entry[1];
        const u32 moved = KHDAYS_ENEMY_OVERLAYS + (entry[0] - KHDAYS_ENEMY_OVERLAY_FIRST) * KHDAYS_ENEMY_OVERLAY_SPAN;
        if (overlay_homes.size() <= entry[0]) {
            overlay_homes.resize(entry[0] + 1, 0);
        }
        overlay_homes[entry[0]] = home;
        for (const int field : {1, 4, 5}) {
            if (entry[field] != 0) {
                entry[field] = entry[field] - home + moved;
            }
        }
        std::memcpy(table.data() + at, entry, sizeof(entry));
    }
}

struct GameFile {
    fs::path path; // resolved through the VFS
    u32 size;
    std::vector<u8> bytes; // the port's wording of a file (text_patches.h), served from memory
};
std::vector<GameFile> files;
std::vector<std::string> game_paths; // by file id: the FNT's name, or _unnamed/file_NNNNN.bin
std::map<std::string, u32> file_ids; // the game's paths, as the FNT names them
std::vector<Region> regions;         // sorted by start
u32 image_end;                       // past everything placed

// The files the mods add (khdays_rom_add_file), by their paths in lower case: the image's range and id.
struct Added {
    u32 top, bottom, id;
};
std::map<std::string, Added> added;

std::string lower(std::string_view text)
{
    std::string s(text);
    for (char &c : s) {
        c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    }
    return s;
}

u32 le32(const u8 *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | static_cast<u32>(p[3]) << 24;
}
u16 le16(const u8 *p)
{
    return static_cast<u16>(p[0] | p[1] << 8);
}

// A path as UTF-8 (the message box's).
std::string utf8(const fs::path &p)
{
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

[[noreturn]] void fail(const std::string &what)
{
    std::fprintf(stderr, "rom: %s\n", what.c_str());
    std::fflush(stderr);
    // the player told too (a window's message box: the port may run with no console)
    std::error_code ec;
    const fs::path root = fs::absolute(khdays::vfs::data_root(), ec);
    khdays_host_tell_no_data(utf8(ec ? khdays::vfs::data_root() : root).c_str(), what.c_str());
    std::exit(8);
}

std::vector<u8> read_whole(const fs::path &path)
{
    std::ifstream in{path, std::ios::binary};
    if (!in) {
        fail("cannot read " + path.string());
    }
    return {std::istreambuf_iterator<char>(in), {}};
}

// FNT: file id -> game path.
void walk_fnt(const std::vector<u8> &fnt, u32 dir, const std::string &prefix, std::map<u32, std::string> &names)
{
    const u8 *entry = fnt.data() + 8 * (dir & 0xfff);
    const u8 *p = fnt.data() + le32(entry);
    u32 id = le16(entry + 4);
    for (;;) {
        const u8 type = *p++;
        if (type == 0) {
            return;
        }
        const std::string name(reinterpret_cast<const char *>(p), type & 0x7f);
        p += type & 0x7f;
        if (type & 0x80) {
            const u32 sub = le16(p);
            p += 2;
            walk_fnt(fnt, sub, prefix + name + "/", names);
        } else {
            names[id++] = prefix + name;
        }
    }
}

} // namespace

// Open files, most recently used first. The game reads a file in 0x200-byte blocks and opening costs
// most (a field's load reads about a hundred files), so up to 192 stay open, each with a buffer of up
// to 64 KB; a read that goes on where the last ended does not seek. Each thread has a reader of its
// own.
struct OpenFile {
    int id;
    std::vector<char> buffer;
    std::ifstream in;
    u32 at = ~0u; // where the next read would start without a seek
};
struct KhdaysRomReader {
    std::list<OpenFile> open_files;
};

namespace {

KhdaysRomReader card_reader;

OpenFile &handle(KhdaysRomReader &reader, int id)
{
    auto &open_files = reader.open_files;
    for (auto it = open_files.begin(); it != open_files.end(); ++it) {
        if (it->id == id) {
            open_files.splice(open_files.begin(), open_files, it);
            return open_files.front();
        }
    }
    if (open_files.size() >= 192) {
        open_files.pop_back();
    }
    open_files.emplace_front();
    OpenFile &f = open_files.front();
    f.id = id;
    f.buffer.resize(std::min<std::size_t>(64 * 1024, files[id].size + 1u));
    f.in.rdbuf()->pubsetbuf(f.buffer.data(), static_cast<std::streamsize>(f.buffer.size()));
    f.in.open(files[id].path, std::ios::binary);
    if (!f.in) {
        fail("cannot open " + files[id].path.string());
    }
    return f;
}

void read_region(KhdaysRomReader &reader, const Region &r, u32 offset, u8 *out, u32 size)
{
    const u32 at = offset - r.start;
    switch (r.kind) {
    case HEADER: std::memcpy(out, header.data() + at, size); return;
    case SYSTEM_BLOB: std::memcpy(out, blobs[r.index].bytes.data() + at, size); return;
    case FAT: std::memcpy(out, fat.data() + at, size); return;
    case GAME_FILE: {
        if (!files[r.index].bytes.empty()) {
            std::memcpy(out, files[r.index].bytes.data() + at, size);
            return;
        }
        OpenFile &f = handle(reader, r.index);
        if (f.at != at || !f.in) {
            f.in.clear();
            f.in.seekg(at);
        }
        f.in.read(reinterpret_cast<char *>(out), size);
        f.at = f.in ? at + size : ~0u;
        return;
    }
    default: {
        char message[96];
        std::snprintf(message, sizeof(message), "the game read ROM bytes the extraction does not keep (0x%08x)",
                      offset);
        fail(message);
    }
    }
}

} // namespace

namespace khdays::secondary {
void prewarm_model_secondaries(); // model_link.h also includes math declarations incompatible with this unit
}

// A world's archive, the map pictures or a language's map chains with what the rooms the mods add put in them and a
// replaced world's rooms' own heights (runtime/rooms/added.h) into `out`; false when they change nothing.
static bool added_rooms(const std::string &game_path, const fs::path &source, std::vector<u8> &out,
                        const std::vector<u8> *card_bytes = nullptr)
{
    khdays_rooms_load();
    std::vector<u8> bytes = source.empty() ? *card_bytes : read_whole(source);
    // a world's archive a mod replaces: its rooms' heights their own floors', where the game's do not hold them
    bool raised = false;
    if (game_path.rfind("mi/wd/wd_", 0) == 0 && khdays::vfs::find_in_mods(fs::path("files") / utf8_path(game_path))) {
        raised = khdays_rooms_own_heights(card_bytes ? *card_bytes :
            read_whole(khdays::vfs::data_root() / "nitrofs" / utf8_path(game_path)), bytes);
    }
    KhdaysGameFiles game;
    game.read = [](const std::string &other) {
        std::vector<u8> b;
        if (const auto path = khdays::vfs::resolve_original(other)) {
            std::ifstream file(*path, std::ios::binary);
            b.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        }
        return b;
    };
    if (khdays_rooms_merge(game_path, bytes, out, game))
        return true;
    if (raised)
        out = std::move(bytes);
    return raised;
}

// The VFS reads the mods on as the game started, in the list's order (runtime/mods/list.h).
static void give_vfs_the_mods()
{
    std::vector<fs::path> active;
    for (int i = 0; i < khdays_mods_started_count(); ++i) {
        if (const char *path = khdays_mods_started_path(i)) {
            active.push_back(utf8_path(path));
        }
    }
    khdays::vfs::set_mods(std::move(active));
}

#ifndef _WIN32
// The game files the port's own code reads by path through the VFS (the game's fonts its screens draw with:
// host/screens/ui_font.cpp, ui/pause.cpp, ui/save_numbers.cpp... and the HD fonts' measures) while it reads the
// cartridge itself, with no extracted data (the phone; KHDAYS_ROM): each one copied out of the cartridge once,
// into caches/cartridge-<game code>-<version>-<size>/ in the working folder (the phone's Documents), its
// nitrofs/ as the card holds it, its decompressed/ as the extraction's view has it ("X" for "X.z"), and found
// there from then on. The phone's settings menu said "the game's font text/font_eu_10.nftr was not found"
// without it. Any thread: the copying under a lock, through a reader of its own.
static std::optional<fs::path> cartridge_copy(const fs::path &rel, bool original)
{
    static std::mutex lock;
    static KhdaysRomReader *reader;
    static int told;
    const std::string game = rel.generic_string();
    if (header.size() < 0x200 || game.empty()) {
        return std::nullopt;
    }
    u32 offset = 0, size = 0;
    const bool packed = !original && khdays_rom_find((game + ".z").c_str(), &offset, &size);
    if (!packed && !khdays_rom_find(game.c_str(), &offset, &size)) {
        return std::nullopt;
    }
    char folder[96];
    std::snprintf(folder, sizeof(folder), "caches/cartridge-%.4s-%u-%zu/%s", reinterpret_cast<const char *>(header.data()) + GAME_CODE_AT,
                  static_cast<unsigned>(header[ROM_VERSION_AT]), cartridge_size, packed ? "decompressed" : "nitrofs");
    const fs::path copy = fs::path(folder) / rel;
    std::error_code ec;
    if (fs::is_regular_file(copy, ec)) {
        return copy;
    }
    std::lock_guard<std::mutex> held(lock);
    if (fs::is_regular_file(copy, ec)) {
        return copy; // (another thread's, meanwhile)
    }
    if (reader == nullptr) {
        reader = khdays_rom_reader_new();
    }
    std::vector<u8> bytes;
    const auto builtin = file_ids.find(packed ? game + ".z" : game);
    if (offset >= cartridge_size && builtin != file_ids.end()) {
        // Mods relocate rooms in the virtual FAT. The persistent fallback cache holds only cartridge bytes.
        const u8 *entry = cartridge + le32(cartridge + 0x48) + 8 * builtin->second;
        const u32 begin = le32(entry), end = le32(entry + 4);
        if (end < begin || end > cartridge_size)
            return std::nullopt;
        bytes.assign(cartridge + begin, cartridge + end);
        if (packed) {
            try {
                bytes = khdays::assets::lz_decompress(bytes);
            } catch (...) {
                return std::nullopt;
            }
        }
    } else if (packed) {
        u8 *data = nullptr;
        u32 n = 0;
        if (!khdays_rom_file_data(reader, (game + ".z").c_str(), -1, &data, &n)) {
            return std::nullopt;
        }
        bytes.assign(data, data + n);
        std::free(data);
    } else {
        bytes.resize(size);
        if (size > 0) {
            khdays_rom_reader_read(reader, offset, bytes.data(), size);
        }
    }
    const std::string where = utf8(copy);
    if (!khdays_host_write_file_atomic(where.c_str(), bytes.data(), bytes.size())) {
        std::fprintf(stderr, "rom: %s could not be copied out of the cartridge to %s\n", game.c_str(), where.c_str());
        return std::nullopt;
    }
    if (told++ < 40) {
        std::fprintf(stderr, "rom: %s copied out of the cartridge to %s (%zu bytes%s): the port's own code reads it by path\n",
                     game.c_str(), where.c_str(), bytes.size(), packed ? ", decompressed" : "");
        std::fflush(stderr);
    }
    khdays_log("rom: %s copied out of the cartridge to %s (%zu bytes%s)", game.c_str(), where.c_str(), bytes.size(),
               packed ? ", decompressed" : "");
    return copy;
}
#endif

extern "C" int khdays_rom_init(void)
{
    khdays_days_unpack_all("mods");                      // the .days mods' files copied out where the VFS reads them
    khdays_mods_scan("mods", khdays_host_user_folder()); // the VFS's mods root, beside the game
    khdays_mods_start();
    give_vfs_the_mods();
    khdays::secondary::prewarm_model_secondaries();
#ifndef _WIN32
    const char *rom = std::getenv("KHDAYS_ROM");
#ifdef KHDAYS_IOS
    rom = "Kh358.nds"; // process working directory is the app's Documents
#endif
    if (rom) {
        cartridge = khdays_cartridge_open(rom, &cartridge_size);
        if (!cartridge) {
            khdays_host_tell_no_data(rom, "Expected a supported European 358/2 Days cartridge");
            return 0;
        }
        header.assign(cartridge, cartridge + 512);
        khdays::vfs::set_fallback(cartridge_copy); // the game's files by path, for the port's own code
        us_card = std::memcmp(header.data() + GAME_CODE_AT, US_GAME_CODE, 4) == 0 &&
                  header[ROM_VERSION_AT] == US_ROM_VERSION;
        // the overlay table as the game reads it (a US card's at the EU addresses, the enemies' overlays each
        // at its own place: enemy_overlays.h), served over the card's own bytes by read_rom
        cartridge_overlays_at = le32(cartridge + 0x50);
        cartridge_overlays.assign(cartridge + cartridge_overlays_at,
                                  cartridge + cartridge_overlays_at + le32(cartridge + 0x54));
        if (us_card) {
            move_us_overlay_table(cartridge_overlays);
        }
        move_enemy_overlays(cartridge_overlays);
        const u32 fnt = le32(cartridge + 0x40), fat_at = le32(cartridge + 0x48);
        std::map<u32, std::string> names;
        walk_fnt({cartridge + fnt, cartridge + fnt + le32(cartridge + 0x44)}, 0xf000, "", names);
        fat.assign(cartridge + fat_at, cartridge + fat_at + le32(cartridge + 0x4c));
        game_paths.resize(fat.size() / 8);
        files.resize(fat.size() / 8); // the card's own are read from its bytes; a mod's added file's id is past them
        for (u32 id = 0; id < game_paths.size(); ++id) {
            char unnamed[32];
            std::snprintf(unnamed, sizeof(unnamed), "_unnamed/file_%05u.bin", id);
            const auto found = names.find(id);
            game_paths[id] = found == names.end() ? unnamed : found->second;
            file_ids[game_paths[id]] = id;
            u32 begin = le32(fat.data() + 8 * id), end = le32(fat.data() + 8 * id + 4);
            if (end > begin) regions.push_back({begin, end, GAME_FILE, static_cast<int>(id)});
        }
        std::sort(regions.begin(), regions.end(), [](const Region &a, const Region &b) { return a.start < b.start; });
        // the files the mods add (khdays_rom_add_file) go past the card's bytes
        image_end = std::max(le32(cartridge + 0x80), static_cast<u32>(cartridge_size));
        if (khdays_mods_started_count()) {
            khdays_rooms_load();
            for (u32 id = 0; id < game_paths.size(); ++id) {
                const auto &name = game_paths[id];
                if (!khdays_rooms_serves(name))
                    continue;
                const auto replacement = khdays::vfs::find_in_mods(fs::path("files") / utf8_path(name));
                if (!replacement && !khdays_rooms_added())
                    continue;
                const u32 begin = le32(cartridge + fat_at + 8 * id), end = le32(cartridge + fat_at + 8 * id + 4);
                if (end < begin || end > cartridge_size)
                    fail("invalid cartridge file " + name);
                const std::vector<u8> original(cartridge + begin, cartridge + end);
                std::vector<u8> merged;
                if (!added_rooms(name, replacement.value_or(fs::path{}), merged, &original)) {
                    if (!replacement)
                        continue;
                    merged = read_whole(*replacement);
                }
                if (static_cast<uint64_t>(image_end) + 0x200 + merged.size() > UINT32_MAX)
                    fail("room archive exceeds cartridge address space");
                const u32 placed = (image_end + 0x1ff) & ~0x1ffu;
                image_end = placed + static_cast<u32>(merged.size());
                files[id] = {{}, static_cast<u32>(merged.size()), std::move(merged)};
                for (unsigned b = 0; b < 4; ++b) {
                    fat[id * 8 + b] = static_cast<u8>(placed >> (8 * b));
                    fat[id * 8 + 4 + b] = static_cast<u8>(image_end >> (8 * b));
                }
                regions.push_back({placed, image_end, GAME_FILE, static_cast<int>(id)});
                if (name.rfind("mi/wd/wd_", 0) == 0)
                    khdays_origin_want();
            }
        }
        return 1;
    }
#endif
    if (!khdays::vfs::autodetect_data_root()) {
        std::error_code ec;
        const fs::path searched = fs::absolute("data/extracted", ec);
        std::fprintf(stderr, "rom: no extracted data under data/extracted\n");
        khdays_host_tell_no_data(utf8(ec ? fs::path("data/extracted") : searched).c_str(), nullptr);
        return 0;
    }
    khdays_days_check_originals(utf8(khdays::vfs::data_root() / "nitrofs").c_str());
    const fs::path system = khdays::vfs::data_root() / "system";
    header = read_whole(system / "header.bin");
    if (header.size() != 0x200) {
        fail("system/header.bin is not a 0x200-byte cartridge header (re-run the extractor)");
    }
    const auto field = [](u32 offset) { return le32(header.data() + offset); };
    us_card =
        std::memcmp(header.data() + GAME_CODE_AT, US_GAME_CODE, 4) == 0 && header[ROM_VERSION_AT] == US_ROM_VERSION;

    const struct {
        const char *name;
        u32 offset_field;
        u32 size_field;
    } system_files[] = {
        {"arm9.bin", 0x20, 0x2c},
        {"arm7.bin", 0x30, 0x3c},
        {"arm9_overlay_table.bin", 0x50, 0x54},
        {"fnt.bin", 0x40, 0x44},
    };
    regions.push_back({0, 0x200, HEADER, 0});
    for (const auto &s : system_files) {
        Blob blob{field(s.offset_field), read_whole(system / s.name)};
        if (blob.bytes.size() != field(s.size_field)) {
            fail(std::string("system/") + s.name + " does not match the header's size");
        }
        regions.push_back({blob.start, blob.start + static_cast<u32>(blob.bytes.size()), SYSTEM_BLOB,
                           static_cast<int>(blobs.size())});
        blobs.push_back(std::move(blob));
    }
    if (us_card) {
        move_us_overlay_table(blobs[OVERLAY_TABLE_BLOB].bytes);
    }
    move_enemy_overlays(blobs[OVERLAY_TABLE_BLOB].bytes);
    fat = read_whole(system / "fat.bin");
    regions.push_back({field(0x48), field(0x48) + static_cast<u32>(fat.size()), FAT, 0});

    // Data the extraction does not keep (see the file comment).
    regions.push_back({0x200, 0x4000, UNEXTRACTED, 0});
    regions.push_back({field(0x20) + field(0x2c), field(0x50), UNEXTRACTED, 0});
    if (field(0x68) != 0) {
        const u32 banner = field(0x68);
        // Banner version 1 is 0x840 bytes; later versions are larger, and
        // the start is enough to stop on.
        regions.push_back({banner, banner + 0x840, UNEXTRACTED, 0});
    }

    // Files, by FAT id, through the VFS.
    std::map<u32, std::string> names;
    walk_fnt(blobs[3].bytes, 0xf000, "", names);
    for (const auto &[id, name] : names) {
        file_ids[name] = id;
    }
    const u32 count = static_cast<u32>(fat.size() / 8);
    u32 rom_end = field(0x80);
    files.resize(count);
    game_paths.resize(count);
    for (u32 id = 0; id < count; ++id) {
        const u32 start = le32(fat.data() + 8 * id);
        const u32 end = le32(fat.data() + 8 * id + 4);
        char unnamed[32];
        std::snprintf(unnamed, sizeof(unnamed), "_unnamed/file_%05u.bin", id);
        const auto it = names.find(id);
        const std::string game_path = it != names.end() ? it->second : unnamed;
        const auto path = khdays::vfs::resolve_original(game_path);
        if (!path) {
            fail("no file for " + game_path);
        }
        // a mission world a mod replaces (the studio's map editor): its rooms' models named from the start,
        // so the mod's are drawn even with HD graphics off (models.cpp)
        if (game_path.rfind("mi/wd/wd_", 0) == 0 &&
            khdays::vfs::find_in_mods(fs::path("files") / utf8_path(game_path))) {
            khdays_origin_want();
        }
        std::vector<u8> worded;
        if (khdays_text_patch(game_path, *path, worded)) {
            const u32 bytes = static_cast<u32>(worded.size());
            files[id] = {*path, bytes, std::move(worded)};
        } else if (khdays_rooms_serves(game_path) && added_rooms(game_path, *path, worded)) {
            const u32 bytes = static_cast<u32>(worded.size()); // the mods' rooms put after the world's own, their maps
            files[id] = {*path, bytes, std::move(worded)};
            if (game_path.rfind("mi/wd/wd_", 0) == 0)
                khdays_origin_want(); // their models named from the start, drawn as the mods' (models.cpp)
        } else {
            files[id] = {*path, static_cast<u32>(fs::file_size(*path)), {}};
        }
        const u32 size = files[id].size;
        game_paths[id] = game_path;
        u32 placed = start;
        if (size != end - start) {
            // A mod of another size: past everything else, 0x200-aligned.
            placed = (rom_end + 0x1ff) & ~0x1ffu;
            rom_end = placed + size;
            for (int b = 0; b < 4; ++b) {
                fat[8 * id + b] = static_cast<u8>(placed >> (8 * b));
                fat[8 * id + 4 + b] = static_cast<u8>((placed + size) >> (8 * b));
            }
        }
        if (size != 0) {
            regions.push_back({placed, placed + size, GAME_FILE, static_cast<int>(id)});
        }
    }
    std::sort(regions.begin(), regions.end(), [](const Region &a, const Region &b) { return a.start < b.start; });
    image_end = rom_end;
    return 1;
}

namespace {

// A file the game does not have placed past everything else: read from `where`, or served from `bytes`.
int add(const char *path, const fs::path &where, std::uint64_t size, std::vector<u8> bytes)
{
    if (size == 0 || size > 0xffffffffull - image_end - 0x200u) {
        return 0;
    }
    const u32 placed = (image_end + 0x1ff) & ~0x1ffu;
    const u32 id = static_cast<u32>(files.size());
    image_end = placed + static_cast<u32>(size);
    files.push_back({where, static_cast<u32>(size), std::move(bytes)});
    game_paths.emplace_back(path);
    regions.push_back({placed, image_end, GAME_FILE, static_cast<int>(id)}); // the last: still in order
    added[lower(path)] = {placed, image_end, id};
    return 1;
}

} // namespace

extern "C" int khdays_rom_add_file(const char *path, const char *disk)
{
    const fs::path where = utf8_path(disk);
    std::error_code ec;
    const auto size = fs::file_size(where, ec);
    return !ec && add(path, where, size, {});
}

extern "C" int khdays_rom_add_bytes(const char *path, const unsigned char *data, unsigned int size)
{
    return add(path, {}, size, std::vector<u8>(data, data + size));
}

extern "C" int khdays_rom_add_alias(const char *path, const char *game_path)
{
    const auto it = file_ids.find(game_path);
    if (it == file_ids.end()) {
        return 0;
    }
    const u32 id = it->second;
    added[lower(path)] = {le32(fat.data() + 8 * id), le32(fat.data() + 8 * id + 4), id};
    return 1;
}

extern "C" int khdays_rom_added_file(const char *path, unsigned int *bounds)
{
    if (added.empty()) {
        return 0;
    }
    while (*path == '/') {
        ++path;
    }
    const auto it = added.find(lower(path));
    if (it == added.end()) {
        return 0;
    }
    bounds[0] = it->second.top;
    bounds[1] = it->second.bottom;
    bounds[2] = it->second.id;
    khdays_log("rom: the game opened %s, a mod's (the image's 0x%08x-0x%08x)", path, it->second.top, it->second.bottom);
    return 1;
}

extern "C" const u8 *khdays_rom_header(void)
{
    return header.data();
}

extern "C" int khdays_rom_is_us(void)
{
    return us_card ? 1 : 0;
}

extern "C" u32 khdays_rom_overlay_home(int id)
{
    return id >= 0 && static_cast<size_t>(id) < overlay_homes.size() ? overlay_homes[static_cast<size_t>(id)] : 0;
}

extern "C" int khdays_rom_language(int language)
{
    constexpr int ENGLISH = 1;
    constexpr int FRENCH = 2;
    return us_card && language != ENGLISH && language != FRENCH ? ENGLISH : language;
}

namespace {

// The regions are read-only once khdays_rom_init has built them, so any
// thread can read them with a reader of its own.
void read_rom(KhdaysRomReader &reader, u32 offset, u8 *destination, u32 size)
{
#ifndef _WIN32
    if (cartridge && offset < cartridge_size) {
        // the card's own bytes, the overlay table as khdays_rom_init moved it over them; what is past the card
        // (a file a mod added, the padding) is read below
        const u32 count = static_cast<u32>(std::min<size_t>(size, cartridge_size - offset));
        std::memcpy(destination, cartridge + offset, count);
        const std::uint64_t from = std::max<std::uint64_t>(offset, cartridge_overlays_at);
        const std::uint64_t to = std::min<std::uint64_t>(static_cast<std::uint64_t>(offset) + count,
                                     static_cast<std::uint64_t>(cartridge_overlays_at) + cartridge_overlays.size());
        if (from < to) {
            std::memcpy(destination + (from - offset), cartridge_overlays.data() + (from - cartridge_overlays_at),
                        static_cast<size_t>(to - from));
        }
        const u32 fat_at = le32(cartridge + 0x48);
        const auto first = std::max(offset, fat_at);
        const auto last = std::min<uint64_t>(static_cast<uint64_t>(offset) + count, fat_at + fat.size());
        if (first < last)
            std::memcpy(destination + (first - offset), fat.data() + (first - fat_at), last - first);
        offset += count;
        destination += count;
        size -= count;
    }
#endif
    while (size != 0) {
        // The last region starting at or before offset.
        auto it = std::upper_bound(regions.begin(), regions.end(), offset,
                                   [](u32 value, const Region &r) { return value < r.start; });
        u32 chunk;
        if (it != regions.begin() && offset < std::prev(it)->end) {
            const Region &r = *std::prev(it);
            chunk = std::min(size, r.end - offset);
            read_region(reader, r, offset, destination, chunk);
        } else {
            // Padding up to the next region.
            const u32 next = it != regions.end() ? it->start : 0xffffffffu;
            chunk = std::min(size, next - offset);
            std::memset(destination, 0xff, chunk);
        }
        offset += chunk;
        destination += chunk;
        size -= chunk;
    }
}

} // namespace

extern "C" void khdays_rom_read(u32 offset, u8 *destination, u32 size)
{
    khdays_saveworld_card_read(offset); /* the mission worlds' archives read: the save list's world */
    read_rom(card_reader, offset, destination, size);
}

extern "C" KhdaysRomReader *khdays_rom_reader_new(void)
{
    return new KhdaysRomReader;
}

extern "C" void khdays_rom_reader_read(KhdaysRomReader *reader, u32 offset, u8 *destination, u32 size)
{
    read_rom(*reader, offset, destination, size);
}

extern "C" int khdays_rom_file_data(KhdaysRomReader *reader, const char *path, int entry, u8 **data, u32 *size)
{
    u32 top = 0, bytes = 0;
    std::vector<u8> out;
    bool packed = false;
    *data = nullptr;
    *size = 0;
    if (!khdays_rom_find(path, &top, &bytes)) {
        return 0;
    }
    if (entry < 0) {
        const std::size_t n = std::strlen(path);
        out.resize(bytes);
        read_rom(*reader, top, out.data(), bytes);
        packed = n > 2 && std::strcmp(path + n - 2, ".z") == 0;
    } else {
        u8 head[0x10], at[2], raw[4];
        if (bytes < sizeof(head)) {
            return 0;
        }
        read_rom(*reader, top, head, sizeof(head));
        const u32 count = le16(head + 2) & 0x1ffu;
        if (head[0] != 'P' || head[1] != '2' || static_cast<u32>(entry) >= count) {
            return 0;
        }
        read_rom(*reader, top + 0x10 + 2 * static_cast<u32>(entry), at, sizeof(at));
        read_rom(*reader, top + 0x10 + (count + 1) / 2 * 4 + 4 * static_cast<u32>(entry), raw, sizeof(raw));
        const u32 within = le32(head + 0xc) + (static_cast<u32>(le16(at)) << 9);
        const u32 length = le32(raw) & 0x7fffffffu;
        if (within > bytes || length > bytes - within) {
            return 0;
        }
        out.resize(length);
        read_rom(*reader, top + within, out.data(), length);
        packed = (le32(raw) & 0x80000000u) != 0;
    }
    if (packed) {
        try {
            out = khdays::assets::lz_decompress(out);
        } catch (...) {
            return 0;
        }
    }
    *data = static_cast<u8 *>(std::malloc(out.empty() ? 1 : out.size()));
    if (*data == nullptr) {
        return 0;
    }
    if (!out.empty()) {
        std::memcpy(*data, out.data(), out.size());
    }
    *size = static_cast<u32>(out.size());
    return 1;
}

extern "C" int khdays_rom_find(const char *path, u32 *offset, u32 *size)
{
    while (*path == '/') {
        ++path;
    }
    const auto it = file_ids.find(path);
    if (it == file_ids.end()) {
        const auto more = added.find(lower(path)); // a file a mod adds
        if (more == added.end()) {
            return 0;
        }
        *offset = more->second.top;
        *size = more->second.bottom - more->second.top;
        return 1;
    }
    *offset = le32(fat.data() + 8 * it->second);
    *size = le32(fat.data() + 8 * it->second + 4) - *offset;
    return 1;
}

extern "C" int khdays_rom_file_count(void)
{
    return static_cast<int>(fat.size() / 8); // the table's files, not the mods' added ones
}

extern "C" int khdays_rom_file_info(int id, char *path, int size, u32 *offset, u32 *bytes)
{
    if (id < 0 || id >= khdays_rom_file_count()) {
        return 0;
    }
    const std::string &name = game_paths[static_cast<std::size_t>(id)];
    if (name.size() + 1 > static_cast<std::size_t>(size)) {
        return 0;
    }
    std::memcpy(path, name.c_str(), name.size() + 1);
    *offset = le32(fat.data() + 8 * id);
    *bytes = le32(fat.data() + 8 * id + 4) - *offset;
    return 1;
}

extern "C" int khdays_rom_file_at(u32 offset, char *path, int size, u32 *within)
{
    const auto it = std::upper_bound(regions.begin(), regions.end(), offset,
                                     [](u32 value, const Region &r) { return value < r.start; });
    if (it == regions.begin() || offset >= std::prev(it)->end || std::prev(it)->kind != GAME_FILE) {
        return 0;
    }
    const Region &r = *std::prev(it);
    const std::string &name = game_paths[static_cast<std::size_t>(r.index)];
    if (name.size() + 1 > static_cast<std::size_t>(size)) {
        return 0;
    }
    std::memcpy(path, name.c_str(), name.size() + 1);
    *within = offset - r.start;
    return 1;
}

extern "C" int khdays_rom_area_at(u32 offset, char *name, int size, u32 *start, u32 *end)
{
    // the system blobs in the order khdays_rom_init reads them
    static const char *const blob_names[] = {"(the ARM9 binary)", "(the ARM7 binary)", "(the overlay table)",
                                             "(the FNT)"};
    const auto it = std::upper_bound(regions.begin(), regions.end(), offset,
                                     [](u32 value, const Region &r) { return value < r.start; });
    if (it == regions.begin() || offset >= std::prev(it)->end) {
        return 0;
    }
    const Region &r = *std::prev(it);
    std::string what;
    switch (r.kind) {
    case HEADER: what = "(the header)"; break;
    case SYSTEM_BLOB: what = r.index >= 0 && r.index < 4 ? blob_names[r.index] : "(a system file)"; break;
    case FAT: what = "(the FAT)"; break;
    case GAME_FILE: what = game_paths[static_cast<std::size_t>(r.index)]; break;
    default: return 0;
    }
    if (what.size() + 1 > static_cast<std::size_t>(size)) {
        return 0;
    }
    std::memcpy(name, what.c_str(), what.size() + 1);
    *start = r.start;
    *end = r.end;
    return 1;
}

extern "C" int khdays_mods_find(const char *relative, char *path, int size)
{
    const auto found = khdays::vfs::find_in_mods(utf8_path(relative));
    if (!found) {
        return 0;
    }
    const auto utf8 = found->u8string();
    const std::string text(utf8.begin(), utf8.end());
    if (text.size() + 1 > static_cast<std::size_t>(size)) {
        return 0;
    }
    std::memcpy(path, text.c_str(), text.size() + 1);
    return 1;
}
