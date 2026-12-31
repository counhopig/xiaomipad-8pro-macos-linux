// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// What raises PianoTouchKeyboard: PianoStatus alone, a finger in a text too, or nothing has to, where there is no focus to
// follow. Two bits.
enum PianoOskMode { PIANO_OSK_MANUAL, PIANO_OSK_AUTO, PIANO_OSK_ALWAYS, PIANO_OSK_PINNED };
enum { PIANO_OSK_MODE_BITS = 3, PIANO_OSK_HIDDEN = 4 };

typedef struct {
    double x, y, width, height;
} PianoOskRect;

// AppKit screen coordinates. A line may be zero-width, but a client with no insertion
// point can still supply a line height at the global or display origin.
static inline bool piano_osk_covers_caret(bool text, PianoOskRect caret, PianoOskRect screen, double keyboardHeight) {
    if (!text || (caret.x == 0 && caret.y == 0)) return false;
    const double x = caret.x - screen.x, y = caret.y - screen.y;
    return (x != 0 || y != 0) && caret.width >= 0 && caret.height > 0 &&
           x < screen.width && (caret.width == 0 ? x >= 0 : x + caret.width > 0) &&
           y < screen.height && y < keyboardHeight && y + caret.height > 0;
}

static inline size_t piano_osk_insertion(size_t start, size_t count, size_t limit) {
    return start <= limit && count <= limit - start ? start + count : SIZE_MAX;
}

// Global AppKit coordinates. Reserve a candidate row below the caret and
// require another half row of clearance before returning to the bottom.
static inline bool piano_osk_collision(PianoOskRect caret, PianoOskRect usable, double height,
                                       double left, double right, bool wasTop, bool *clearing) {
    const double edge = usable.x + usable.width - right;
    const bool hit = isfinite(caret.width) && isfinite(caret.height) &&
        piano_osk_covers_caret(true, caret, usable, height + (wasTop ? 66 : 44)) &&
        (caret.x < usable.x + left || (right > 0 && (caret.x >= edge || caret.x + caret.width > edge)));
    // Require two clear samples so one missing rectangle cannot bounce the panels.
    *clearing = wasTop && !hit && !*clearing;
    return hit || *clearing;
}

// The login password field sits in the lower half. On the desktop ALWAYS can also mean a manual request.
static inline bool piano_osk_at_top(bool desktop, enum PianoOskMode mode, bool pointer, bool coversCaret) {
    return !pointer && ((!desktop && mode == PIANO_OSK_ALWAYS) || coversCaret);
}

typedef enum { kOskDocked, kOskSplit, kOskFloating } OskPlacementMode;
typedef struct {
    OskPlacementMode mode;
    double x, y; // Fractions of available travel from the lower left, independent of the current display.
} PianoOskLayout;

static inline double piano_osk_fraction(double value) {
    return fmin(1, fmax(0, value));
}

static inline PianoOskLayout piano_osk_restore(bool split, bool floating, bool saved, double x, double y) {
    const bool valid = saved && isfinite(x) && isfinite(y);
    const PianoOskLayout layout = {floating ? kOskFloating : split ? kOskSplit : kOskDocked,
                                   valid ? piano_osk_fraction(x) : 0.5, valid ? piano_osk_fraction(y) : 0.1};
    return layout;
}

static inline OskPlacementMode piano_osk_toggle(OskPlacementMode current, OskPlacementMode button) {
    return current == button ? kOskDocked : button;
}

static inline OskPlacementMode piano_osk_layout(OskPlacementMode wanted, bool desktop, bool pad, bool landscape) {
    if (pad || (wanted == kOskFloating && !desktop) || (wanted == kOskSplit && !landscape)) return kOskDocked;
    return wanted;
}

// REQ-016 compact card in points, 16 columns at 30 pt and five 46 pt rows plus the grip.
enum { kOskCompactWidth = 480, kOskCompactHeight = 260 };

static inline PianoOskRect piano_osk_float(PianoOskLayout layout, PianoOskRect usable) {
    const double w = fmin(kOskCompactWidth, usable.width), h = fmin(kOskCompactHeight, usable.height);
    const PianoOskRect card = {usable.x + layout.x * (usable.width - w),
                               usable.y + layout.y * (usable.height - h), w, h};
    return card;
}

// --layout sees only WindowServer bounds. Match the same visible-frame limits as the live card.
static inline bool piano_osk_compact(double width, double height, double usableWidth, double usableHeight) {
    return width == fmin(kOskCompactWidth, usableWidth) && height == fmin(kOskCompactHeight, usableHeight);
}

