// QuickTime for Windows (QTML), as far as a program asks whether it is there.
//
// QuickTime 6's QuickTime.qts exports three entry points and nothing else a
// client links: every Toolbox call goes through theQuickTimeDispatcher with
// its selector in EAX (high word the manager, low word the call), and
// component calls through _CallComponent and
// _CallComponentFunctionWithStorage. The client glue (QTMLClient.lib, linked
// into Director's QT6Asset.x32 and every other QuickTime client) is a stub
// per call: MOV EAX,selector / JMP [theQuickTimeDispatcher], C calling
// convention, the caller's arguments left in place.
//
// The kit plays no QuickTime media yet. What is here answers the start-up
// handshake as QuickTime 6.5 - InitializeQTML, EnterMovies, Gestalt('qtim') -
// so a program that refuses to start without it gets past the check, and
// every other call fails as QuickTime fails when it cannot do something:
// an error result, every output left alone. Each selector is logged once.
#include "imports.h"
#include <cstdio>

namespace {
// The selectors whose meaning was taken from QT6Asset.x32's use of them.
constexpr uint32_t INITIALIZE_QTML = 0x001d0008;   // (long flags) -> OSErr
constexpr uint32_t GESTALT = 0x00110001;           // (OSType selector, long *response) -> OSErr
constexpr uint32_t ENTER_MOVIES = 0x00020001;      // () -> OSErr
constexpr uint32_t GESTALT_QUICKTIME = 0x7174696d; // 'qtim'
// Gestalt's answer for QuickTime 6.5: major, minor/bug in BCD, release stage.
constexpr uint32_t QUICKTIME_6_5 = 0x06508000;
constexpr uint32_t GESTALT_UNDEF_SELECTOR = uint32_t(-5551);
constexpr uint32_t UNIMPL = uint32_t(-4); // unimpErr: no such call here

void dispatcher(X86 *c) {
    const uint32_t selector = c->r[R_EAX];
    switch (selector) {
    case INITIALIZE_QTML:
    case ENTER_MOVIES:
        set_eax(c, 0); // noErr
        return;
    case GESTALT: {
        const uint32_t response = arg(c, 1);
        if (arg(c, 0) != GESTALT_QUICKTIME) {
            set_eax(c, GESTALT_UNDEF_SELECTOR);
            return;
        }
        if (response && gm_valid(response, 4))
            wr32(response, QUICKTIME_6_5);
        set_eax(c, 0);
        return;
    }
    default:
        break;
    }
    char key[48];
    snprintf(key, sizeof key, "quicktime:%08x", selector);
    log_once(key, "QuickTime: selector %08x is not modelled, answering unimpErr", selector);
    set_eax(c, UNIMPL);
}
// No component is registered, so there is never a component instance to call.
void call_component(X86 *c) {
    log_once("quicktime:component", "QuickTime: a component call, with no components here");
    set_eax(c, uint32_t(-2009)); // badComponentInstance
}
} // namespace

void quicktime_register() {
    static const ImportShim shims[] = {
        {"QuickTime.qts", "theQuickTimeDispatcher", ARGC_CDECL, dispatcher},
        {"QuickTime.qts", "_CallComponent", ARGC_CDECL, call_component},
        {"QuickTime.qts", "_CallComponentFunctionWithStorage", ARGC_CDECL, call_component},
    };
    imports_register(shims, sizeof shims / sizeof shims[0]);
}
