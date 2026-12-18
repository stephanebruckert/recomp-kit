// QuickTime for Windows (QTML): films that open and are already over.
//
// QuickTime 6's QuickTime.qts exports three entry points a client links:
// every Toolbox call goes through theQuickTimeDispatcher with its selector
// in EAX (high word the manager, low word the call), and component calls
// through _CallComponent and _CallComponentFunctionWithStorage. The client
// glue (QTMLClient.lib, linked into Director's QT6Asset.x32 and every other
// QuickTime client) is a stub per call: MOV EAX,selector / JMP
// [theQuickTimeDispatcher], C calling convention, the caller's arguments
// left in place. The Movie Toolbox's low words are the Mac selectors
// (EnterMovies 1, DisposeMovie 0x23, NewMovieFromFile 0xF0, ...); the other
// managers' were read from QT6Asset's use of them.
//
// The kit decodes no QuickTime media. What is here is enough for a program
// to find QuickTime 6.5, open a film and see it finished: the start-up
// handshake, the Memory Manager's handles, graphics worlds over a DIB
// section, and films whose time scale, duration and size come from the
// file's own movie header but which have no tracks and stand at their end.
// Calls not modelled log once and answer 0, the "nothing" of every Toolbox
// call here (noErr, a null handle, no time).
#include "imports.h"
#include "memory.h"
#include "gdi_image.h"
#include "win32.h"
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {
// Selectors: the manager in the high word.
enum : uint32_t {
    // Movie Toolbox (0x0002).
    ENTER_MOVIES = 0x00020001,
    MOVIES_TASK = 0x00020005,
    START_MOVIE = 0x0002000b,
    STOP_MOVIE = 0x0002000c,
    GET_MOVIE_GWORLD = 0x00020015,
    SET_MOVIE_GWORLD = 0x00020016,
    DISPOSE_MOVIE = 0x00020023,
    GET_MOVIE_TIME_SCALE = 0x00020029,
    GET_MOVIE_DURATION = 0x0002002b,
    GET_MOVIE_MATRIX = 0x00020031,
    GET_MOVIE_SELECTION = 0x00020037,
    GET_MOVIE_TIME = 0x00020039,
    GET_MOVIE_TRACK_COUNT = 0x0002003f,
    CLOSE_MOVIE_FILE = 0x000200d5,
    IS_MOVIE_DONE = 0x000200dd,
    NEW_MOVIE_FROM_FILE = 0x000200f0,
    GET_MOVIE_BOX = 0x000200f9,
    SET_MOVIE_BOX = 0x000200fa,
    NEW_MOVIE = 0x00020187,
    NEW_MOVIE_CONTROLLER = 0x0002018a, // (Movie, const Rect *, long flags)
    GET_MOVIE_TIME_BASE = 0x00020012,
    CONVERT_TIME_SCALE = 0x000200b7, // (TimeRecord *, TimeScale)
    NEW_CALLBACK = 0x000200eb,       // (TimeBase, short type)
    CALL_ME_WHEN = 0x000200b8,       // (QTCallBack, proc, refCon, flags, time, scale)
    CANCEL_CALLBACK = 0x000200b9,    // (QTCallBack)
    DISPOSE_CALLBACK = 0x000200ec,   // (QTCallBack)
    OPEN_MOVIE_FILE = 0x00020192,
    NEW_ALIAS_MINIMAL = 0x00020201, // (const FSSpec *, AliasHandle *)
    NEW_MOVIE_FROM_DATA_REF = 0x00020220,
    // Component Manager (0x0001).
    CALL_COMPONENT = 0x00010000, // (ComponentInstance, ComponentParameters *)
    // File Manager (0x000f).
    FS_MAKE_FSSPEC = 0x000f00e2,
    // Fixed-point math (0x0010).
    FIX_TO_X = 0x00100010, // (double *out, Fixed *in)
    X_TO_FIX = 0x00100011, // (Fixed *out, double *in)
    // Gestalt (0x0011).
    GESTALT = 0x00110001,
    // Memory Manager (0x0015).
    NEW_HANDLE = 0x00150008,
    H_LOCK = 0x00150019,
    H_UNLOCK = 0x0015001a,
    DISPOSE_HANDLE = 0x00150032,
    GET_HANDLE_SIZE = 0x00150034,
    BLOCK_MOVE = 0x0015003e, // (src, dst, size)
    // QTML graphics worlds (0x0017) and GWorlds (0x001c).
    NEW_GWORLD_FROM_HBITMAP = 0x00170001,
    LOCK_PIXELS = 0x001c0002,
    DISPOSE_GWORLD = 0x001c0005,
    GET_GWORLD = 0x001c0006,
    SET_GWORLD = 0x001c0007,
    GET_GWORLD_PIXMAP = 0x001c0018,
    // QTML proper (0x001d).
    CREATE_PORT_ASSOCIATION = 0x001d0001,
    INITIALIZE_QTML = 0x001d0008,
    QTML_CREATE_MUTEX = 0x001d0033,
    // QuickDraw (0x001e).
    SET_RECT = 0x001e0025,    // (Rect *, short left, top, right, bottom)
    OFFSET_RECT = 0x001e0026, // (Rect *, short dh, short dv)
};
// Movie controller component calls (ComponentParameters.what).
constexpr uint32_t MC_GET_CURRENT_TIME = 0x16, MC_GET_CONTROLLER_INFO = 0x25;
constexpr uint32_t GESTALT_QUICKTIME = 0x7174696d; // 'qtim'
// Gestalt's answer for QuickTime 6.5: major, minor/bug in BCD, release stage.
constexpr uint32_t QUICKTIME_6_5 = 0x06508000;
constexpr uint32_t GESTALT_UNDEF_SELECTOR = uint32_t(-5551);
constexpr uint32_t FNF_ERR = uint32_t(-43);
constexpr uint32_t MEM_FULL_ERR = uint32_t(-108);
constexpr uint32_t COULD_NOT_RESOLVE_DATA_REF = uint32_t(-2000);
constexpr uint32_t INVALID_MOVIE = uint32_t(-2010);
// An FSSpec here: vRefNum (2), parID (4), then the name as a Str255, which
// on Windows QTML carries a whole path. parID holds this file's token.
constexpr uint32_t FSSPEC_TOKEN = 0x51540000; // 'QT' in the high half
// A CGrafPort's portPixMap and portRect, and a PixMap's fields.
constexpr uint32_t PORT_BYTES = 0x6c, PORT_PIXMAP = 2, PORT_RECT = 16;
constexpr uint32_t PIXMAP_BYTES = 50;

struct Film {
    std::string path;
    uint32_t time_scale = 600, duration = 0;
    int16_t width = 0, height = 0;
    int16_t box[4] = {0, 0, 0, 0}; // top, left, bottom, right
    uint32_t world = 0, device = 0;
};
struct State {
    std::vector<std::string> specs;        // FSMakeFSSpec paths, by token
    std::map<uint16_t, std::string> files; // OpenMovieFile ref numbers
    uint16_t next_ref = 1;
    std::map<uint32_t, Film> films;           // by guest Movie
    std::map<uint32_t, uint32_t> handles;     // guest Handle -> size
    std::map<uint32_t, uint32_t> controllers; // guest controller -> its Movie
    struct CallBack {
        uint32_t movie = 0, type = 0, proc = 0, ref_con = 0;
        bool armed = false;
    };
    std::map<uint32_t, CallBack> callbacks; // guest QTCallBack -> its state
    uint32_t port = 0, device = 0;          // GetGWorld/SetGWorld
};
State &state() {
    static State s;
    return s;
}

uint32_t be32(const std::vector<uint8_t> &b, size_t at) {
    return uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3];
}
// The movie header's time scale and duration and the first visual track's
// size, from the atoms of an uncompressed 'moov'. Anything else keeps the
// defaults: a film of no length, no picture.
void read_movie_header(const std::string &host, Film &film) {
    FILE *f = fopen(host.c_str(), "rb");
    if (!f)
        return;
    std::vector<uint8_t> moov;
    uint8_t head[16];
    long at = 0;
    while (fseek(f, at, SEEK_SET) == 0 && fread(head, 1, 8, f) == 8) {
        uint64_t size =
            uint32_t(head[0]) << 24 | uint32_t(head[1]) << 16 | uint32_t(head[2]) << 8 | head[3];
        uint32_t header = 8;
        if (size == 1) {
            if (fread(head + 8, 1, 8, f) != 8)
                break;
            size = 0;
            for (int i = 8; i < 16; ++i)
                size = size << 8 | head[i];
            header = 16;
        }
        if (size < header)
            break;
        if (!memcmp(head + 4, "moov", 4) && size < (64u << 20)) {
            moov.resize(size_t(size - header));
            if (fread(moov.data(), 1, moov.size(), f) != moov.size())
                moov.clear();
            break;
        }
        at += long(size);
    }
    fclose(f);
    // Walk moov's children: mvhd, and each trak's tkhd and hdlr.
    auto walk = [&](size_t from, size_t to, auto &&visit) {
        for (size_t p = from; p + 8 <= to;) {
            uint32_t size = be32(moov, p);
            if (size < 8 || p + size > to)
                break;
            visit(p, size, std::string(reinterpret_cast<const char *>(&moov[p + 4]), 4));
            p += size;
        }
    };
    walk(0, moov.size(), [&](size_t p, uint32_t size, const std::string &type) {
        if (type == "mvhd" && size >= 32) {
            const bool v1 = moov[p + 8] == 1;
            film.time_scale = be32(moov, p + (v1 ? 28 : 20));
            film.duration = v1 ? be32(moov, p + 36) : be32(moov, p + 24);
            if (!film.time_scale)
                film.time_scale = 600;
        } else if (type == "trak") {
            int32_t w = 0, h = 0;
            bool visual = false;
            walk(p + 8, p + size, [&](size_t q, uint32_t qsize, const std::string &inner) {
                if (inner == "tkhd" && qsize >= 92 && moov[q + 8] == 0) {
                    w = int32_t(be32(moov, q + 8 + 76)) >> 16;
                    h = int32_t(be32(moov, q + 8 + 80)) >> 16;
                }
                if (inner == "mdia")
                    walk(q + 8, q + qsize, [&](size_t r, uint32_t rsize, const std::string &leaf) {
                        if (leaf == "hdlr" && rsize >= 20 && !memcmp(&moov[r + 16], "vide", 4))
                            visual = true;
                    });
            });
            if (visual && !film.width) {
                film.width = int16_t(w);
                film.height = int16_t(h);
            }
        }
    });
    film.box[2] = film.height;
    film.box[3] = film.width;
}

