/*
 * shl6.dll - Stronghold Legends 7-player Skirmish runtime mod (F1 build)
 *
 * What this build does
 * --------------------
 * 1. Injects into StrongholdLegends.exe without modifying any file on disk.
 * 2. Pressing F1 in the game opens a small graphical popup.  The popup lets
 *    the player choose the total player count (2..7), choose a legend ID for
 *    AI seats 2..7, fill the Skirmish lobby immediately, and optionally keep
 *    the same choices armed for the Start button.
 * 3. It also patches the 5-byte CALL at 0x71999A in the Skirmish Start
 *    handler.  That call normally counts session players.  Our replacement
 *    tops the session up to the popup's chosen total and returns the count.
 *
 * Why direct session writes?
 * --------------------------
 * The game's Add-Computer path ends in the protected .rld routine at
 * 0x462400, which rejects seats above 4.  A live 3-player -> 4-player memory
 * diff showed that adding a computer changes these session fields:
 *
 *     A[colour]   (+0x01C + colour) = seat
 *     B[colour]   (+0x03B + colour) = 1        (computer)
 *     T[seat]     (+0x47A + seat)   = colour
 *     S[seat]     (+0x485 + seat)   = legend   (0xFD empty, 0xFF human)
 *     name record (+0x4EC + (seat-2)*0x18)     inline UTF-16 name
 *
 * This DLL writes the same fields itself.  It never calls 0x462400.
 *
 * Safety checks
 * -------------
 * - Refuses to run unless the exe base is exactly 0x400000.
 * - Refuses to patch unless the original bytes at 0x71999A match exactly.
 * - F1 fill refuses to run unless seat 1 is the human and the current count
 *   is between 1 and 6.  It never removes players and never overwrites a
 *   human seat.
 * - Closing the game removes the runtime patch.
 */

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define IMAGE_BASE        0x00400000u
#define SESSION           0x00c8dea0u
#define LORD_MANAGER      0x00a91e58u
#define FUN_COUNT_PLAYERS 0x00462380u
#define FUN_SET_LORD      0x00635bd0u
#define PATCH_VA          0x0071999au
#define PATCH_LEN         5

static const unsigned char kOriginalBytes[PATCH_LEN] = {
    0xE8, 0xE1, 0x89, 0xD4, 0xFF
};

/* Session field offsets. */
#define S_MAP_A   0x01C   /* + colour: seat number                    */
#define S_MAP_B   0x03B   /* + colour: 1 = computer, 0xFF = human     */
#define S_COLOR   0x47A   /* + seat: colour index                     */
#define S_LORD    0x485   /* + seat: 0xFD empty, 0xFF human, 1..9 AI  */
#define S_NAME    0x4EC   /* + (seat-2)*0x18: inline UTF-16 name      */
#define S_ENABLE  0x5C4   /* + seat: slot-enabled flag                */
#define NAME_REC  0x18
#define NAME_CAP  0x10

#define EMPTY_BYTE 0xFD
#define HUMAN_SEAT 0xFF
#define MAX_SEATS  10
#define MIN_TOTAL  2
#define MAX_TOTAL  7

#define WM_SHL6_SHOW_POPUP  (WM_APP + 0x351)
#define WM_SHL6_HIDE_POPUP  (WM_APP + 0x352)
#define WM_SHL6_FILL_DONE   (WM_APP + 0x353)

#define IDC_TOTAL       1001
#define IDC_APPLY_START 1002
#define IDC_FILL        1003
#define IDC_SAVE        1004
#define IDC_CLOSE       1005
#define IDC_STATUS      1006
#define IDC_LEGEND_BASE 1100

static HINSTANCE g_self = NULL;
static DWORD     g_base = 0;
static char      g_log[MAX_PATH] = "shl6.log";
static int       g_patched = 0;

static CRITICAL_SECTION g_lock;
static volatile LONG    g_lock_ready = 0;

/* Popup choices.  Defaults are seven players using six different valid
 * legend IDs.  Only ID 1 (Arthur) has a confirmed ID/name pair from the
 * live snapshot, so the other IDs are labelled generically in the popup. */
static int g_target_total = 7;
static int g_legends[MAX_TOTAL + 1] = {0, 0, 1, 2, 3, 4, 6, 7};
static int g_apply_on_start = 1;