// A temporarily constrained axis keeps its preference until there is room to move again.
static inline void piano_osk_drag(PianoOskLayout *layout, PianoOskRect usable, PianoOskRect card, double dx, double dy) {
    if (usable.width > card.width)
        layout->x = piano_osk_fraction((card.x + dx - usable.x) / (usable.width - card.width));
    if (usable.height > card.height)
        layout->y = piano_osk_fraction((card.y + dy - usable.y) / (usable.height - card.height));
}

// Keep both panels and the edge decision unchanged throughout a chord.
typedef struct {
    PianoOskRect left, right;
    bool top, clearing;
} PianoOskPlacement;

static inline bool piano_osk_place(PianoOskPlacement *p, PianoOskRect usable, PianoOskRect line, double height,
                                   double left, double right, bool desktop, enum PianoOskMode mode,
                                   bool pointer, bool touching, PianoOskLayout layout) {
    if (touching) return false;
    if (piano_osk_layout(layout.mode, desktop, pointer, usable.width > usable.height) == kOskFloating) {
        memset(p, 0, sizeof(*p));
        p->left = piano_osk_float(layout, usable);
        return true;
    }
    const bool hit = piano_osk_collision(line, usable, height, left, right, p->top, &p->clearing);
    p->top = piano_osk_at_top(desktop, mode, pointer, hit);
    const double y = usable.y + (p->top ? usable.height - height : 0);
    const PianoOskRect first = {usable.x, y, left, height};
    const PianoOskRect second = {usable.x + usable.width - right, y, right, height};
    p->left = first;
    p->right = second;
    return true;
}

// The two notifications between piano-osk and PianoTouchKeyboard, of one login session. The state of the first is the mode in the
// low bits of the time it was set at. PianoTouchKeyboard makes the same number the state of the second once its window shows in
// that mode.
#define PIANO_OSK_MODE_FORMAT "user.uid.%u.org.piano.osk.mode"
#define PIANO_OSK_SEEN_FORMAT "user.uid.%u.org.piano.osk.seen"

// An occluded or missing panel cannot acknowledge a request. Only a
// deliberate dismissal (or idle AUTO) counts as a ready hidden keyboard.
static inline uint64_t piano_osk_reply(uint64_t generation, bool up, bool shown, bool inFront) {
    if (!shown) return up ? 0 : generation | PIANO_OSK_HIDDEN;
    return inFront ? generation : 0;
}

typedef struct {
    uint64_t device, mode, seen;
    bool waiting;
} PianoOskSession;

static inline bool piano_osk_bind(PianoOskSession *session, uint64_t device) {
    if (!device || device == session->device) return false;
    memset(session, 0, sizeof(*session));
    session->device = device;
    return true;
}

static inline bool piano_osk_unbind(PianoOskSession *session, uint64_t device) {
    if (!device || device != session->device) return false;
    memset(session, 0, sizeof(*session));
    return true;
}

// When PianoTouchKeyboard is up: a finger raises it, the focus only says where the text goes.
typedef struct {
    enum PianoOskMode mode;
    bool up;
    bool text;     // the focus is where text can go
    unsigned looks; // pending focus checks for recent touches
    bool tap;      // unconsumed finger or pen press during the focus checks
    uint64_t focusGeneration;
    bool pending;  // AUTO panel retained while its text target is unknown
} PianoOskRise;

// A missing palette disables tap tracking only. Manual Show uses PINNED.
static inline enum PianoOskMode piano_osk_panel_mode(uint64_t asked, bool palette) {
    enum PianoOskMode mode = (enum PianoOskMode)(asked & PIANO_OSK_MODE_BITS);
    return mode == PIANO_OSK_AUTO && !palette ? PIANO_OSK_MANUAL : mode;
}

static inline uint64_t piano_osk_panel_reply(uint64_t asked, const PianoOskRise *panel, bool shown, bool inFront) {
    if ((asked & PIANO_OSK_MODE_BITS) != panel->mode) return 0;
    return piano_osk_reply(asked, panel->up, shown, inFront);
}

enum { kOskTransferMs = 300 };  // TouchKeyboard.m, commit 822d192b (kNextField), IMK gaps up to 260 ms

static inline bool piano_osk_accepts_input(const PianoOskRise *k, bool shown, bool pointer) {
    return shown && (pointer || !k->pending);
}

