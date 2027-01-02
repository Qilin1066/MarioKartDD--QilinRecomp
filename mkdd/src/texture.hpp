// Textures from guest memory (texture.cpp): GX's formats decoded to RGBA8,
// cached by what they were decoded from, and the textures EFB copies make.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "gx.hpp"

namespace mkdd::gx {

// BP 0x65: copy `bytes` of palette from guest memory into TMEM.
void load_tlut(uint32_t source, uint32_t tmem_address, uint32_t bytes);

// The texture texture map `map` names in the BP registers `bp`: its id,
// decoded into `frame` if it's new or its memory changed. Width and height
// out. -1 if the map has no address.
int32_t texture_for(const uint32_t* bp, unsigned map, Frame& frame, uint32_t& width, uint32_t& height);
// One more whenever texture_for's answer for the same registers may have changed (the recorder's thread).
inline uint64_t g_textures_serial = 1;

// An EFB copy to a texture at `address` in copy format `format` (Copy::format, for the bytes it
// covers): the id it becomes. Later reads of
// a texture of that size at that address get the copy, until the game
// writes that memory.
int32_t texture_from_copy(uint32_t address, uint32_t width, uint32_t height, uint32_t format, Frame& frame);

// Once per frame: forget what hasn't been used for a while (ten seconds; an EFB copy only once its
// memory has changed as well, as it can't be made again), and past kCacheEntries
// textures or kCacheBytes of them decoded, what was used least recently. Without that bound a
// palette changed every frame (a fade) makes a texture a frame, each kept ten seconds: 600 of them,
// gigabytes for a large one, and an image (one memory allocation) each, where some drivers allow
// 4096 allocations in all.
inline constexpr size_t kCacheEntries = 2048;
inline constexpr size_t kCacheBytes = size_t(512) << 20;
void textures_end_frame(Frame& frame);
// BP 0x66: the GPU's texture cache was invalidated (texture data may have changed).
void textures_invalidated();
// The renderer's device was lost, and its textures with it (device_loss.hpp): from the next frame's end every texture is
// decoded and sent again as it is used. Any thread.
void send_textures_again();
// The first frame (Frame::serial) since then that has all it uses; UINT64_MAX while none has been recorded. 0: never lost.
uint64_t textures_whole_from();

// ---- copies the CPU reads (Copy::to_memory), answered on the game's thread
//
// The game copies 2x2 pixels of depth and reads them on the CPU in its next pass's
// calculation, where the console's GPU has long made the copy (ZCaptureNode::getZValue: is a
// player's mark or the sun hidden?). The renderer submits the work up to such a copy as soon
// as it has recorded it; the game's read waits for that (mtxtag.cpp's wrapper). Copies are
// told apart by their destination (physical, MEM1).
//
// The recorder: a frame handed to the renderer, with its copies for the CPU on their way.
void cpu_copies_queued(const Frame& frame);
// The renderer: the copy to `dest` (`rgba`: 4 bytes a pixel, rows of 4 pixels; good until
// cpu_copies_reached passes `ticket`; null: not read back, memory is left) is ready once the
// GPU passes `ticket`.
// `pixels`: what the four bytes are: the copy's texture, red first, or the depth buffer's own numbers
// (a float, or 24 bits), made into a Z24X8 copy's bytes here.
enum class CpuPixels : uint8_t { rgba, depth_float, depth_24 };
void cpu_copy_submitted(uint32_t dest, uint64_t ticket, const uint8_t* rgba, uint32_t width, uint32_t height, CpuPixels pixels = CpuPixels::rgba);
// A depth pixel's bytes as copy.frag makes a Z24X8 copy's: the number's three, highest first, and 255.
void depth_copy_bytes(const uint8_t* depth, CpuPixels pixels, uint8_t rgba[4]);
// The renderer: the GPU has passed `ticket`: those copies go to guest memory now.
void cpu_copies_reached(uint64_t ticket);
// The main thread: a frame taken from the recorder goes back without being drawn (the window closed while no graphics
// card is there): its copies for the CPU won't come, and nothing waits for them.
void frame_dropped(const Frame& frame);
// How a waiting thread waits for the GPU to pass a ticket (the renderer's timeline
// semaphore; true if it did within the time). Passing null cancels pending reads
// and waits for any active callback before the caller destroys its context.
using TicketWait = bool (*)(void* context, uint64_t ticket, uint64_t timeout_ns);
void set_ticket_wait(TicketWait wait, void* context);
// The renderer: it took a frame to draw (a step on its way to the copies a game's thread waits for).
void cpu_copies_progress();
// The renderer: a frame is being drawn while one of these lives. A thread waiting for a copy then waits
// on, however long a busy machine keeps the renderer from its next step (5 s in all, as below).
struct CpuCopiesDrawing {
    CpuCopiesDrawing();
    ~CpuCopiesDrawing();
    CpuCopiesDrawing(const CpuCopiesDrawing&) = delete;
    CpuCopiesDrawing& operator=(const CpuCopiesDrawing&) = delete;
};
// The game's thread: every copy to `dest` handed to the renderer is in guest memory on
// return (false, logged: the renderer drew nothing for a second before reaching it, or it took
// more than 5 s in all; or nothing renders).
bool await_cpu_copy(uint32_t dest);
// Whether those reads wait at all (gpu_load.hpp's CopyPatience): not, they take what memory holds, the copy before.
void set_copies_awaited(bool on);
// Waits that found a copy not yet in memory, and their time in all (for the log).
void cpu_copy_waits(uint64_t& waits, uint64_t& ns);

// GX's texture formats and their sizes in memory.
uint32_t texture_bytes(unsigned format, uint32_t width, uint32_t height);
// Decode one level (tests): RGBA8 out, width * height * 4 bytes.
void decode_texture(unsigned format, const uint8_t* src, uint32_t width, uint32_t height, const uint8_t* tlut,
                    unsigned tlut_format, uint8_t* out);

// ---- texture packs: textures dumped to PNG files, and PNG files drawn in their place (texture.cpp)
//
// A texture is known by what the game gave the GPU for it, not where: a hash of its bytes in guest
// memory (every mip level the sampler reaches), its format, size and level count, and for the
// palette formats (C4, C8, C14X2) a second hash of the palette's colours and format, so one
// picture under two palettes is two textures. Its file is <hash>_<format>_<width>x<height>.png,
// with _<palette hash> before .png for a palette format: 1a2b3c4d5e6f7a8b_CMPR_128x64.png,
// 0123456789abcdef_C8_64x64_fedcba9876543210.png. The hashes are a file format: the same bytes
// give the same name on every system and in every version (pack_id must never change).
//
// Dumping saves each texture decoded, once a run, as RGBA8 (its first level), to the dump folder;
// a file already there is kept. A place in memory whose texture changes three times running within
// half a second of the last (a movie's frame, an animation the CPU writes) is not dumped again until
// it rests. Loading: every PNG so named in the load folder, or in folders inside it, is drawn in that
// texture's place, at any size; its mip levels are made (2x2 averages) as many as the original has,
// plus one for each doubling of its size, and the draw's LOD range moves by those (Texture::lod_shift),
// so the same distances pick the same detail. The files are read, written and given their levels on
// a thread of their own: the game's thread never waits for the disk (the original is drawn until its
// replacement is ready, a frame or two). Textures are hashed for this only while there is something
// to dump or replace, and then only when one is decoded (new, or its memory written), never per frame.
struct PackId {
    uint64_t texture = 0;  // the bytes, format, size and levels
    uint64_t palette = 0;  // the palette's colours and format (the palette formats only)
    bool operator==(const PackId&) const = default;
};
// `palette`: the palette's entries, 2 bytes each (null for the other formats).
PackId pack_id(unsigned format, uint32_t width, uint32_t height, uint32_t levels, const uint8_t* data, size_t bytes,
               const uint8_t* palette, size_t palette_bytes, unsigned palette_format);
std::string pack_name(const PackId& id, unsigned format, uint32_t width, uint32_t height);
// A file name made by pack_name (any case): its identity. False for any other name.
bool parse_pack_name(std::string_view file_name, PackId& id);
// GX's name for a texture format (I4 ... CMPR); "F<n>" for one that isn't.
std::string texture_format_name(unsigned format);
// The folders, empty for off (any thread; the game's thread takes them at its next frame's end, after
// the load folder has been read: every texture is then decoded again). The same ones again read the
// load folder again, so new, changed or deleted matches are applied while the game runs (the menu's
// Reload). Native names take precedence over exact Dolphin names and then palette wildcards.
// A replacement that cannot be decoded leaves the next match available.
void set_texture_packs(const std::filesystem::path& load, const std::filesystem::path& dump);
// The largest texture the GPU takes, each way (the renderer's, from its limits; 0: no limit). A
// replacement larger than the limit is halved until it fits. A new device limit invalidates the
// replacements prepared using the previous limit.
void set_largest_texture(uint32_t pixels);
// Until the packs' thread has nothing left to do (tests).
void wait_texture_packs();
// Since start-up, for the log.
struct PackStats {
    bool read = false;      // the load folder was looked at
    uint64_t files = 0;     // replacements in the load folder now
    uint64_t others = 0;    // ... and files there that aren't named as a texture's
    uint64_t unread = 0;    // replacements asked for that are no picture we can read
    uint64_t not_dumped = 0;  // textures (or the folder for them) that couldn't be written
    uint64_t hashed = 0;    // textures hashed for their identity, and the time that took
    uint64_t hash_ns = 0;
    uint64_t replaced = 0;  // textures drawn as a replacement
    uint64_t dumped = 0;    // files written to the dump folder
    uint64_t kept = 0;      // ... found there already
    uint64_t skipped = 0;   // not dumped: their place in memory changes too often
    uint64_t dropped = 0;   // not dumped: the writer was 64 MB behind
};
PackStats texture_pack_stats();

}  // namespace mkdd::gx