static HWND    g_popup = NULL;
static HWND    g_game_window = NULL;
static WNDPROC g_original_game_wndproc = NULL;
static UINT    g_fill_message = 0;

static HWND g_total_combo = NULL;
static HWND g_legend_combos[MAX_TOTAL + 1] = {0};
static HWND g_apply_checkbox = NULL;
static HWND g_status = NULL;

#define A(x)  ((void *)(g_base + ((x) - IMAGE_BASE)))
#define AD(x) (g_base + ((x) - IMAGE_BASE))

/* ------------------------------------------------------------------ */
/* Logging                                                             */
/* ------------------------------------------------------------------ */
static void xlog(const char *fmt, ...)
{
    if (g_lock_ready)
        EnterCriticalSection(&g_lock);

    FILE *f = fopen(g_log, "a");
    if (f) {
        va_list ap;
        va_start(ap, fmt);
        vfprintf(f, fmt, ap);
        va_end(ap);
        fputc('\n', f);
        fclose(f);
    }

    if (g_lock_ready)
        LeaveCriticalSection(&g_lock);
}

/* ------------------------------------------------------------------ */
/* Game-function thunks                                                */
/*                                                                     */
/* The game functions are MS __thiscall.  Naked thunks avoid compiler  */
/* calling-convention differences between GCC and Clang/MinGW.         */
/* The exe base is verified before either thunk can be used.           */
/* ------------------------------------------------------------------ */
__attribute__((naked)) static int call_count(void *sess)
{
    __asm__ __volatile__(
        "movl 4(%esp), %ecx\n\t"
        "movl $0x00462380, %eax\n\t"
        "jmp *%eax\n\t");
}

__attribute__((naked)) static void call_setlord(int lord, int a2)
{
    __asm__ __volatile__(
        "movl 4(%esp), %eax\n\t"       /* lord */
        "movl 8(%esp), %edx\n\t"       /* a2 (0x14) */
        "pushl %edx\n\t"
        "pushl %eax\n\t"
        "movl $0x00a91e58, %ecx\n\t"   /* lord manager */
        "movl $0x00635bd0, %eax\n\t"
        "call *%eax\n\t"               /* callee cleans 8 bytes */
        "ret\n\t");
}

/* ------------------------------------------------------------------ */
/* Session filling                                                     */
/* ------------------------------------------------------------------ */
static int valid_lord(int v)
{
    return (v >= 1 && v <= 4) || (v >= 6 && v <= 9);
}

static void dump_slots(const char *tag, unsigned char *s, int n)
{
    xlog("[%s] count=%d lords=%02X %02X %02X %02X %02X %02X %02X "
         "colours=%02X %02X %02X %02X %02X %02X %02X",
         tag, n,
         s[S_LORD + 1], s[S_LORD + 2], s[S_LORD + 3],
         s[S_LORD + 4], s[S_LORD + 5], s[S_LORD + 6], s[S_LORD + 7],
         s[S_COLOR + 1], s[S_COLOR + 2], s[S_COLOR + 3],
         s[S_COLOR + 4], s[S_COLOR + 5], s[S_COLOR + 6],
         s[S_COLOR + 7]);
}

static void write_name(unsigned char *s, int seat, int lord)
{
    int rec = seat - 2;
    if (rec < 0 || rec > MAX_SEATS - 2)
        return;

    unsigned char *base = s + S_NAME + rec * NAME_REC;
    wchar_t *buf = (wchar_t *)base;
    const wchar_t *name = (lord == 1) ? L"Arthur" : L"Legend";
    int len = 0;

    while (name[len] && len < 7) {
        buf[len] = name[len];
        len++;
    }
    if (lord != 1 && len < 7)
        buf[len++] = (wchar_t)('0' + lord);
    buf[len] = 0;

    *(wchar_t **)(base + 0x10) = buf + len;
    *(wchar_t **)(base + 0x14) = (wchar_t *)(base + NAME_CAP);
}

static int pick_colour(unsigned char *s)
{
    static const int order[] = {1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 3};
    const int n = (int)(sizeof(order) / sizeof(order[0]));
    int i;

    for (i = 0; i < n; i++) {
        if (s[S_MAP_A + order[i]] == 0)
            return order[i];
    }
    return -1;
}

