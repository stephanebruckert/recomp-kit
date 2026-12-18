// QuickTime.qts: the start-up handshake answers as QuickTime 6.5, every other
// call fails. Calls go in as QTML's client glue makes them: the selector in
// EAX, C arguments on the stack.
#include "../imports.h"
#include "../loader.h"
#include "../memory.h"
#include "../win32.h"
#include <cstdio>
#include <initializer_list>

static int checks, failures;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(x)) {                                                                                \
            ++failures;                                                                            \
            std::fprintf(stderr, "%d: %s\n", __LINE__, #x);                                        \
        }                                                                                          \
    } while (0)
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
    const uint32_t s = heap_alloc(0x100, true);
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
    CHECK(dispatch(c, 0x00110001, {0x71747672, s + 0x80}) == uint32_t(-5551)); // 'qtvr'
    CHECK(rd32(s + 0x80) == 0xa5a5a5a5);
    CHECK(dispatch(c, 0x001e0025, {s + 0x80, s + 0x84}) == uint32_t(-4)); // anything else
    mem_shutdown();
    std::printf("quicktime: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