static inline uint64_t piano_osk_depart(PianoOskRise *k) {
    k->text = false;
    k->pending = k->mode == PIANO_OSK_AUTO && k->up;
    return ++k->focusGeneration;
}

static inline bool piano_osk_expire(PianoOskRise *k, uint64_t token) {
    if (!k->pending || token != k->focusGeneration) return false;
    // A late entry may still belong to a live touch probe, even if the old client consumed its tap.
    if (k->looks) k->tap = true;
    k->pending = k->up = false;
    return true;
}

static inline uint64_t piano_osk_boundary(PianoOskRise *k) {
    piano_osk_expire(k, k->focusGeneration);
    k->tap = false;
    return ++k->focusGeneration;
}

static inline void piano_osk_set_mode(PianoOskRise *k, enum PianoOskMode mode) {
    if (mode == k->mode) return;
    k->tap = false;
    k->up = mode == PIANO_OSK_ALWAYS || mode == PIANO_OSK_PINNED;
    k->mode = mode;
}

static inline void piano_osk_pressed(PianoOskRise *k, bool pointer) {
    k->tap = !pointer && k->mode == PIANO_OSK_AUTO;
    if (!pointer && k->mode == PIANO_OSK_ALWAYS) k->up = true;
}

static inline void piano_osk_finish_look(PianoOskRise *k) {
    if (!--k->looks) k->tap = false;
}

static inline void piano_osk_focused(PianoOskRise *k, bool text) {
    k->pending = false;
    k->text = text;
    if (k->mode == PIANO_OSK_AUTO) k->up = text && (k->up || k->tap);
    if (text) k->tap = false;
}

// The focus is where it was before a finger came down: a tap in the text puts the caret somewhere or finds an empty field, a
// scroll does neither, and a selection is made to be copied.
static inline void piano_osk_looked(PianoOskRise *k, bool selection, bool moved, bool blank) {
    if (k->tap && k->text && !selection && (moved || blank)) {
        k->up = true;
        k->tap = false;
    }
}

// Policy for menu requests and automatic macOS Accessibility Keyboard transitions.
enum PianoOskAction {
    PIANO_OSK_NONE = 0,
    PIANO_OSK_SHOW = 1,
    PIANO_OSK_HIDE = 2,
};

typedef struct {
    bool pinned;  // Explicit Show survives a lock cycle, even with a cover.
    bool automatic;
    bool protectedSession; // LoginWindow or locked Aqua
    bool dismissed;
    bool restoreHidden;
    bool coverHidePending;
    enum PianoOskAction request;
    bool initialized;
    bool coverAttached;
    unsigned externalCount;
    bool lastHasKeyboard;
} PianoOskPolicy;

typedef struct {
    enum PianoOskAction action;
    bool hasKeyboard;
    const char *reason;
} PianoOskDecision;

static inline void piano_osk_init(PianoOskPolicy *p) {
    memset(p, 0, sizeof(*p));
}

// launchd runs the LoginWindow agent as root and Aqua as the desktop user.
static inline bool piano_osk_login_window(unsigned euid) {
    return euid == 0;
}

enum PianoOskCommand { PIANO_OSK_UNKNOWN, PIANO_OSK_QUERY, PIANO_OSK_CHANGE };
enum PianoOskRequestResult { PIANO_OSK_IGNORE, PIANO_OSK_PUBLISH, PIANO_OSK_RECONCILE };

static inline enum PianoOskRequestResult piano_osk_request(PianoOskPolicy *p, bool locked,
                                                           enum PianoOskCommand command) {
    if (command == PIANO_OSK_UNKNOWN) return PIANO_OSK_IGNORE;
    // A query that discovers a missed unlock must retire the lock-only keyboard.
    if (command == PIANO_OSK_QUERY && !locked && !p->protectedSession) return PIANO_OSK_PUBLISH;
    p->protectedSession = locked;
    return locked ? PIANO_OSK_IGNORE : PIANO_OSK_RECONCILE;
}

// A visible keyboard at restart may belong to the user or to the lock screen.
static inline void piano_osk_resume(PianoOskPolicy *p, bool locked, bool automatic, bool lockOnly) {
    p->protectedSession = locked;
    p->automatic = automatic;
    p->restoreHidden = lockOnly;
    p->dismissed = automatic && lockOnly;
}

static inline bool piano_osk_streq(const char *a, const char *b) {
    return a && b && strcmp(a, b) == 0;
}

