// QuickTime.qts: the start-up handshake answers as QuickTime 6.5, every other
// call fails. Calls go in as QTML's client glue makes them: the selector in
// EAX, C arguments on the stack.
#include "../imports.h"
#include "../loader.h"
#include "../memory.h"
#include "../win32.h"
#include "../../platform/os.h"
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <vector>

static int checks, failures;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(x)) {                                                                                \
            ++failures;                                                                            \
            std::fprintf(stderr, "%d: %s\n", __LINE__, #x);                                        \
        }                                                                                          \
    } while (0)
static std::string g_root;
static int resolver(const char *relative, int op, char *out, size_t cap) {
    std::string path = g_root + "/" + relative;
    OsStat st{};
    if (op == WIN32_FILE_READ && os_stat(path.c_str(), &st) != 0)
        return 0;
    if (path.size() + 1 > cap)
        return 0;
    memcpy(out, path.c_str(), path.size() + 1);
    return 1;
}
// A QuickTime file's atoms: big-endian size, type, body.
static void atom(std::vector<uint8_t> &out, const char *type, const std::vector<uint8_t> &body) {
    const uint32_t size = uint32_t(body.size() + 8);
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(uint8_t(size >> shift));
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), body.begin(), body.end());
}
static void be32(std::vector<uint8_t> &out, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i)
        out[at + i] = uint8_t(v >> (24 - 8 * i));
}
// A film of 1200 units at 600 a second, one 320x240 video track.
static std::vector<uint8_t> film_bytes() {
    std::vector<uint8_t> mvhd(100, 0), tkhd(84, 0), hdlr(24, 0), mdia, trak, moov, file;
    be32(mvhd, 12, 600);
    be32(mvhd, 16, 1200);
    be32(tkhd, 76, 320u << 16);
    be32(tkhd, 80, 240u << 16);
    memcpy(&hdlr[8], "vide", 4);
    atom(mdia, "hdlr", hdlr);
    atom(trak, "tkhd", tkhd);
    atom(trak, "mdia", mdia);
    atom(moov, "mvhd", mvhd);
    atom(moov, "trak", trak);
    atom(file, "ftyp", std::vector<uint8_t>{'q', 't', ' ', ' ', 0, 0, 0, 0});
    atom(file, "moov", moov);
    return file;
}
// The callback a client sets with CallMeWhen: counts its calls.
static int g_called;
static uint32_t g_called_ref;
static void time_callback(X86 *c) {
    ++g_called;
    g_called_ref = rd32(c->r[R_ESP] + 8);
    c->eip = rd32(c->r[R_ESP]);
    c->r[R_ESP] += 4;
    recomp_return(c);
}
// MOV EAX,selector / JMP [theQuickTimeDispatcher] from a cdecl call site.
static uint32_t dispatch(X86 *c, uint32_t selector, std::initializer_list<uint32_t> args) {
    const uint32_t tramp = imports_resolve("QuickTime.qts", "theQuickTimeDispatcher");
    const uint32_t before = c->r[R_ESP];
    uint32_t esp = before - uint32_t(args.size()) * 4;
    uint32_t at = esp;
    for (uint32_t a : args) {
        wr32(at, a);
        at += 4;
    }
    esp -= 4;
    wr32(esp, 0); // return address
    c->r[R_ESP] = esp;
    c->r[R_EAX] = selector;
    imports_dispatch(c, tramp);
    CHECK(c->r[R_ESP] == before - uint32_t(args.size()) * 4); // the caller pops
    c->r[R_ESP] = before;
    return c->r[R_EAX];
}