uint32_t new_handle(uint32_t size) {
    const uint32_t master = heap_alloc(4, true), data = heap_alloc(size ? size : 1, true);
    if (!master || !data) {
        if (master)
            heap_free(master);
        if (data)
            heap_free(data);
        return 0;
    }
    wr32(master, data);
    state().handles[master] = size;
    return master;
}
void dispose_handle(uint32_t handle) {
    auto it = state().handles.find(handle);
    if (it == state().handles.end())
        return;
    heap_free(rd32(handle));
    heap_free(handle);
    state().handles.erase(it);
}
void put_rect(uint32_t at, const int16_t r[4]) {
    if (at && gm_valid(at, 8))
        for (int i = 0; i < 4; ++i)
            wr16(at + 2 * i, uint16_t(r[i]));
}

// A graphics world over a DIB section: a CGrafPort whose PixMap (a handle,
// as GetGWorldPixMap returns it) points at the bitmap's own rows.
uint32_t new_world(uint32_t bitmap) {
    const uint32_t port = heap_alloc(PORT_BYTES, true), pixmap = new_handle(PIXMAP_BYTES);
    if (!port || !pixmap)
        return 0;
    uint32_t bits = 0, stride = 0;
    int32_t w = 0, h = 0;
    uint16_t bpp = 0;
    if (bitmap && gdi_bitmap_layout(bitmap, &bits, &w, &h, &bpp, &stride)) {
        const int16_t bounds[4] = {0, 0, int16_t(h < 0 ? -h : h), int16_t(w)};
        const uint32_t pm = rd32(pixmap);
        wr32(pm, bits);
        wr16(pm + 4, uint16_t(0x8000 | (stride & 0x3fff)));
        put_rect(pm + 6, bounds);
        wr32(pm + 22, 72u << 16); // hRes
        wr32(pm + 26, 72u << 16); // vRes
        wr16(pm + 30, bpp > 8 ? 16 : 0);
        wr16(pm + 32, bpp);
        wr16(pm + 34, bpp > 8 ? 3 : 1);
        wr16(pm + 36, bpp == 32 || bpp == 24 ? 8 : bpp == 16 ? 5 : bpp);
        put_rect(port + PORT_RECT, bounds);
    }
    wr16(port + 6, 0xc000); // portVersion: a color port
    wr32(port + PORT_PIXMAP, pixmap);
    return port;
}