// USB HID Usage Tables 1.4: Generic Desktop Page (0x01), Keyboard (0x06); Keyboard Page (0x07), "a" (0x04).
#define PIANO_OSK_HID_PAGE_GENERIC_DESKTOP 0x01u
#define PIANO_OSK_HID_USAGE_GD_MOUSE 0x02u
#define PIANO_OSK_HID_USAGE_GD_KEYBOARD 0x06u
#define PIANO_OSK_HID_PAGE_KEYBOARD 0x07u
#define PIANO_OSK_HID_PAGE_LED 0x08u
#define PIANO_OSK_HID_USAGE_A 0x04u

// Whether a report descriptor (HID 1.11, 6.2.2) is that of a keyboard one types on: it has an input for the letter "a". A pen's
// button is sent as a key of a keyboard that has no other. A mouse whose buttons can send any key (Logitech's M585) has a whole
// keyboard beside its pointer, but not the lock lights of a real one.
static inline bool piano_osk_types_letters(const uint8_t *d, size_t length) {
    uint32_t page = 0, first = 0, usage = 0;
    bool letter = false, letters = false, lights = false, mouse = false;
    for (size_t i = 0; i < length;) {
        const uint8_t item = d[i++];
        const size_t size = (item & 3u) == 3u ? 4u : item & 3u;
        if (size > length - i) return false;
        uint32_t value = 0;
        for (size_t k = 0; k < size; ++k) value |= (uint32_t)d[i + k] << 8 * k;
        i += size;
        switch (item & 0xfcu) {
            case 0x04: page = value; continue;
            case 0x08: usage = value; letter |= value == PIANO_OSK_HID_USAGE_A; continue;
            case 0x18: first = value; continue;
            case 0x28: letter |= first <= PIANO_OSK_HID_USAGE_A && value >= PIANO_OSK_HID_USAGE_A; continue;
            case 0x80: letters |= letter && page == PIANO_OSK_HID_PAGE_KEYBOARD; break;
            case 0x90: lights |= page == PIANO_OSK_HID_PAGE_LED; break;
            case 0xa0: mouse |= page == PIANO_OSK_HID_PAGE_GENERIC_DESKTOP && usage == PIANO_OSK_HID_USAGE_GD_MOUSE; break;
            case 0xb0: case 0xc0: break;
            default: continue;
        }
        letter = false;   // a main item ends the local ones
        first = usage = 0;
    }
    return letters && (lights || !mouse);
}

// Classify an IOHIDDevice as an external physical keyboard. The tablet's own HID services publish Built-In
// (the pogo cover's keyboard is tracked through PianoKeyboard's piano-keyboard-attached instead), software
// keyboards must not hide the on-screen keyboard, and composite non-keyboard HID devices (such as BLE
// styluses, mice, gamepads, or consumer remotes whose PrimaryUsage is not Generic Desktop / Keyboard) must
// not suppress OSK merely because they expose a secondary keyboard shortcut collection in DeviceUsagePairs.
static inline bool piano_osk_is_external_keyboard(bool builtIn,
                                                  const char *transport,
                                                  bool userResources,
                                                  uint32_t primaryUsagePage,
                                                  uint32_t primaryUsage) {
    if (builtIn) return false;
    if (primaryUsagePage != PIANO_OSK_HID_PAGE_GENERIC_DESKTOP ||
        primaryUsage != PIANO_OSK_HID_USAGE_GD_KEYBOARD) {
        return false;
    }
    // A missing bus alone is inconclusive. DriverKit software devices descend from IOUserResources.
    if (!transport || !*transport) return !userResources;
    return !piano_osk_streq(transport, "Virtual");
}