int main() {
    mem_init();
    imports_init();
    win32_init(".");
    X86 *c = loader_context();
    loader_init_context(c);
    const uint32_t s = heap_alloc(0x1000, true);
    // The library loads, and offers the three exports the glue looks up.
    gm_put_str(s, "QuickTime.qts", 32);
    const uint32_t module = guest_call(c, imports_resolve("kernel32.dll", "LoadLibraryA"), s);
    CHECK(module != 0);
    for (const char *name :
         {"theQuickTimeDispatcher", "_CallComponent", "_CallComponentFunctionWithStorage"}) {
        gm_put_str(s + 0x40, name, 64);
        CHECK(guest_call(c, imports_resolve("kernel32.dll", "GetProcAddress"), module, s + 0x40) !=
              0);
    }
    CHECK(dispatch(c, 0x001d0008, {0}) == 0); // InitializeQTML
    CHECK(dispatch(c, 0x00020001, {}) == 0);  // EnterMovies
    wr32(s + 0x80, 0xa5a5a5a5);
    CHECK(dispatch(c, 0x00110001, {0x7174696d, s + 0x80}) == 0); // Gestalt('qtim')
    CHECK(rd32(s + 0x80) == 0x06508000);
    wr32(s + 0x80, 0xa5a5a5a5);
    CHECK(dispatch(c, 0x00110001, {0x71747672, s + 0x80}) == uint32_t(-5551)); // 'qtvr''
    CHECK(rd32(s + 0x80) == 0xa5a5a5a5);
    CHECK(dispatch(c, 0x00999999, {s + 0x80}) == 0); // anything else: nothing

    // QuickDraw rectangles: a Mac Rect is top, left, bottom, right.
    dispatch(c, 0x001e0025, {s + 0x90, 0xffffffb0u, 0xffffffc4u, 0x50, 0x3c}); // SetRect
    CHECK(rd16(s + 0x90) == 0xffc4 && rd16(s + 0x92) == 0xffb0 && rd16(s + 0x94) == 0x3c &&
          rd16(s + 0x96) == 0x50);
    dispatch(c, 0x001e0026, {s + 0x90, 0x50, 0x3c}); // OffsetRect(dh, dv)
    CHECK(rd16(s + 0x90) == 0 && rd16(s + 0x92) == 0 && rd16(s + 0x94) == 0x78 &&
          rd16(s + 0x96) == 0xa0);

    // Memory Manager handles.
    const uint32_t handle = dispatch(c, 0x00150008, {12}); // NewHandle
    CHECK(handle != 0 && rd32(handle) != 0);
    CHECK(dispatch(c, 0x00150034, {handle}) == 12); // GetHandleSize
    dispatch(c, 0x00150032, {handle});              // DisposeHandle
    CHECK(dispatch(c, 0x00150034, {handle}) == 0);

    // A film opens from its path, with its own header's numbers, and is over.
    std::string root = std::string(os_temp_dir()) + "/recomp-quicktime-XXXXXX";
    CHECK(os_mkdtemp(root.data()) == 0);
    g_root = root;
    win32_set_file_ops(resolver, nullptr);
    {
        const std::vector<uint8_t> bytes = film_bytes();
        FILE *f = fopen((root + "/logo.mov").c_str(), "wb");
        CHECK(f && fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size());
        if (f)
            fclose(f);
    }
    const uint32_t name = s + 0x200, spec = s + 0x300, ref = s + 0x420, movie_out = s + 0x424;
    wr8(name, 8);
    memcpy(g_mem + name + 1, "logo.mov", 8);
    CHECK(dispatch(c, 0x000f00e2, {0, 0, name, spec}) == 0);                 // FSMakeFSSpec
    CHECK(dispatch(c, 0x00020192, {spec, ref, 1}) == 0);                     // OpenMovieFile
    CHECK(dispatch(c, 0x000200f0, {movie_out, rd16(ref), 0, 0, 0, 0}) == 0); // NewMovieFromFile
    const uint32_t movie = rd32(movie_out);
    CHECK(movie != 0);
    dispatch(c, 0x000200d5, {rd16(ref)});            // CloseMovieFile
    CHECK(dispatch(c, 0x00020029, {movie}) == 600);  // GetMovieTimeScale
    CHECK(dispatch(c, 0x0002002b, {movie}) == 1200); // GetMovieDuration
    CHECK(dispatch(c, 0x00020039, {movie, s + 0x440}) == 1200 && rd32(s + 0x448) == 600);
    CHECK(dispatch(c, 0x000200dd, {movie}) == 1); // IsMovieDone
    dispatch(c, 0x000200f9, {movie, s + 0x460});  // GetMovieBox
    CHECK(rd16(s + 0x464) == 240 && rd16(s + 0x466) == 320);
    gm_put_str(name, "", 4);
    wr8(name, 7);
    memcpy(g_mem + name + 1, "gone.mv", 7);
    CHECK(dispatch(c, 0x000f00e2, {0, 0, name, spec}) == uint32_t(-43)); // fnfErr
    CHECK(dispatch(c, 0x00020192, {spec, ref, 1}) == uint32_t(-43));

    // ConvertTimeScale: 1200 at 600 a second is 120 ticks (a 64-bit value,
    // low word first, then scale and base).
    wr32(s + 0x4a0, 1200);
    wr32(s + 0x4a4, 0);
    wr32(s + 0x4a8, 600);
    wr32(s + 0x4ac, 0);
    dispatch(c, 0x000200b7, {s + 0x4a0, 60});
    CHECK(rd32(s + 0x4a0) == 120 && rd32(s + 0x4a4) == 0 && rd32(s + 0x4a8) == 60);

    // Its controller reports the end as the current time.
    const uint32_t controller = dispatch(c, 0x0002018a, {movie, s + 0x460, 0});
    CHECK(controller != 0);
    wr8(s + 0x480, 0);
    wr8(s + 0x481, 4);
    wr16(s + 0x482, 0x16); // MCGetCurrentTime(mc, TimeScale *)
    wr32(s + 0x484, s + 0x490);
    CHECK(dispatch(c, 0x00010000, {controller, s + 0x480}) == 1200 && rd32(s + 0x490) == 600);
    CHECK(dispatch(c, 0x00010000, {0x1234, s + 0x480}) == uint32_t(-2009));

    // A callback at a time comes due at once, on the next call after it is set.
    static const uint32_t addresses[] = {0x00390000};
    static void (*const functions[])(X86 *) = {time_callback};
    static RecompHookFn hooks[1]{};
    static uint8_t hooked[1]{};
    static const RecompModule callbacks = {"quicktime-test", 0x00390000, 0x00390010, addresses, 1,
                                           functions,        hooks,      hooked,     nullptr,   0,
                                           nullptr};
    recomp_module_register(&callbacks);
    const uint32_t base = dispatch(c, 0x00020012, {movie});      // GetMovieTimeBase
    const uint32_t at_time = dispatch(c, 0x000200eb, {base, 1}); // NewCallBack(callBackAtTime)
    const uint32_t jump = dispatch(c, 0x000200eb, {base, 3});    // callBackAtTimeJump
    CHECK(at_time && jump);
    dispatch(c, 0x000200b8, {jump, 0x00390000, 0x77, 0, 0, 0}); // CallMeWhen
    dispatch(c, 0x000200b8, {at_time, 0x00390000, 0x55, 1, 600, 600});
    CHECK(g_called == 0);
    dispatch(c, 0x00020005, {movie, 0}); // MoviesTask
    CHECK(g_called == 1 && g_called_ref == 0x55);
    dispatch(c, 0x00020005, {movie, 0});
    CHECK(g_called == 1); // once, and never the time jump
    dispatch(c, 0x000200ec, {at_time});
    dispatch(c, 0x000200ec, {jump});
    dispatch(c, 0x00020023, {movie}); // DisposeMovie
    CHECK(dispatch(c, 0x0002002b, {movie}) == 0);
    win32_set_file_ops(nullptr, nullptr);
    std::error_code error;
    std::filesystem::remove_all(root, error);
    mem_shutdown();
    std::printf("quicktime: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