static void snapshot_config(int *target, int legends[MAX_TOTAL + 1],
                            int *apply_on_start)
{
    EnterCriticalSection(&g_lock);
    *target = g_target_total;
    memcpy(legends, g_legends, sizeof(g_legends));
    *apply_on_start = g_apply_on_start;
    LeaveCriticalSection(&g_lock);
}

/*
 * Fill/update AI seats 2..target.
 *
 * Returns the final player count on success, or a negative value if the
 * current session does not look like a Skirmish lobby that is safe to touch.
 * This function is called either from the Start handler (game thread), from
 * the subclassed game window procedure (game thread), or, only if no game
 * window could be subclassed, directly from the popup thread as a fallback.
 */
static int fill_lobby(const char *source, int target,
                      const int legends[MAX_TOTAL + 1])
{
    unsigned char *s = (unsigned char *)A(SESSION);
    int before;
    int seat;

    if (g_base != IMAGE_BASE) {
        xlog("[fill:%s] refused: exe base is not 0x400000", source);
        return -1;
    }
    if (target < MIN_TOTAL || target > MAX_TOTAL) {
        xlog("[fill:%s] refused: bad target %d", source, target);
        return -2;
    }

    before = call_count(s);
    dump_slots(source, s, before);

    if (before < 1 || before > MAX_TOTAL) {
        xlog("[fill:%s] refused: count %d is not a 1..7 lobby", source, before);
        return -3;
    }
    if (s[S_LORD + 1] != HUMAN_SEAT) {
        xlog("[fill:%s] refused: seat 1 is %02X, expected human FF",
             source, s[S_LORD + 1]);
        return -4;
    }
    if (before > target) {
        xlog("[fill:%s] refused: lobby already has %d players, target is %d; "
             "this mod never removes players", source, before, target);
        return -5;
    }

    /* Validate the whole request before writing anything. */
    for (seat = 2; seat <= MAX_TOTAL; seat++) {
        int cur = (signed char)s[S_LORD + seat];
        int occupied = (cur == (signed char)HUMAN_SEAT || valid_lord(cur));

        if (seat <= target && cur == (signed char)HUMAN_SEAT) {
            xlog("[fill:%s] refused: seat %d is another human", source, seat);
            return -6;
        }
        if (seat > target && occupied) {
            xlog("[fill:%s] refused: seat %d is occupied beyond target %d",
                 source, seat, target);
            return -7;
        }
        if (seat <= target && !valid_lord(legends[seat])) {
            xlog("[fill:%s] refused: bad legend %d for seat %d",
                 source, legends[seat], seat);
            return -8;
        }
    }

    for (seat = 2; seat <= target; seat++) {
        int lord = legends[seat];
        int cur = (signed char)s[S_LORD + seat];

        if (valid_lord(cur)) {
            if (cur != lord) {
                /* Mimic the UI's legend-selection call before changing it. */
                call_setlord(lord, 0x14);
                s[S_LORD + seat] = (unsigned char)lord;
                write_name(s, seat, lord);
                xlog("[fill:%s] seat %d legend changed %d -> %d",
                     source, seat, cur, lord);
            } else {
                xlog("[fill:%s] seat %d already present (legend %d)",
                     source, seat, cur);
            }
            continue;
        }

        {
            int colour = pick_colour(s);
            int now;
            if (colour < 0) {
                xlog("[fill:%s] failed: no free colour for seat %d",
                     source, seat);
                return -9;
            }

            /* Mimic the UI's legend-selection call, then write supporting
             * fields first and S[seat] last, so the count only increases
             * once the seat is internally consistent. */
            call_setlord(lord, 0x14);
            write_name(s, seat, lord);
            s[S_COLOR + seat] = (unsigned char)colour;
            s[S_MAP_A + colour] = (unsigned char)seat;
            s[S_MAP_B + colour] = 1;
            s[S_ENABLE + seat] = 1;
            s[S_LORD + seat] = (unsigned char)lord;

            now = call_count(s);
            xlog("[fill:%s] added seat %d legend %d colour %d -> count %d",
                 source, seat, lord, colour, now);
        }
    }

    {
        int after = call_count(s);
        dump_slots(source, s, after);
        if (after != target) {
            xlog("[fill:%s] warning: final count %d, target %d",
                 source, after, target);
            return -10;
        }
        return after;
    }
}