// Menu Hide suspends auto-show until another physical keyboard transition.
// LoginWindow and the lock screen have no popover, so always allow automatic input there.
static inline PianoOskDecision piano_osk_evaluate(PianoOskPolicy *p,
                                                  bool coverAttached,
                                                  unsigned externalCount,
                                                  bool oskEnabled,
                                                  bool running,
                                                  bool switchControlActive,
                                                  bool switchControlKnown) {
    const bool attached = coverAttached && !p->coverAttached;
    p->coverAttached = coverAttached;
    p->externalCount = externalCount;
    const bool hasKeyboard = coverAttached || externalCount > 0;
    PianoOskDecision out = {PIANO_OSK_NONE, hasKeyboard, "unchanged"};
    const bool wasInit = p->initialized;
    const bool changed = !wasInit || (hasKeyboard != p->lastHasKeyboard);
    p->initialized = true;
    p->lastHasKeyboard = hasKeyboard;

    const enum PianoOskAction request = p->protectedSession ? PIANO_OSK_NONE : p->request;
    p->request = PIANO_OSK_NONE;
    if (attached || (wasInit && changed)) p->dismissed = false;
    p->coverHidePending = coverAttached && (attached || p->coverHidePending);

    // Never interfere when Switch Control is active, or when Switch Control status is unknown
    // while Assistive Control is already running with the virtual keyboard preference off.
    if (switchControlActive || (!switchControlKnown && !oskEnabled && running)) {
        if (changed) out.reason = switchControlActive ? "switch-control-active" : "switch-control-unknown";
        return out;
    }

    const bool coverHide = p->coverHidePending;
    if (switchControlKnown) p->coverHidePending = false;
    if (request == PIANO_OSK_HIDE && !switchControlKnown) return out;
    if (request != PIANO_OSK_NONE) {
        p->restoreHidden = false;
        p->dismissed = request == PIANO_OSK_HIDE;
        out.action = request;
        out.reason = "menu";
        return out;
    }

    const bool restore = !p->protectedSession && p->restoreHidden;
    if (restore && switchControlKnown) p->restoreHidden = false;
    if (!hasKeyboard && (p->protectedSession || (p->automatic && !p->dismissed))) {
        // The preference may survive an Assistive Control exit.
        if (oskEnabled && running) {
            if (changed) out.reason = wasInit ? "already-shown" : "startup-already-shown";
            return out;
        }
        if (p->protectedSession && (!p->automatic || p->dismissed)) p->restoreHidden = true;
        out.action = PIANO_OSK_SHOW;
        out.reason = !wasInit ? "startup-no-keyboard" : changed ? "keyboard-removed" : "closed-without-keyboard";
        return out;
    }

    // Clear a seeded preference on manual startup and undo lock-only shows.
    if (wasInit && !restore && !coverHide && !(changed && hasKeyboard)) return out;
    if (!switchControlKnown) {
        out.reason = "switch-control-unknown";
        return out;
    }
    if (!oskEnabled && !running) {
        out.reason = wasInit ? "already-hidden" : "startup-already-hidden";
        return out;
    }
    out.action = PIANO_OSK_HIDE;
    out.reason = !hasKeyboard ? (restore ? "unlocked" : "startup-manual") :
                 wasInit ? "keyboard-present" : "startup-keyboard-present";
    return out;
}

// Resolve a desktop request before choosing the backend. Only an acknowledged
// generation may retire the fallback. A hidden AUTO palette is ready for taps.
static inline enum PianoOskMode piano_osk_mode(PianoOskPolicy *p, bool attached, unsigned external,
                                             bool blocked, bool pinnedHidden) {
    // A first hidden PINNED reply changes mode before ready is checked.
    // Carry the hide across lock and Switch Control until it is safe.
    if (pinnedHidden || (blocked && p->pinned)) p->restoreHidden = true;
    if (pinnedHidden) p->dismissed = true;
    if (blocked || pinnedHidden || (p->initialized && ((attached && !p->coverAttached) ||
        (external && !p->lastHasKeyboard)))) p->pinned = false;
    if (!blocked && !p->protectedSession && p->request != PIANO_OSK_NONE)
        p->pinned = p->request == PIANO_OSK_SHOW;
    if (blocked) return PIANO_OSK_MANUAL;
    if (!attached && !external && p->protectedSession) return PIANO_OSK_ALWAYS;
    if (p->pinned) return PIANO_OSK_PINNED;
    if (p->request == PIANO_OSK_HIDE || attached || external || !p->automatic)
        return PIANO_OSK_MANUAL;
    return !p->dismissed || p->lastHasKeyboard ? PIANO_OSK_AUTO : PIANO_OSK_MANUAL;
}

static inline enum PianoOskAction piano_osk_fallback(enum PianoOskMode mode, enum PianoOskAction action,
                                                    bool ready, bool waiting, bool enabled, bool running,
                                                    bool active, bool known) {
    if (active || (!known && !enabled && running)) return PIANO_OSK_NONE;
    if (mode == PIANO_OSK_MANUAL) return action;
    if (ready) return known && (enabled || running) ? PIANO_OSK_HIDE : PIANO_OSK_NONE;
    if (waiting || (enabled && running)) return PIANO_OSK_NONE;
    return PIANO_OSK_SHOW;
}

#ifdef __cplusplus
}
#endif