uint32_t film_of(X86 *c, int i) {
    const uint32_t movie = arg(c, i);
    return state().films.count(movie) ? movie : 0;
}
uint32_t new_film(const std::string &path) {
    const uint32_t movie = heap_alloc(16, true);
    if (!movie)
        return 0;
    Film film;
    film.path = path;
    if (!path.empty()) {
        const std::string host = win32_host_path_op(path, WIN32_FILE_READ);
        if (!host.empty())
            read_movie_header(host, film);
    }
    film.world = state().port;
    film.device = state().device;
    state().films[movie] = film;
    return movie;
}

// A film stands at its end, so a callback set for any time in it is due. It
// runs the next time the client calls QuickTime after setting it, as
// QuickTime runs callbacks from its own task time and never from inside
// CallMeWhen. Callbacks for rate changes and time jumps never come due.
constexpr uint32_t CALLBACK_AT_TIME = 1;
void run_due_callbacks(X86 *c) {
    for (auto &[cb, call] : state().callbacks) {
        if (!call.armed || (call.type & 0xff) != CALLBACK_AT_TIME || !call.proc)
            continue;
        call.armed = false;
        const uint32_t proc = call.proc, ref_con = call.ref_con, handle = cb;
        guest_call(c, proc, handle, ref_con);
        return; // the callback may have changed the table; the rest wait
    }
}