/* Replacement for the Start handler's `call 0x462380`. */
__declspec(dllexport) int shl6_hook_count(void)
{
    unsigned char *s = (unsigned char *)A(SESSION);
    int n = call_count(s);
    int target;
    int legends[MAX_TOTAL + 1];
    int apply_on_start;

    snapshot_config(&target, legends, &apply_on_start);
    xlog("[start] count before=%d target=%d apply=%d", n, target,
         apply_on_start);

    if (apply_on_start && n >= 1 && n <= target) {
        int filled = fill_lobby("start", target, legends);
        if (filled > 0)
            n = filled;
        else
            n = call_count(s);
    }

    xlog("[start] returning count=%d", n);
    return n;
}

/* ------------------------------------------------------------------ */
/* Popup window                                                        */
/* ------------------------------------------------------------------ */
static void set_status(const char *text)
{
    if (g_status)
        SetWindowTextA(g_status, text);
}

static HWND make_control(HWND parent, const char *cls, const char *text,
                         DWORD style, int x, int y, int w, int h, int id)
{
    HWND hwnd = CreateWindowExA(
        0, cls, text, WS_CHILD | WS_VISIBLE | style,
        x, y, w, h, parent, (HMENU)(INT_PTR)id, g_self, NULL);
    if (hwnd) {
        SendMessageA(hwnd, WM_SETFONT,
                     (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    }
    return hwnd;
}

static void add_combo_item(HWND combo, const char *text, int data)
{
    LRESULT index = SendMessageA(combo, CB_ADDSTRING, 0, (LPARAM)text);
    if (index != CB_ERR && index != CB_ERRSPACE)
        SendMessageA(combo, CB_SETITEMDATA, (WPARAM)index, (LPARAM)data);
}

static int combo_data(HWND combo, int fallback)
{
    LRESULT sel = SendMessageA(combo, CB_GETCURSEL, 0, 0);
    LRESULT data;
    if (sel == CB_ERR)
        return fallback;
    data = SendMessageA(combo, CB_GETITEMDATA, (WPARAM)sel, 0);
    return (data == CB_ERR) ? fallback : (int)data;
}

static void select_combo_data(HWND combo, int wanted)
{
    LRESULT count = SendMessageA(combo, CB_GETCOUNT, 0, 0);
    LRESULT i;
    for (i = 0; i < count; i++) {
        if ((int)SendMessageA(combo, CB_GETITEMDATA, (WPARAM)i, 0) == wanted) {
            SendMessageA(combo, CB_SETCURSEL, (WPARAM)i, 0);
            return;
        }
    }
    SendMessageA(combo, CB_SETCURSEL, 0, 0);
}

static void refresh_popup_controls(void)
{
    int target = combo_data(g_total_combo, g_target_total);
    int seat;
    for (seat = 2; seat <= MAX_TOTAL; seat++) {
        if (g_legend_combos[seat])
            EnableWindow(g_legend_combos[seat], seat <= target);
    }
}

static void load_config_into_popup(void)
{
    int target;
    int legends[MAX_TOTAL + 1];
    int apply_on_start;
    int seat;

    snapshot_config(&target, legends, &apply_on_start);
    select_combo_data(g_total_combo, target);
    for (seat = 2; seat <= MAX_TOTAL; seat++)
        select_combo_data(g_legend_combos[seat], legends[seat]);
    SendMessageA(g_apply_checkbox, BM_SETCHECK,
                 apply_on_start ? BST_CHECKED : BST_UNCHECKED, 0);
    refresh_popup_controls();
}

static void save_popup_config(void)
{
    int target = combo_data(g_total_combo, 7);
    int legends[MAX_TOTAL + 1] = {0};
    int apply_on_start;
    int seat;

    if (target < MIN_TOTAL) target = MIN_TOTAL;
    if (target > MAX_TOTAL) target = MAX_TOTAL;
    for (seat = 2; seat <= MAX_TOTAL; seat++)
        legends[seat] = combo_data(g_legend_combos[seat], 1);
    apply_on_start =
        (SendMessageA(g_apply_checkbox, BM_GETCHECK, 0, 0) == BST_CHECKED);

    EnterCriticalSection(&g_lock);
    g_target_total = target;
    for (seat = 2; seat <= MAX_TOTAL; seat++)
        g_legends[seat] = legends[seat];
    g_apply_on_start = apply_on_start;
    LeaveCriticalSection(&g_lock);

    xlog("[popup] saved target=%d legends=%d,%d,%d,%d,%d,%d apply=%d",
         target, legends[2], legends[3], legends[4],
         legends[5], legends[6], legends[7], apply_on_start);
}

static void request_fill_from_popup(void)
{
    int target;
    int legends[MAX_TOTAL + 1];
    int apply_on_start;
    char msg[256];

    save_popup_config();
    snapshot_config(&target, legends, &apply_on_start);

    if (g_game_window && IsWindow(g_game_window) && g_fill_message &&
        g_original_game_wndproc) {
        /* The subclassed game window procedure performs the writes on the
         * game's own thread. */
        PostMessageA(g_game_window, g_fill_message, 0, 0);
        wsprintfA(msg,
                  "Fill requested for %d players. Return to the game; "
                  "Start should become enabled.", target);
        set_status(msg);
        xlog("[popup] posted fill request to game window %p",
             (void *)g_game_window);
    } else {
        /* Fallback only: no subclassed game window was found. */
        int result = fill_lobby("popup-fallback", target, legends);
        if (result > 0) {
            wsprintfA(msg, "Lobby filled: %d players. Return to the game "
                           "and click Start.", result);
        } else {
            wsprintfA(msg, "Fill refused (code %d). Open the Skirmish lobby "
                           "on a matching map first, then press F1.", result);
        }
        set_status(msg);
    }
}

static LRESULT CALLBACK popup_wndproc(HWND hwnd, UINT msg,
                                      WPARAM wparam, LPARAM lparam)
{
    switch (msg) {
    case WM_CREATE: {
        static const int legend_ids[] = {1, 2, 3, 4, 6, 7, 8, 9};
        int seat;
        int y;

        make_control(hwnd, "STATIC",
                     "Stronghold Legends - 7 Player Skirmish",
                     SS_LEFT, 16, 12, 388, 22, -1);
        make_control(hwnd, "STATIC",
                     "Open Skirmish, choose a 5/6/7-player map, then fill here. "
                     "F1 shows/hides this window.",
                     SS_LEFT, 16, 36, 388, 34, -1);

        make_control(hwnd, "STATIC", "Total players:",
                     SS_LEFT, 16, 78, 110, 22, -1);
        g_total_combo = make_control(
            hwnd, "COMBOBOX", "",
            CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
            136, 74, 110, 160, IDC_TOTAL);
        {
            int total;
            for (total = MIN_TOTAL; total <= MAX_TOTAL; total++) {
                char text[32];
                wsprintfA(text, "%d players", total);
                add_combo_item(g_total_combo, text, total);
            }
        }

        y = 112;
        for (seat = 2; seat <= MAX_TOTAL; seat++) {
            char label[32];
            size_t i;
            wsprintfA(label, "AI seat %d legend:", seat);
            make_control(hwnd, "STATIC", label,
                         SS_LEFT, 16, y + 3, 120, 22, -1);
            g_legend_combos[seat] = make_control(
                hwnd, "COMBOBOX", "",
                CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                146, y, 190, 220, IDC_LEGEND_BASE + seat);
            for (i = 0; i < sizeof(legend_ids) / sizeof(legend_ids[0]); i++) {
                char text[48];
                if (legend_ids[i] == 1)
                    wsprintfA(text, "1 - Arthur");
                else
                    wsprintfA(text, "%d - Legend %d",
                              legend_ids[i], legend_ids[i]);
                add_combo_item(g_legend_combos[seat], text, legend_ids[i]);
            }
            y += 34;
        }

        g_apply_checkbox = make_control(
            hwnd, "BUTTON", "Also apply these choices when Start is clicked",
            BS_AUTOCHECKBOX | WS_TABSTOP, 16, y + 4, 388, 24,
            IDC_APPLY_START);
        y += 36;

        make_control(hwnd, "BUTTON", "Fill lobby now",
                     BS_DEFPUSHBUTTON | WS_TABSTOP,
                     16, y, 150, 32, IDC_FILL);
        make_control(hwnd, "BUTTON", "Save choices",
                     BS_PUSHBUTTON | WS_TABSTOP,
                     176, y, 110, 32, IDC_SAVE);
        make_control(hwnd, "BUTTON", "Close (F1)",
                     BS_PUSHBUTTON | WS_TABSTOP,
                     296, y, 108, 32, IDC_CLOSE);
        y += 42;

        g_status = make_control(
            hwnd, "STATIC",
            "Ready. Use qw_5, qw_6, or qw_7 for that player count.",
            SS_LEFT, 16, y, 388, 52, IDC_STATUS);

        load_config_into_popup();
        return 0;
    }

    case WM_COMMAND:
        if (LOWORD(wparam) == IDC_TOTAL &&
            HIWORD(wparam) == CBN_SELCHANGE) {
            refresh_popup_controls();
            return 0;
        }
        if (LOWORD(wparam) == IDC_FILL) {
            request_fill_from_popup();
            return 0;
        }
        if (LOWORD(wparam) == IDC_SAVE) {
            save_popup_config();
            set_status("Choices saved. They will also be applied on Start "
                       "if the checkbox is enabled.");
            return 0;
        }
        if (LOWORD(wparam) == IDC_CLOSE || LOWORD(wparam) == IDCANCEL) {
            ShowWindow(hwnd, SW_HIDE);
            if (g_game_window && IsWindow(g_game_window))
                SetForegroundWindow(g_game_window);
            return 0;
        }
        break;

    case WM_SHL6_SHOW_POPUP:
        load_config_into_popup();
        ShowWindow(hwnd, SW_SHOWNORMAL);
        BringWindowToTop(hwnd);
        SetForegroundWindow(hwnd);
        return 0;

    case WM_SHL6_HIDE_POPUP:
        ShowWindow(hwnd, SW_HIDE);
        if (g_game_window && IsWindow(g_game_window))
            SetForegroundWindow(g_game_window);
        return 0;

    case WM_SHL6_FILL_DONE: {
        char msg[256];
        int result = (int)wparam;
        if (result > 0) {
            wsprintfA(msg, "Lobby filled: %d players. Close this window "
                           "and click Start.", result);
        } else {
            wsprintfA(msg, "Fill refused (code %d). Open the Skirmish lobby "
                           "on a matching map first, then press F1. See shl6.log.",
                      result);
        }
        set_status(msg);
        return 0;
    }

    case WM_CLOSE:
        ShowWindow(hwnd, SW_HIDE);
        if (g_game_window && IsWindow(g_game_window))
            SetForegroundWindow(g_game_window);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcA(hwnd, msg, wparam, lparam);
}

static DWORD WINAPI popup_thread(LPVOID arg)
{
    WNDCLASSEXA wc;
    MSG msg;

    (void)arg;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = popup_wndproc;
    wc.hInstance = g_self;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "Shl6PopupWindow";

    if (!RegisterClassExA(&wc) &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        xlog("[popup] RegisterClassEx failed: %lu", GetLastError());
        return 0;
    }

    g_popup = CreateWindowExA(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        wc.lpszClassName,
        "Stronghold Legends - 7 Player Mod",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        CW_USEDEFAULT, CW_USEDEFAULT, 436, 534,
        NULL, NULL, g_self, NULL);

    if (!g_popup) {
        xlog("[popup] CreateWindowEx failed: %lu", GetLastError());
        return 0;
    }

    xlog("[popup] graphical window created; press F1 in the game");

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageA(g_popup, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Game-window subclass: F1 suppression + fill on the game thread      */
/* ------------------------------------------------------------------ */
static LRESULT CALLBACK game_wndproc(HWND hwnd, UINT msg,
                                     WPARAM wparam, LPARAM lparam)
{
    if (g_fill_message && msg == g_fill_message) {
        int target;
        int legends[MAX_TOTAL + 1];
        int apply_on_start;
        int result;

        snapshot_config(&target, legends, &apply_on_start);
        result = fill_lobby("F1", target, legends);
        if (g_popup && IsWindow(g_popup))
            PostMessageA(g_popup, WM_SHL6_FILL_DONE, (WPARAM)result, 0);
        return 0;
    }

    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && wparam == VK_F1) {
        /* The polling thread toggles the popup.  Swallow F1 here so the
         * game does not also treat it as a help/game command. */
        return 0;
    }

    if (msg == WM_NCDESTROY && g_original_game_wndproc) {
        WNDPROC original = g_original_game_wndproc;
        SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)original);
        if (g_game_window == hwnd) {
            g_game_window = NULL;
            g_original_game_wndproc = NULL;
        }
        return CallWindowProcA(original, hwnd, msg, wparam, lparam);
    }

    if (g_original_game_wndproc)
        return CallWindowProcA(g_original_game_wndproc, hwnd, msg,
                               wparam, lparam);
    return DefWindowProcA(hwnd, msg, wparam, lparam);
}

struct find_window_data {
    DWORD pid;
    HWND best;
    long best_area;
};

static BOOL CALLBACK find_game_window_proc(HWND hwnd, LPARAM lparam)
{
    struct find_window_data *data = (struct find_window_data *)lparam;
    DWORD pid = 0;
    RECT rc;
    long area;
    char cls[128];

    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != data->pid || hwnd == g_popup || !IsWindowVisible(hwnd))
        return TRUE;
    if (!GetWindowRect(hwnd, &rc))
        return TRUE;

    cls[0] = 0;
    GetClassNameA(hwnd, cls, (int)sizeof(cls));
    if (strcmp(cls, "Shl6PopupWindow") == 0)
        return TRUE;

    area = (long)(rc.right - rc.left) * (long)(rc.bottom - rc.top);
    if (area > data->best_area) {
        data->best_area = area;
        data->best = hwnd;
    }
    return TRUE;
}

static DWORD WINAPI game_window_watch_thread(LPVOID arg)
{
    (void)arg;

    for (;;) {
        if (!g_game_window || !IsWindow(g_game_window)) {
            struct find_window_data data;
            data.pid = GetCurrentProcessId();
            data.best = NULL;
            data.best_area = 0;
            EnumWindows(find_game_window_proc, (LPARAM)&data);

            if (data.best) {
                WNDPROC previous = (WNDPROC)SetWindowLongPtrA(
                    data.best, GWLP_WNDPROC, (LONG_PTR)game_wndproc);
                if (previous && previous != game_wndproc) {
                    g_game_window = data.best;
                    g_original_game_wndproc = previous;
                    xlog("[window] subclassed game window %p area=%ld",
                         (void *)g_game_window, data.best_area);
                } else if (previous == game_wndproc) {
                    g_game_window = data.best;
                } else {
                    xlog("[window] subclass failed: %lu", GetLastError());
                }
            }
        }
        Sleep(1000);
    }
}

/* ------------------------------------------------------------------ */
/* F1 polling                                                          */
/* ------------------------------------------------------------------ */
static int foreground_is_ours(void)
{
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (!fg)
        return 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

static DWORD WINAPI hotkey_thread(LPVOID arg)
{
    int was_down = 0;
    (void)arg;

    for (;;) {
        int down = (GetAsyncKeyState(VK_F1) & 0x8000) != 0;
        if (down && !was_down && foreground_is_ours()) {
            if (g_popup && IsWindow(g_popup)) {
                if (IsWindowVisible(g_popup))
                    PostMessageA(g_popup, WM_SHL6_HIDE_POPUP, 0, 0);
                else
                    PostMessageA(g_popup, WM_SHL6_SHOW_POPUP, 0, 0);
            } else {
                xlog("[hotkey] F1 pressed but popup window is not ready");
            }
        }
        was_down = down;
        Sleep(40);
    }
}

/* ------------------------------------------------------------------ */
/* Patch installation and initialization                               */
/* ------------------------------------------------------------------ */
static int install_patch(void)
{
    unsigned char *p = (unsigned char *)A(PATCH_VA);
    DWORD old = 0;
    long rel;

    if (memcmp(p, kOriginalBytes, PATCH_LEN) != 0) {
        xlog("[!] expected bytes not found at 0x%08X; not patching",
             AD(PATCH_VA));
        xlog("    found: %02X %02X %02X %02X %02X",
             p[0], p[1], p[2], p[3], p[4]);
        return 0;
    }
    if (!VirtualProtect(p, PATCH_LEN, PAGE_EXECUTE_READWRITE, &old)) {
        xlog("[!] VirtualProtect failed: %lu", GetLastError());
        return 0;
    }

    rel = (long)((unsigned char *)&shl6_hook_count - (p + PATCH_LEN));
    p[0] = 0xE8; /* CALL, so hook ret resumes at 0x71999F */
    memcpy(p + 1, &rel, 4);

    VirtualProtect(p, PATCH_LEN, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, PATCH_LEN);

    g_patched = 1;
    xlog("[+] patched 0x%08X -> hook %p", AD(PATCH_VA),
         (void *)&shl6_hook_count);
    return 1;
}

static void start_thread(LPTHREAD_START_ROUTINE fn, const char *name)
{
    HANDLE thread = CreateThread(NULL, 0, fn, NULL, 0, NULL);
    if (thread) {
        CloseHandle(thread);
    } else {
        xlog("[!] could not start %s thread: %lu", name, GetLastError());
    }
}

static DWORD WINAPI init_thread(LPVOID arg)
{
    HMODULE self = NULL;
    unsigned char *patch;
    unsigned char *slots;
    int n;

    (void)arg;
    InitializeCriticalSection(&g_lock);
    InterlockedExchange(&g_lock_ready, 1);

    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)&init_thread, &self)) {
        GetModuleFileNameA(self, g_log, MAX_PATH);
        {
            char *slash = strrchr(g_log, '\\');
            if (slash)
                strcpy(slash + 1, "shl6.log");
        }
    }

    g_base = (DWORD)GetModuleHandleA(NULL);
    xlog("=================================================");
    xlog("shl6.dll F1 build loaded. exe base=0x%08X expected=0x%08X",
         g_base, IMAGE_BASE);

    if (g_base != IMAGE_BASE) {
        xlog("[!] base differs; refusing to touch anything");
        return 0;
    }

    patch = (unsigned char *)A(PATCH_VA);
    if (memcmp(patch, kOriginalBytes, PATCH_LEN) != 0) {
        xlog("[!] bytes at 0x%08X are %02X %02X %02X %02X %02X; "
             "wrong exe or already patched. Refusing.",
             AD(PATCH_VA), patch[0], patch[1], patch[2], patch[3], patch[4]);
        return 0;
    }

    n = call_count(A(SESSION));
    slots = (unsigned char *)AD(SESSION + 0x486);
    xlog("session count at load=%d slots=%02X %02X %02X %02X %02X "
         "%02X %02X %02X %02X %02X",
         n, slots[0], slots[1], slots[2], slots[3], slots[4],
         slots[5], slots[6], slots[7], slots[8], slots[9]);

    {
        char flag[MAX_PATH];
        char *slash;
        strcpy(flag, g_log);
        slash = strrchr(flag, '\\');
        if (slash)
            strcpy(slash + 1, "shl6_nopatch.txt");
        if (GetFileAttributesA(flag) != INVALID_FILE_ATTRIBUTES) {
            xlog("[i] shl6_nopatch.txt present; injection test only, "
                 "no patch and no F1 popup");
            return 0;
        }
    }

    if (!install_patch())
        return 0;

    g_fill_message = RegisterWindowMessageA("Shl6FillLobbyMessage.v4");
    if (!g_fill_message)
        xlog("[!] RegisterWindowMessage failed: %lu", GetLastError());

    start_thread(popup_thread, "popup");
    start_thread(game_window_watch_thread, "game-window watch");
    start_thread(hotkey_thread, "F1 hotkey");

    xlog("ready: open Skirmish on a matching 5/6/7-player map, press F1, choose players/legends, "
         "click Fill lobby now, then click Start");
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        HANDLE thread;
        g_self = h;
        DisableThreadLibraryCalls(h);
        thread = CreateThread(NULL, 0, init_thread, NULL, 0, NULL);
        if (thread)
            CloseHandle(thread);
    }
    return TRUE;
}