QuickTimeSoundHandler g_sound_handler = nullptr;

void dispatcher(X86 *c) {
    const uint32_t selector = c->r[R_EAX];
    if (selector != CALL_ME_WHEN) {
        const uint32_t saved = c->r[R_EAX];
        run_due_callbacks(c);
        c->r[R_EAX] = saved;
    }
    LOGV("QuickTime %08x(%08x, %08x, %08x, %08x, %08x, %08x)", selector, arg(c, 0), arg(c, 1),
         arg(c, 2), arg(c, 3), arg(c, 4), arg(c, 5));
    if ((selector >> 16) == 0x25 && g_sound_handler && g_sound_handler(c, selector))
        return;
    State &s = state();
    uint32_t result = 0;
    switch (selector) {
    case INITIALIZE_QTML:
    case ENTER_MOVIES:
        break;
    case GESTALT:
        if (arg(c, 0) != GESTALT_QUICKTIME) {
            result = GESTALT_UNDEF_SELECTOR;
            break;
        }
        if (arg(c, 1) && gm_valid(arg(c, 1), 4))
            wr32(arg(c, 1), QUICKTIME_6_5);
        break;
    case SET_RECT: {
        const int16_t r[4] = {int16_t(arg(c, 2)), int16_t(arg(c, 1)), int16_t(arg(c, 4)),
                              int16_t(arg(c, 3))};
        put_rect(arg(c, 0), r);
        break;
    }
    case OFFSET_RECT: {
        const uint32_t r = arg(c, 0);
        if (r && gm_valid(r, 8)) {
            const int16_t dh = int16_t(arg(c, 1)), dv = int16_t(arg(c, 2));
            wr16(r, uint16_t(int16_t(rd16(r)) + dv));
            wr16(r + 2, uint16_t(int16_t(rd16(r + 2)) + dh));
            wr16(r + 4, uint16_t(int16_t(rd16(r + 4)) + dv));
            wr16(r + 6, uint16_t(int16_t(rd16(r + 6)) + dh));
        }
        break;
    }
    case FIX_TO_X:
        if (gm_valid(arg(c, 0), 8) && gm_valid(arg(c, 1), 4)) {
            const double v = int32_t(rd32(arg(c, 1))) / 65536.0;
            memcpy(g_mem + arg(c, 0), &v, 8);
        }
        break;
    case X_TO_FIX:
        if (gm_valid(arg(c, 0), 4) && gm_valid(arg(c, 1), 8)) {
            double v;
            memcpy(&v, g_mem + arg(c, 1), 8);
            wr32(arg(c, 0), uint32_t(int32_t(v * 65536.0)));
        }
        break;
    case NEW_HANDLE:
        result = new_handle(arg(c, 0));
        break;
    case H_LOCK:
    case H_UNLOCK:
        break;
    case DISPOSE_HANDLE:
        dispose_handle(arg(c, 0));
        break;
    case GET_HANDLE_SIZE: {
        auto it = s.handles.find(arg(c, 0));
        result = it == s.handles.end() ? 0 : it->second;
        break;
    }
    case BLOCK_MOVE:
        if (arg(c, 2) && gm_valid(arg(c, 0), arg(c, 2)) && gm_valid(arg(c, 1), arg(c, 2)))
            memmove(g_mem + arg(c, 1), g_mem + arg(c, 0), arg(c, 2));
        break;
    case NEW_GWORLD_FROM_HBITMAP: {
        const uint32_t out = arg(c, 0), world = new_world(arg(c, 4));
        if (!out || !gm_valid(out, 4) || !world) {
            result = MEM_FULL_ERR;
            break;
        }
        wr32(out, world);
        break;
    }
    case CREATE_PORT_ASSOCIATION:
        result = new_world(0);
        break;
    case GET_GWORLD:
        if (gm_valid(arg(c, 0), 4))
            wr32(arg(c, 0), s.port);
        if (arg(c, 1) && gm_valid(arg(c, 1), 4))
            wr32(arg(c, 1), s.device);
        break;
    case SET_GWORLD:
        s.port = arg(c, 0);
        s.device = arg(c, 1);
        break;
    case GET_GWORLD_PIXMAP:
        result = arg(c, 0) && gm_valid(arg(c, 0), PORT_BYTES) ? rd32(arg(c, 0) + PORT_PIXMAP) : 0;
        break;
    case LOCK_PIXELS:
        result = 1;
        break;
    case DISPOSE_GWORLD:
        break; // ports stay mapped: a film may still name one
    case QTML_CREATE_MUTEX:
        result = heap_alloc(4, true);
        break;
    case FS_MAKE_FSSPEC: {
        // (vRefNum, dirID, Str255 path, FSSpec *): the path is the whole name.
        const uint32_t name = arg(c, 2), spec = arg(c, 3);
        if (!name || !spec || !gm_valid(spec, 6 + 256)) {
            result = uint32_t(-50); // paramErr
            break;
        }
        const uint32_t length = rd8(name);
        std::string path(reinterpret_cast<const char *>(g_mem + name + 1), length);
        LOGV("QuickTime: FSMakeFSSpec(%s)", path.c_str());
        s.specs.push_back(path);
        wr16(spec, 0);
        wr32(spec + 2, FSSPEC_TOKEN | uint32_t(s.specs.size()));
        memmove(g_mem + spec + 6, g_mem + name, length + 1);
        result = win32_host_path_op(path, WIN32_FILE_READ).empty() ? FNF_ERR : 0;
        break;
    }
    case OPEN_MOVIE_FILE: {
        // (const FSSpec *, short *refNum, char permission)
        const uint32_t spec = arg(c, 0), ref = arg(c, 1);
        const uint32_t token = spec && gm_valid(spec, 6) ? rd32(spec + 2) : 0;
        const uint32_t index = token & 0xffff;
        if ((token & 0xffff0000u) != FSSPEC_TOKEN || !index || index > s.specs.size() ||
            win32_host_path_op(s.specs[index - 1], WIN32_FILE_READ).empty()) {
            result = FNF_ERR;
            break;
        }
        const uint16_t refnum = s.next_ref++;
        s.files[refnum] = s.specs[index - 1];
        if (ref && gm_valid(ref, 2))
            wr16(ref, refnum);
        break;
    }
    case NEW_ALIAS_MINIMAL: {
        // An alias is the FSSpec itself, kept in a handle.
        const uint32_t spec = arg(c, 0), out = arg(c, 1);
        const uint32_t alias = spec && gm_valid(spec, 6 + 256) ? new_handle(6 + 256) : 0;
        if (!alias || !out || !gm_valid(out, 4)) {
            result = MEM_FULL_ERR;
            break;
        }
        memmove(g_mem + rd32(alias), g_mem + spec, 6 + 256);
        wr32(out, alias);
        break;
    }
    case CLOSE_MOVIE_FILE:
        s.files.erase(uint16_t(arg(c, 0)));
        break;
    case NEW_MOVIE_FROM_FILE: {
        // (Movie *, short refNum, short *resId, StringPtr, short flags, Boolean *)
        const uint32_t out = arg(c, 0);
        auto file = s.files.find(uint16_t(arg(c, 1)));
        if (!out || !gm_valid(out, 4) || file == s.files.end()) {
            result = INVALID_MOVIE;
            break;
        }
        const uint32_t movie = new_film(file->second);
        wr32(out, movie);
        if (arg(c, 5) && gm_valid(arg(c, 5), 1))
            wr8(arg(c, 5), 0);
        result = movie ? 0 : MEM_FULL_ERR;
        break;
    }
    case NEW_MOVIE:
        result = new_film("");
        break;
    case NEW_MOVIE_FROM_DATA_REF:
        if (arg(c, 0) && gm_valid(arg(c, 0), 4))
            wr32(arg(c, 0), 0);
        result = COULD_NOT_RESOLVE_DATA_REF;
        break;
    case DISPOSE_MOVIE:
        if (film_of(c, 0)) {
            s.films.erase(arg(c, 0));
            heap_free(arg(c, 0));
        }
        break;
    case GET_MOVIE_TIME_SCALE:
        result = film_of(c, 0) ? s.films[arg(c, 0)].time_scale : 0;
        break;
    case GET_MOVIE_DURATION:
        result = film_of(c, 0) ? s.films[arg(c, 0)].duration : 0;
        break;
    case GET_MOVIE_TIME: {
        // A film stands at its end: (Movie, TimeRecord *) -> TimeValue.
        if (!film_of(c, 0))
            break;
        const Film &film = s.films[arg(c, 0)];
        const uint32_t record = arg(c, 1);
        if (record && gm_valid(record, 16)) {
            wr32(record, film.duration);
            wr32(record + 4, 0);
            wr32(record + 8, film.time_scale);
            wr32(record + 12, 0);
        }
        result = film.duration;
        break;
    }
    case GET_MOVIE_SELECTION:
        if (arg(c, 1) && gm_valid(arg(c, 1), 4))
            wr32(arg(c, 1), 0);
        if (arg(c, 2) && gm_valid(arg(c, 2), 4))
            wr32(arg(c, 2), 0);
        break;
    case GET_MOVIE_MATRIX:
        // The identity: 1.0 in 16.16 on the diagonal, 1.0 in 2.30 at w.
        if (arg(c, 1) && gm_valid(arg(c, 1), 36)) {
            memset(g_mem + arg(c, 1), 0, 36);
            wr32(arg(c, 1), 0x10000);
            wr32(arg(c, 1) + 16, 0x10000);
            wr32(arg(c, 1) + 32, 0x40000000);
        }
        break;
    case GET_MOVIE_TRACK_COUNT:
        break; // no tracks: nothing to show or hear
    case IS_MOVIE_DONE:
        result = 1;
        break;
    case GET_MOVIE_BOX:
        if (film_of(c, 0))
            put_rect(arg(c, 1), s.films[arg(c, 0)].box);
        break;
    case SET_MOVIE_BOX:
        if (film_of(c, 0) && arg(c, 1) && gm_valid(arg(c, 1), 8))
            for (int i = 0; i < 4; ++i)
                s.films[arg(c, 0)].box[i] = int16_t(rd16(arg(c, 1) + 2 * i));
        break;
    case GET_MOVIE_GWORLD:
        if (film_of(c, 0)) {
            if (arg(c, 1) && gm_valid(arg(c, 1), 4))
                wr32(arg(c, 1), s.films[arg(c, 0)].world);
            if (arg(c, 2) && gm_valid(arg(c, 2), 4))
                wr32(arg(c, 2), s.films[arg(c, 0)].device);
        }
        break;
    case SET_MOVIE_GWORLD:
        if (film_of(c, 0)) {
            s.films[arg(c, 0)].world = arg(c, 1);
            s.films[arg(c, 0)].device = arg(c, 2);
        }
        break;
    case NEW_MOVIE_CONTROLLER: {
        if (!film_of(c, 0))
            break;
        const uint32_t controller = heap_alloc(16, true);
        if (controller)
            s.controllers[controller] = arg(c, 0);
        result = controller;
        break;
    }
    case CONVERT_TIME_SCALE: {
        // A TimeRecord: a 64-bit value (low word first), its scale, its base.
        const uint32_t record = arg(c, 0), scale = arg(c, 1);
        if (!record || !gm_valid(record, 16) || !scale || !rd32(record + 8))
            break;
        const int64_t value = int64_t(uint64_t(rd32(record)) | uint64_t(rd32(record + 4)) << 32);
        const int64_t converted = value * int64_t(scale) / int64_t(rd32(record + 8));
        wr32(record, uint32_t(uint64_t(converted)));
        wr32(record + 4, uint32_t(uint64_t(converted) >> 32));
        wr32(record + 8, scale);
        break;
    }
    case GET_MOVIE_TIME_BASE:
        result = film_of(c, 0); // the film stands for its own time base
        break;
    case NEW_CALLBACK: {
        if (!film_of(c, 0))
            break;
        const uint32_t cb = heap_alloc(16, true);
        if (cb) {
            State::CallBack call;
            call.movie = arg(c, 0);
            call.type = arg(c, 1) & 0xffff;
            s.callbacks[cb] = call;
        }
        result = cb;
        break;
    }
    case CALL_ME_WHEN: {
        auto it = s.callbacks.find(arg(c, 0));
        if (it == s.callbacks.end()) {
            result = uint32_t(-50); // paramErr
            break;
        }
        it->second.proc = arg(c, 1);
        it->second.ref_con = arg(c, 2);
        it->second.armed = true;
        break;
    }
    case CANCEL_CALLBACK:
        if (s.callbacks.count(arg(c, 0)))
            s.callbacks[arg(c, 0)].armed = false;
        break;
    case DISPOSE_CALLBACK:
        if (s.callbacks.erase(arg(c, 0)))
            heap_free(arg(c, 0));
        break;
    case CALL_COMPONENT: {
        // A movie controller: (instance, {flags, paramSize, what, params}).
        const uint32_t params = arg(c, 1);
        const uint32_t what = params && gm_valid(params, 4) ? rd16(params + 2) : 0;
        LOGV("QuickTime component %08x what %04x (%08x, %08x)", arg(c, 0), what,
             params && gm_valid(params, 8) ? rd32(params + 4) : 0,
             params && gm_valid(params, 12) ? rd32(params + 8) : 0);
        if (!s.controllers.count(arg(c, 0))) {
            result = uint32_t(-2009); // badComponentInstance
            break;
        }
        const Film &film = s.films[s.controllers[arg(c, 0)]];
        const uint32_t first = gm_valid(params, 8) ? rd32(params + 4) : 0;
        if (what == MC_GET_CURRENT_TIME) {
            // (mc, TimeScale *): the film is over, so its time is its end.
            if (first && gm_valid(first, 4))
                wr32(first, film.time_scale);
            result = film.duration;
            break;
        }
        if (what == MC_GET_CONTROLLER_INFO) {
            // (mc, long *flags): not playing, nothing to report.
            if (first && gm_valid(first, 4))
                wr32(first, 0);
            break;
        }
        char key[48];
        snprintf(key, sizeof key, "quicktime:mc:%04x", what);
        log_once(key, "QuickTime: movie controller call %04x answers 0", what);
        break;
    }
    case MOVIES_TASK:
    case START_MOVIE:
    case STOP_MOVIE:
        break; // nothing plays
    default: {
        char key[48];
        snprintf(key, sizeof key, "quicktime:%08x", selector);
        log_once(key, "QuickTime: selector %08x is not modelled, answering 0", selector);
        break;
    }
    }
    set_eax(c, result);
}
// No component is registered, so there is never a component instance to call.
void call_component(X86 *c) {
    log_once("quicktime:component", "QuickTime: a component call, with no components here");
    set_eax(c, uint32_t(-2009)); // badComponentInstance
}
} // namespace

void quicktime_set_sound_handler(QuickTimeSoundHandler handler) {
    g_sound_handler = handler;
}

void quicktime_register() {
    static const ImportShim shims[] = {
        {"QuickTime.qts", "theQuickTimeDispatcher", ARGC_CDECL, dispatcher},
        {"QuickTime.qts", "_CallComponent", ARGC_CDECL, call_component},
        {"QuickTime.qts", "_CallComponentFunctionWithStorage", ARGC_CDECL, call_component},
    };
    imports_register(shims, sizeof shims / sizeof shims[0]);
}
