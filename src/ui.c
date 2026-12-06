#include "dmod.h"
#include "dmosi.h"
#include "ui.h"
#include <string.h>
#include <errno.h>
#include <stdatomic.h>

#define CACHE_ENTRIES       256u            /* Properties the view has (about 180) */
#define NAME_MAX_LEN        24u
#define VALUE_MAX_LEN       60u

/* What was set in the view last: only a change is sent (every property change is a redraw, on an e-paper a refresh) */
typedef struct
{
    char    name[NAME_MAX_LEN];
    char    text[VALUE_MAX_LEN];
    int32_t number;
    bool    is_text;
    bool    rejected;       /* the view has no such property: said once, not tried again */
} cache_entry_t;

typedef struct
{
    uint32_t        claim;
    cache_entry_t   entries[CACHE_ENTRIES];
    uint32_t        count;
    uint32_t        failed;         /* sets the view did not take: it has no such property (the contract is broken) */
} cache_t;

#define TYPED_MAX       36U                         /* Bytes of the text of the search bar */
#define DOCK_SLOTS      4U
#define SHORTCUTS_FILE  "/ext/phoneui-shortcuts"

/* The pages of the view (docs/contract.md, `page`) */
#define PAGE_HOME       0
#define PAGE_APPS       1
#define PAGE_APP        6                           /* an application, in a rent */

/* Where an application lives when the view does not say (`app.x`, `app.y`, `app.w`, `app.h`): the area of the page between the status bar
 * and the buttons (the view's page 6 is empty there) - the e-paper's of 240 x 320 */
#define APP_RECT_X      0
#define APP_RECT_Y      19
#define APP_RECT_W      240
#define APP_RECT_H      275
/* USB HID usages for editing and leaving the active view. */
#define KEY_ENTER       0x28u
#define KEY_ESCAPE      0x29u
#define KEY_BACKSPACE   0x2Au

/* The on-screen keyboard: a strip at the bottom of the application's area, rented to the `keyboard` application while the application
 * has a text field in use (libdmview_rent_request_text()). The view says how high (`kbd.h`), else this */
#define KBD_RECT_H      300
#define KBD_START_TICKS 5000U
#define APP_START_MS    30000U
#define APP_LOAD_STACK  6144U

/* Dmod_Spawn keeps argv for the life of the child, including after cancellation. */
typedef struct app_job
{
    struct app_job*     next;
    dmosi_thread_t      loader;
    dmosi_semaphore_t   finished;
    atomic_bool         cancelled;
    uint32_t            started;
    uint32_t            rent;
    int                 pid;
    int                 argc;
    char                name[PHONEUI_TEXT];
    char                rent_name[48];
    char                icon[PHONEUI_ICON_PATH];
    char                open[12];
    char*               argv[6];
} app_job_t;

typedef struct
{
    char app[DOCK_SLOTS][PHONEUI_TEXT];
} shortcuts_t;

struct ui
{
    cache_t             cache;
    phoneui_backend_t   backend;
    int                 inbox_tab;
    int                 store_tab;
    int                 thread_tab;         /* the tab and the row of the open conversation */
    int                 thread_row;
    unsigned            toasts;
    bool                notification_panel;
    uint32_t            notes_serial;       /* the notifications the home screen shows (phoneui_backend_notifications_serial()) */
    char                typed[TYPED_MAX + 1];   /* What the keyboard wrote (UTF-8) */
    bool                typing;                 /* The search bar is where the keys go: it shows a cursor */
    phoneui_app_t       apps[PHONEUI_APPS];     /* The applications of the list, as the view shows them */
    unsigned            app_count;
    unsigned            app_slots[PHONEUI_APPS];
    unsigned            app_slot_count;
    unsigned            app_slot_limit;
    bool                shortcuts_view;
    bool                shortcut_picker_view;
    unsigned            shortcut_picker_slot; /* One-based dock position, 0 when browsing apps */
    shortcuts_t         shortcuts;
    char                pending_shortcut[PHONEUI_TEXT];
    int                 page;                   /* The page of the view */
    uint32_t            rent;                   /* The rent of the application that runs, 0: none */
    bool                overlay;                /* The shade or the lock screen is over the page: the rent is put aside */
    uint32_t            goto_count;             /* Makes every request for a page another value of the property */
    app_job_t*          jobs;
    app_job_t*          app;
    bool                app_presented;
    bool                startup_view;
    ui_keyboard_t       keyboard;
    bool                kbd_requested;
    bool                kbd_ready;
    uint32_t            kbd_rent;
    uint32_t            kbd_pid;
    uint32_t            kbd_started;
    char                kbd_rent_name[48];
    char*               kbd_argv[6];
};

static cache_entry_t* cache_find(cache_t* cache, const char* name)
{
    for (uint32_t i = 0; i < cache->count; i++)
    {
        if (strcmp(cache->entries[i].name, name) == 0)
            return &cache->entries[i];
    }
    if (cache->count >= CACHE_ENTRIES)
        return NULL;
    cache_entry_t* e = &cache->entries[cache->count++];
    memset(e, 0, sizeof(*e));
    Dmod_SnPrintf(e->name, sizeof(e->name), "%s", name);
    e->number = -0x7FFFFFFF;
    return e;
}

static void set_int(cache_t* cache, const char* name, int32_t value)
{
    cache_entry_t* e = cache_find(cache, name);
    if (e != NULL && (e->rejected || (!e->is_text && e->number == value)))
        return;
    if (libdmview_prop_set_int(cache->claim, name, value) != 0)
    {
        cache->failed++;
        DMOD_LOG_WARN("phoneui: the view does not take %s\n", name);
        if (e != NULL)
            e->rejected = true;
    }
    else if (e != NULL)
    {
        e->is_text = false;
        e->number = value;
    }
}

static void set_text(cache_t* cache, const char* name, const char* value)
{
    cache_entry_t* e = cache_find(cache, name);
    if (e != NULL && (e->rejected || (e->is_text && strcmp(e->text, value) == 0)))
        return;
    if (libdmview_prop_set_string(cache->claim, name, value) != 0)
    {
        cache->failed++;
        DMOD_LOG_WARN("phoneui: the view does not take %s\n", name);
        if (e != NULL)
            e->rejected = true;
    }
    else if (e != NULL)
    {
        e->is_text = true;
        Dmod_SnPrintf(e->text, sizeof(e->text), "%s", value);
    }
}

static void set_indexed_int(cache_t* cache, const char* prefix, unsigned i, const char* field, int32_t value)
{
    char name[NAME_MAX_LEN];
    Dmod_SnPrintf(name, sizeof(name), "%s%u.%s", prefix, i, field);
    set_int(cache, name, value);
}

static void set_indexed_text(cache_t* cache, const char* prefix, unsigned i, const char* field, const char* value)
{
    char name[NAME_MAX_LEN];
    Dmod_SnPrintf(name, sizeof(name), "%s%u.%s", prefix, i, field);
    set_text(cache, name, value);
}

/* The properties of the view, from the backend (docs/contract.md) */

void ui_show_status(ui_t ui)
{
    phoneui_status_t s;
    phoneui_backend_status(ui->backend, &s);
    set_text(&ui->cache, "clock", s.clock);
    set_text(&ui->cache, "date", s.date);
    set_text(&ui->cache, "home.line", s.line);
    set_int(&ui->cache, "battery", s.battery);
    set_int(&ui->cache, "charging", s.charging);
    set_int(&ui->cache, "externalPower", s.external_power);
    set_text(&ui->cache, "q.battery", s.battery_line);
    set_int(&ui->cache, "signal", s.signal);
    set_int(&ui->cache, "wifi", s.wifi);
    set_int(&ui->cache, "q0", s.wifi_enabled);
    set_int(&ui->cache, "bt", s.bt);
    set_int(&ui->cache, "gps", s.gps);
    set_int(&ui->cache, "lora", s.lora);
}

static void show_rows(ui_t ui, const char* prefix, const phoneui_row_t* rows, unsigned count, bool with_initial)
{
    for (unsigned i = 0; i < count; i++)
    {
        set_indexed_text(&ui->cache, prefix, i, "title", rows[i].title);
        set_indexed_text(&ui->cache, prefix, i, "text", rows[i].text);
        set_indexed_text(&ui->cache, prefix, i, "time", rows[i].time);
        if (with_initial)
            set_indexed_text(&ui->cache, prefix, i, "initial", rows[i].initial);
        set_indexed_int(&ui->cache, prefix, i, "badge", rows[i].badge);
        set_indexed_int(&ui->cache, prefix, i, "kind", rows[i].kind);          /* (last: the row is shown with its texts) */
    }
}

static void show_notification_panel_rows(ui_t ui, const char* prefix, const phoneui_row_t rows[PHONEUI_NOTIFICATIONS])
{
    for (unsigned i = 0; i < PHONEUI_NOTIFICATIONS; i++)
    {
        set_indexed_text(&ui->cache, prefix, i, "title", rows[i].title);
        set_indexed_text(&ui->cache, prefix, i, "text", rows[i].text);
        set_indexed_int(&ui->cache, prefix, i, "kind", rows[i].kind);
    }
}

static void show_home(ui_t ui)
{
    phoneui_row_t rows[PHONEUI_NOTIFICATIONS];
    ui->notes_serial = phoneui_backend_notifications_serial(ui->backend);
    size_t count = phoneui_backend_notifications(ui->backend, rows, false);
    if (!ui->notification_panel)
    {
        show_rows(ui, "n", rows, PHONEUI_NOTIFICATIONS, false);
        return;
    }
    set_int(&ui->cache, "n.count", (int32_t)count);
    show_notification_panel_rows(ui, "n", rows);
    (void)phoneui_backend_notifications(ui->backend, rows, true);
    show_notification_panel_rows(ui, "ln", rows);
}

void ui_show_notifications(ui_t ui)
{
    if (phoneui_backend_notifications_serial(ui->backend) != ui->notes_serial)
        show_home(ui);
}

static void show_inbox(ui_t ui)
{
    phoneui_row_t rows[PHONEUI_THREADS];
    phoneui_backend_inbox(ui->backend, ui->inbox_tab, rows);
    show_rows(ui, "m", rows, PHONEUI_THREADS, true);
}

static void show_thread(ui_t ui)
{
    phoneui_thread_t t;
    phoneui_backend_thread(ui->backend, ui->thread_tab, ui->thread_row, &t);
    set_text(&ui->cache, "chat.title", t.title);
    set_text(&ui->cache, "chat.sub", t.sub);
    set_text(&ui->cache, "chat.ini", t.initial);
    set_text(&ui->cache, "chat.stamp", t.stamp);
    set_text(&ui->cache, "chat.state", t.state);
    for (unsigned i = 0; i < PHONEUI_BUBBLES; i++)
    {
        set_indexed_text(&ui->cache, "c", i, "l1", t.bubbles[i].line1);
        set_indexed_text(&ui->cache, "c", i, "l2", t.bubbles[i].line2);
        set_indexed_int(&ui->cache, "c", i, "side", t.bubbles[i].side);
    }
}

static void show_quick(ui_t ui)
{
    phoneui_quick_t q;
    phoneui_backend_quick(ui->backend, &q);
    for (unsigned i = 0; i < PHONEUI_QUICK; i++)
    {
        char name[NAME_MAX_LEN];
        Dmod_SnPrintf(name, sizeof(name), "q%u", i);
        set_int(&ui->cache, name, q.on[i]);
    }
    set_int(&ui->cache, "q.level", q.level);
}

static void show_store(ui_t ui)
{
    phoneui_store_t s;
    phoneui_backend_store(ui->backend, ui->store_tab, &s);
    set_text(&ui->cache, "store.kicker", s.kicker);
    set_text(&ui->cache, "store.title", s.title);
    set_text(&ui->cache, "store.text", s.text);
    for (unsigned i = 0; i < PHONEUI_STORE_ROWS; i++)
    {
        set_indexed_text(&ui->cache, "s", i, "title", s.rows[i].title);
        set_indexed_text(&ui->cache, "s", i, "sub", s.rows[i].sub);
        set_indexed_text(&ui->cache, "s", i, "button", s.rows[i].button);
        set_indexed_int(&ui->cache, "s", i, "kind", s.rows[i].kind);
    }
}

/* Module names use ASCII; leave bytes outside that range as they are. */
static unsigned char fold_ascii(unsigned char ch)
{
    return ch >= 'A' && ch <= 'Z' ? (unsigned char)(ch + ('a' - 'A')) : ch;
}

static bool matches_query(const char* name, const char* query)
{
    if (*query == '\0')
        return true;
    for (; *name != '\0'; name++)
    {
        const char* text = name;
        const char* pattern = query;
        while (*text != '\0' && *pattern != '\0' && fold_ascii(*text) == fold_ascii(*pattern))
        {
            text++;
            pattern++;
        }
        if (*pattern == '\0')
            return true;
    }
    return false;
}

/* The grid indexes visible results. Launching resolves each cell back to the full app list. */
static void show_apps(ui_t ui)
{
    const char* query = ui->page == PAGE_APPS ? ui->typed : "";
    ui->app_slot_count = 0;
    for (unsigned i = 0; i < ui->app_count && ui->app_slot_count < ui->app_slot_limit; i++)
    {
        if (matches_query(ui->apps[i].name, query))
            ui->app_slots[ui->app_slot_count++] = i;
    }
    for (unsigned slot = 0; slot < ui->app_slot_limit; slot++)
    {
        const bool shown = slot < ui->app_slot_count;
        if (shown)
        {
            const phoneui_app_t* app = &ui->apps[ui->app_slots[slot]];
            set_indexed_text(&ui->cache, "a", slot, "name", app->name);
            set_indexed_text(&ui->cache, "a", slot, "icon", app->icon);
        }
        set_indexed_int(&ui->cache, "a", slot, "on", shown);
    }
}

static int app_index(ui_t ui, const char* name)
{
    for (unsigned i = 0; i < ui->app_count; i++)
    {
        if (strcmp(ui->apps[i].name, name) == 0)
            return (int)i;
    }
    return -1;
}

static const char* shortcuts_path(void)
{
    const char* path = Dmod_GetEnv("PHONEUI_SHORTCUTS");
    return path != NULL && path[0] != '\0' ? path : SHORTCUTS_FILE;
}

static void load_shortcuts(shortcuts_t* shortcuts)
{
    void* file = Dmod_FileOpen(shortcuts_path(), "rb");
    if (file == NULL)
        return;

    shortcuts_t stored;
    char extra;
    bool valid = Dmod_FileRead(&stored, sizeof(stored), 1, file) == 1 &&
                 Dmod_FileRead(&extra, 1, 1, file) == 0;
    Dmod_FileClose(file);
    if (!valid)
        return;
    for (unsigned i = 0; i < DOCK_SLOTS; i++)
        stored.app[i][PHONEUI_TEXT - 1U] = '\0';
    *shortcuts = stored;
}

static bool save_shortcuts(const shortcuts_t* shortcuts)
{
    const char* path = shortcuts_path();
    char temp[256];
    const int length = Dmod_SnPrintf(temp, sizeof(temp), "%s.tmp", path);
    if (length < 0 || (size_t)length >= sizeof(temp))
        return false;
    void* file = Dmod_FileOpen(temp, "wb");
    if (file == NULL)
        return false;

    const bool written = Dmod_FileWrite(shortcuts, sizeof(*shortcuts), 1, file) == 1;
    Dmod_FileClose(file);
    if (written && Dmod_Rename(temp, path) == 0)
        return true;
    (void)Dmod_FileRemove(temp);
    return false;
}

static void show_shortcuts(ui_t ui)
{
    if (!ui->shortcuts_view)
        return;
    for (unsigned slot = 0; slot < DOCK_SLOTS; slot++)
    {
        const char* name = ui->shortcuts.app[slot];
        const int index = app_index(ui, name);
        set_indexed_text(&ui->cache, "d", slot, "name", name);
        set_indexed_text(&ui->cache, "d", slot, "icon", index >= 0 ? ui->apps[index].icon : "appicon");
        set_indexed_int(&ui->cache, "d", slot, "on", name[0] != '\0');
    }
}

static void close_shortcut_menu(ui_t ui)
{
    if (ui->pending_shortcut[0] == '\0')
        return;
    ui->pending_shortcut[0] = '\0';
    set_int(&ui->cache, "dock.menu", 0);
}

static void set_shortcut_picker(ui_t ui, unsigned slot)
{
    if (ui->shortcut_picker_slot == slot)
        return;
    ui->shortcut_picker_slot = slot;
    if (ui->shortcut_picker_view)
        set_int(&ui->cache, "dock.pick", (int32_t)slot);
}

static void refresh_apps(ui_t ui)
{
    ui->app_count = (unsigned)phoneui_backend_apps(ui->backend, ui->apps);
    show_apps(ui);
    show_shortcuts(ui);
}

void ui_show_all(ui_t ui)
{
    ui_show_status(ui);
    show_home(ui);
    show_inbox(ui);
    show_thread(ui);
    show_quick(ui);
    show_store(ui);
    refresh_apps(ui);
}

/* A line at the bottom for the user (the view shows it for a moment): the text changes with every one, or the view would not see it */
static void toast(ui_t ui, const char* message)
{
    char text[VALUE_MAX_LEN];
    Dmod_SnPrintf(text, sizeof(text), "%s%s", message, (ui->toasts++ & 1U) ? " " : "");
    set_text(&ui->cache, "toast", text);
}

/* What the view asked for */
/* The home and apps search fields share the same editor. */
static void show_typed(ui_t ui)
{
    char text[TYPED_MAX + 2];
    Dmod_SnPrintf(text, sizeof(text), "%s%s", ui->typed, ui->typing ? "|" : "");
    set_text(&ui->cache, "search.text", text);
    set_int(&ui->cache, "search.on", ui->typing || ui->typed[0] != '\0');
    if (ui->page == PAGE_APPS)
        show_apps(ui);
}


static unsigned encode_utf8(uint32_t cp, char* out)
{
    if (cp < 0x80U)
    {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800U)
    {
        out[0] = (char)(0xC0U | (cp >> 6));
        out[1] = (char)(0x80U | (cp & 0x3FU));
        return 2;
    }
    if (cp < 0x10000U)
    {
        out[0] = (char)(0xE0U | (cp >> 12));
        out[1] = (char)(0x80U | ((cp >> 6) & 0x3FU));
        out[2] = (char)(0x80U | (cp & 0x3FU));
        return 3;
    }
    out[0] = (char)(0xF0U | (cp >> 18));
    out[1] = (char)(0x80U | ((cp >> 12) & 0x3FU));
    out[2] = (char)(0x80U | ((cp >> 6) & 0x3FU));
    out[3] = (char)(0x80U | (cp & 0x3FU));
    return 4;
}

static void type_char(ui_t ui, uint32_t codepoint)
{
    if (codepoint < 0x20U || codepoint == 0x7FU || codepoint > 0x10FFFFU ||
        (codepoint >= 0xD800U && codepoint <= 0xDFFFU))
        return;
    char bytes[4];
    size_t length = strlen(ui->typed);
    unsigned n = encode_utf8(codepoint, bytes);
    if (length + n > TYPED_MAX)
        return;                                                 /* the bar is full */
    memcpy(ui->typed + length, bytes, n);
    ui->typed[length + n] = '\0';
    show_typed(ui);
}

static void type_erase(ui_t ui)
{
    size_t length = strlen(ui->typed);
    while (length > 0 && ((uint8_t)ui->typed[length - 1U] & 0xC0U) == 0x80U)
        length--;                                               /* the bytes of a character go together */
    if (length > 0)
        length--;
    ui->typed[length] = '\0';
    show_typed(ui);
}

static void kbd_close(ui_t ui);

static void type_key(ui_t ui, int code, char* message, size_t size)
{
    if (code == (int)KEY_BACKSPACE)
        type_erase(ui);
    else if (code == (int)KEY_ESCAPE || code == (int)KEY_ENTER)
    {
        if (code == (int)KEY_ESCAPE || ui->page == PAGE_HOME)
        {
            if (code == (int)KEY_ENTER && ui->typed[0] != '\0')
                Dmod_SnPrintf(message, size, "Search: %s", ui->typed);
            ui->typed[0] = '\0';
        }
        ui->typing = false;
        kbd_close(ui);
        show_typed(ui);
    }
}

/* ---- An application in a rent ---- */

/* The application is shown when its page is open and nothing is over it: the owner draws the shade and the lock screen, a rent is not
 * a window and has no place below them - the application is put aside (not drawn, no input, no timers) until they are gone */
static void rent_update_visible(ui_t ui)
{
    const bool shown = ui->page == PAGE_APP && !ui->overlay;
    if (ui->rent != 0)
        (void)libdmview_rent_set_visible(ui->rent, shown);
    const bool searching = ui->page == PAGE_APPS && !ui->overlay && ui->typing;
    const bool keyboard_visible = ui->kbd_rent != 0 && ui->kbd_ready && (shown || searching);
    if (ui->kbd_rent != 0)
        (void)libdmview_rent_set_visible(ui->kbd_rent, keyboard_visible);
    if (ui->keyboard.module != NULL)
        set_int(&ui->cache, "search.keyboard", keyboard_visible && searching);
}

/* The view goes to a page (the application is what changes the page when its application ends) */
static void goto_page(ui_t ui, int page)
{
    set_int(&ui->cache, "goto", (int32_t)(((++ui->goto_count & 0xFFFFu) << 4) | (uint32_t)page));
}

static libdmview_rect_t app_area(ui_t ui);

/* Releasing the strip lets its process close the input device and exit normally. */
static void kbd_close(ui_t ui)
{
    ui->kbd_requested = false;
    if (ui->kbd_rent == 0)
        return;
    (void)libdmview_rent_release(ui->kbd_rent);
    ui->kbd_rent = 0;
    ui->kbd_ready = false;
    if (ui->rent != 0)
    {
        const libdmview_rect_t area = app_area(ui);
        (void)libdmview_rent_set_rect(ui->rent, &area);
    }
    rent_update_visible(ui);
}

static void kbd_start(ui_t ui)
{
    const libdmview_rect_t area = app_area(ui);
    int32_t height = KBD_RECT_H;
    (void)libdmview_prop_get_int(ui->cache.claim, "kbd.h", &height);
    if (height <= 0 || height >= (int32_t)area.h)
    {
        DMOD_LOG_ERROR("phoneui: no room for the keyboard\n");
        ui->kbd_requested = false;
        return;
    }

    const libdmview_rect_t app = { area.x, area.y, area.w, (uint16_t)(area.h - height) };
    const libdmview_rect_t strip = { area.x, (int16_t)(area.y + app.h), area.w, (uint16_t)height };
    int ret = ui->rent != 0 ? libdmview_rent_set_rect(ui->rent, &app) : 0;
    if (ret == 0)
        ret = libdmview_rent_create(ui->cache.claim, &strip, &ui->kbd_rent);
    if (ret == 0)
        ret = libdmview_rent_set_visible(ui->kbd_rent, false);
    if (ret == 0)
        ret = libdmview_rent_name(ui->kbd_rent, ui->kbd_rent_name, sizeof(ui->kbd_rent_name));
    if (ret == 0)
    {
        ui->kbd_argv[0] = (char*)ui->keyboard.module;
        ui->kbd_argv[1] = "--display";
        ui->kbd_argv[2] = ui->kbd_rent_name;
        ui->kbd_argv[3] = "--node";
        ui->kbd_argv[4] = (char*)ui->keyboard.node;
        const int pid = Dmod_SpawnModule(ui->keyboard.module, 5, ui->kbd_argv, NULL);
        if (pid > 0)
        {
            ui->kbd_pid = (uint32_t)pid;
            ui->kbd_started = dmosi_get_tick_count();
            ret = libdmview_rent_bind(ui->kbd_rent, ui->kbd_pid);
        }
        else
            ret = pid < 0 ? pid : -ENOSYS;
    }
    if (ret != 0)
    {
        DMOD_LOG_ERROR("phoneui: cannot show the keyboard (%d)\n", ret);
        if (ui->kbd_rent != 0)
            kbd_close(ui);
        else
        {
            ui->kbd_requested = false;
            if (ui->rent != 0)
                (void)libdmview_rent_set_rect(ui->rent, &area);
        }
    }
}

void ui_update_keyboard(ui_t ui)
{
    if (ui->kbd_pid != 0)
    {
        dmosi_process_t process = dmosi_process_find_by_id(ui->kbd_pid);
        if (process == NULL || dmosi_process_get_state(process) == DMOSI_PROCESS_STATE_TERMINATED)
        {
            ui->kbd_pid = 0;
            if (ui->kbd_rent != 0)
                kbd_close(ui);
        }
        else if (ui->kbd_rent != 0 && !ui->kbd_ready && dmosi_get_tick_count() - ui->kbd_started >= KBD_START_TICKS)
        {
            DMOD_LOG_WARN("phoneui: keyboard did not claim its area\n");
            kbd_close(ui);
        }
    }
    /* Keep argv and the rent name intact until the previous process has exited. */
    if (ui->kbd_requested && ui->kbd_pid == 0 && !ui->overlay &&
        ((ui->page == PAGE_APPS && ui->typing) || (ui->page == PAGE_APP && ui->app_presented)))
        kbd_start(ui);
}

static void kbd_open(ui_t ui)
{
    if (ui->keyboard.module != NULL && ui->keyboard.node != NULL)
    {
        ui->kbd_requested = true;
        ui_update_keyboard(ui);
    }
}

/* The rent is taken back: the application's claim is gone, which is what it ends by */
static void app_close(ui_t ui)
{
    kbd_close(ui);
    if (ui->app != NULL)
    {
        atomic_store(&ui->app->cancelled, true);
        ui->app = NULL;
    }
    ui->app_presented = false;
    if (ui->startup_view)
        (void)libdmview_prop_set_int(ui->cache.claim, "splash.on", 0);
    if (ui->rent == 0)
        return;
    (void)libdmview_rent_set_focus(ui->rent, false);
    (void)libdmview_rent_release(ui->rent);
    ui->rent = 0;
}

/* The area of the application's page: what the view declares (every screen has its own size), else the e-paper's */
static libdmview_rect_t app_area(ui_t ui)
{
    libdmview_rect_t area = { APP_RECT_X, APP_RECT_Y, APP_RECT_W, APP_RECT_H };
    int32_t x = 0, y = 0, w = 0, h = 0;
    if (libdmview_prop_get_int(ui->cache.claim, "app.x", &x) == 0 && libdmview_prop_get_int(ui->cache.claim, "app.y", &y) == 0 &&
        libdmview_prop_get_int(ui->cache.claim, "app.w", &w) == 0 && libdmview_prop_get_int(ui->cache.claim, "app.h", &h) == 0 &&
        x >= 0 && y >= 0 && w > 0 && h > 0)
    {
        area.x = x;
        area.y = y;
        area.w = w;
        area.h = h;
    }
    return area;
}

/* Package views are siblings of bin/ and icons/ on the volume. */
static bool splash_beside(const app_job_t* job, const char* installed, const char* directory)
{
    const char* name = strrchr(installed, '/');
    if (name == NULL)
        return false;
    const size_t path_len = (size_t)(name - installed);
    const size_t dir_len = strlen(directory);
    if (path_len < dir_len || strncmp(installed + path_len - dir_len, directory, dir_len) != 0)
        return false;

    char volume[DMOD_MAX_FILE_PATH_LENGTH];
    const size_t volume_len = path_len - dir_len;
    if (volume_len >= sizeof(volume))
        return false;
    memcpy(volume, installed, volume_len);
    volume[volume_len] = '\0';

    char view[LIBDMVIEW_PATH_MAX];
    const int length = Dmod_SnPrintf(view, sizeof(view), "%s/views/%s/splash.dmv", volume, job->name);
    return length > 0 && (size_t)length < sizeof(view) && Dmod_FileAvailable(view) &&
           libdmview_rent_set_startup_view(job->rent, view) == 0;
}

static void app_load(void* arg)
{
    app_job_t* job = arg;
    if (!atomic_load(&job->cancelled))
    {
        char executable[DMOD_MAX_FILE_PATH_LENGTH];
        if (!Dmod_FindModuleFile(job->name, NULL, executable, sizeof(executable)) ||
            !splash_beside(job, executable, "/bin"))
            (void)splash_beside(job, job->icon, "/icons");
    }
    job->pid = atomic_load(&job->cancelled) ? -ECANCELED
        : Dmod_SpawnModule(job->name, job->argc, job->argv, NULL);
    (void)dmosi_semaphore_post(job->finished, 1);
}

static void app_join_loader(app_job_t* job)
{
    (void)dmosi_thread_join(job->loader);
    dmosi_thread_destroy(job->loader);
    job->loader = NULL;
}

static dmosi_process_t app_process(const app_job_t* job)
{
    dmosi_process_t process = job->pid > 0 ? dmosi_process_find_by_id((uint32_t)job->pid) : NULL;
    if (process != NULL)
    {
        const dmosi_process_state_t state = dmosi_process_get_state(process);
        if (state == DMOSI_PROCESS_STATE_TERMINATED || state == DMOSI_PROCESS_STATE_ZOMBIE)
            process = NULL;
    }
    return process;
}

static void app_job_free(app_job_t* job)
{
    if (job->finished != NULL)
        dmosi_semaphore_destroy(job->finished);
    Dmod_Free(job);
}

static void app_error(ui_t ui, const char* message)
{
    app_close(ui);
    goto_page(ui, PAGE_APPS);
    toast(ui, message);
}

void ui_update_app(ui_t ui)
{
    for (app_job_t** link = &ui->jobs; *link != NULL; )
    {
        app_job_t* job = *link;
        if (job->loader != NULL && dmosi_semaphore_wait(job->finished, 1, 0) == 0)
        {
            app_join_loader(job);
            if (job == ui->app && job->pid > 0)
            {
                const int ret = libdmview_rent_bind(ui->rent, (uint32_t)job->pid);
                if (ret == 0)
                {
                    (void)libdmview_rent_set_escape(ui->rent, KEY_ESCAPE);
                    rent_update_visible(ui);
                }
                else
                    app_error(ui, "Cannot bind the application to its screen");
            }
        }

        if (job == ui->app && !ui->app_presented &&
            dmosi_get_tick_count() - job->started >= APP_START_MS)
            app_error(ui, "Application took too long to start");

        if (job->loader == NULL && app_process(job) == NULL)
        {
            if (job == ui->app)
            {
                if (ui->app_presented)
                {
                    app_close(ui);
                    goto_page(ui, PAGE_APPS);
                }
                else
                {
                    char message[VALUE_MAX_LEN];
                    Dmod_SnPrintf(message, sizeof(message), "%s: could not start", job->name);
                    app_error(ui, message);
                }
            }
            *link = job->next;
            app_job_free(job);
        }
        else
            link = &job->next;
    }
}

bool ui_app_starting(ui_t ui)
{
    return ui->app != NULL && !ui->app_presented;
}

static void show_splash(ui_t ui, const phoneui_app_t* app)
{
    if (!ui->startup_view)
        return;

    set_text(&ui->cache, "splash.name", app->name);
    set_text(&ui->cache, "splash.icon", app->icon);
    (void)libdmview_prop_set_int(ui->cache.claim, "splash.on", 1);
}

static void app_launch(ui_t ui, int index, bool with_open, uint32_t open, char* message, size_t size)
{
    if (index < 0 || (unsigned)index >= ui->app_count)
    {
        Dmod_SnPrintf(message, size, "No such application");
        goto_page(ui, PAGE_APPS);
        return;
    }
    const phoneui_app_t* app = &ui->apps[index];
    app_close(ui);
    app_job_t* job = Dmod_Malloc(sizeof(*job));
    if (job == NULL)
    {
        Dmod_SnPrintf(message, size, "%s: out of memory", app->name);
        goto_page(ui, PAGE_APPS);
        return;
    }
    memset(job, 0, sizeof(*job));
    atomic_init(&job->cancelled, false);
    job->finished = dmosi_semaphore_create(0, 1);

    const libdmview_rect_t area = app_area(ui);
    int ret = job->finished != NULL ? libdmview_rent_create(ui->cache.claim, &area, &ui->rent) : -ENOMEM;
    if (ret == 0)
        ret = libdmview_rent_set_visible(ui->rent, false);
    if (ret == 0)
        ret = libdmview_rent_name(ui->rent, job->rent_name, sizeof(job->rent_name));
    if (ret == 0 && ui->startup_view)
        ret = libdmview_rent_set_startup_property(ui->rent, "splash.on");
    if (ret == 0)
    {
        job->rent = ui->rent;
        Dmod_SnPrintf(job->name, sizeof(job->name), "%s", app->name);
        Dmod_SnPrintf(job->icon, sizeof(job->icon), "%s", app->icon);
        job->argv[0] = job->name;
        job->argv[1] = "--display";
        job->argv[2] = job->rent_name;
        job->argc = 3;
        if (with_open)
        {
            Dmod_SnPrintf(job->open, sizeof(job->open), "%u", (unsigned)open);
            job->argv[job->argc++] = "--open";
            job->argv[job->argc++] = job->open;
        }
        show_splash(ui, app);
        goto_page(ui, PAGE_APP);
        job->started = dmosi_get_tick_count();
        job->loader = dmosi_thread_create(app_load, job, dmosi_thread_get_priority(NULL),
                                          APP_LOAD_STACK, "phoneui-app", NULL);
        if (job->loader == NULL)
            ret = -ENOMEM;
    }
    if (ret != 0)
    {
        Dmod_SnPrintf(message, size, "%s: cannot start (%d)", app->name, ret);
        app_close(ui);
        app_job_free(job);
        goto_page(ui, PAGE_APPS);
        return;
    }

    job->next = ui->jobs;
    ui->jobs = job;
    ui->app = job;
}

static bool launch_by_name(ui_t ui, const char* name, bool with_open, uint32_t open)
{
    refresh_apps(ui);
    const int index = app_index(ui, name);
    if (index < 0)
        return false;
    char message[VALUE_MAX_LEN] = "";
    app_launch(ui, index, with_open, open, message, sizeof(message));
    if (message[0] != '\0')
        toast(ui, message);
    return true;
}

bool ui_launch(ui_t ui, const char* name)
{
    return launch_by_name(ui, name, false, 0);
}

static void open_shortcut_menu(ui_t ui, int slot)
{
    if (!ui->shortcuts_view || ui->page != PAGE_APPS || ui->overlay ||
        ui->shortcut_picker_slot != 0 || ui->pending_shortcut[0] != '\0' ||
        slot < 0 || (unsigned)slot >= ui->app_slot_count)
        return;

    const char* name = ui->apps[ui->app_slots[slot]].name;
    Dmod_SnPrintf(ui->pending_shortcut, sizeof(ui->pending_shortcut), "%s", name);
    ui->typing = false;
    kbd_close(ui);
    show_typed(ui);
    set_text(&ui->cache, "dock.app", ui->pending_shortcut);
    set_int(&ui->cache, "dock.menu", 1);
}

static bool assign_shortcut(ui_t ui, unsigned slot, const char* app)
{
    shortcuts_t updated = ui->shortcuts;
    for (unsigned i = 0; i < DOCK_SLOTS; i++)
    {
        if (strcmp(updated.app[i], app) == 0)
            memset(updated.app[i], 0, sizeof(updated.app[i]));
    }
    memset(updated.app[slot], 0, sizeof(updated.app[slot]));
    Dmod_SnPrintf(updated.app[slot], sizeof(updated.app[slot]), "%s", app);
    if (memcmp(&updated, &ui->shortcuts, sizeof(updated)) != 0 && !save_shortcuts(&updated))
    {
        toast(ui, "Nie udało się zapisać skrótu");
        return false;
    }
    ui->shortcuts = updated;
    show_shortcuts(ui);
    toast(ui, "Przypięto do pulpitu");
    return true;
}

void ui_handle(ui_t ui, const libdmview_event_t* ev)
{
    char message[VALUE_MAX_LEN] = "";
    const char* name = ev->name;
    int value = (int)ev->value;

    if (strcmp(name, "page") == 0)
    {
        close_shortcut_menu(ui);
        if (value != PAGE_APPS)
            set_shortcut_picker(ui, 0);
        if (value != PAGE_APP)
            app_close(ui);
        ui->page = value;
        ui->typing = false;                                         /* the field is deselected with the page, and empty */
        ui->typed[0] = '\0';
        show_typed(ui);
        rent_update_visible(ui);
        ui_show_all(ui);                                           /* a page opens: what it shows is up to date */
    }
    else if (strcmp(name, "overlay") == 0)
    {
        ui->overlay = value != 0;
        rent_update_visible(ui);
        if (ui->overlay)
        {
            close_shortcut_menu(ui);
            show_quick(ui);
        }
    }
    else if (strcmp(name, "dock.context") == 0)
        open_shortcut_menu(ui, value);
    else if (strcmp(name, "dock.pin") == 0)
    {
        if (ui->pending_shortcut[0] != '\0' && value >= 0 && (unsigned)value < DOCK_SLOTS &&
            assign_shortcut(ui, (unsigned)value, ui->pending_shortcut))
            close_shortcut_menu(ui);
    }
    else if (strcmp(name, "dock.cancel") == 0)
        close_shortcut_menu(ui);
    else if (strcmp(name, "launch") == 0)
    {
        /* The touch that opened the menu can still send a click when lifted. */
        if (ui->page != PAGE_APPS || ui->overlay || ui->pending_shortcut[0] != '\0')
            return;
        const int index = value >= 0 && (unsigned)value < ui->app_slot_count ? (int)ui->app_slots[value] : -1;
        if (ui->shortcut_picker_slot != 0)
        {
            if (index >= 0 && assign_shortcut(ui, ui->shortcut_picker_slot - 1U, ui->apps[index].name))
                goto_page(ui, PAGE_HOME);
        }
        else
        {
            DMOD_LOG_INFO("phoneui: launch %d\n", value);
            app_launch(ui, index, false, 0, message, sizeof(message));
        }
    }
    else if (strcmp(name, "rent.closed") == 0)
    {
        /* Its application ended by itself: the rent is of no use, the user is back at the applications */
        if (ui->rent != 0 && (uint32_t)value == ui->rent)
        {
            if (ui->app_presented)
            {
                app_close(ui);
                if (ui->page == PAGE_APP)
                    goto_page(ui, PAGE_APPS);
            }
            else
                app_error(ui, "Application closed before its first frame");
        }
        else if (ui->kbd_rent != 0 && (uint32_t)value == ui->kbd_rent)
            kbd_close(ui);                                          /* the keyboard ended by itself: the application has its area back */
    }
    else if (strcmp(name, "rent.presented") == 0)
    {
        if (ui->rent != 0 && (uint32_t)value == ui->rent)
        {
            ui->app_presented = true;
            (void)libdmview_rent_set_focus(ui->rent, true);
        }
    }
    else if (strncmp(name, "rent.text.", 10) == 0)
    {
        /* The application of the rent wants the keyboard, or is done with it (only the one that runs is heard) */
        if (ui->rent != 0 && (uint32_t)value == ui->rent)
        {
            if (strcmp(name + 10, "on") == 0)
                kbd_open(ui);
            else
                kbd_close(ui);
        }
    }
    else if (strcmp(name, "rent.open") == 0)
    {
        if (ui->kbd_rent != 0 && (uint32_t)value == ui->kbd_rent)
        {
            ui->kbd_ready = true;
            rent_update_visible(ui);
        }
    }
    else if (strcmp(name, "dock") == 0)
    {
        if (ui->shortcuts_view && ui->page == PAGE_HOME && !ui->overlay &&
            value >= 0 && (unsigned)value < DOCK_SLOTS)
        {
            const char* app = ui->shortcuts.app[value];
            if (app[0] == '\0')
            {
                set_shortcut_picker(ui, (unsigned)value + 1U);
                goto_page(ui, PAGE_APPS);
            }
            else if (!launch_by_name(ui, app, false, 0))
                toast(ui, "Aplikacja jest niedostępna");
        }
    }
    else if (strcmp(name, "inbox.tab") == 0)
    {
        ui->inbox_tab = value;
        show_inbox(ui);
    }
    else if (strcmp(name, "thread") == 0)
    {
        ui->thread_tab = ui->inbox_tab;
        ui->thread_row = value;
        show_thread(ui);
    }
    else if (strcmp(name, "quick") == 0)
    {
        phoneui_backend_quick_toggle(ui->backend, value, message, sizeof(message));
        show_quick(ui);
        ui_show_status(ui);
    }
    else if (strcmp(name, "level") == 0)
    {
        phoneui_backend_quick_level(ui->backend, value, message, sizeof(message));
        show_quick(ui);
    }
    else if (strcmp(name, "store.tab") == 0)
    {
        ui->store_tab = value;
        show_store(ui);
    }
    else if (strcmp(name, "store.action") == 0)
    {
        phoneui_backend_store_action(ui->backend, ui->store_tab, value, message, sizeof(message));
        show_store(ui);
    }
    else if (strcmp(name, "notification") == 0)
    {
        /* a tap on a notification opens the application it is from (the source is the name of its module), when there is one */
        char source[PHONEUI_TEXT];
        uint32_t channel = 0;
        if (phoneui_backend_notification_source(ui->backend, value, source, sizeof(source), &channel))
            (void)launch_by_name(ui, source, true, channel);
    }
    else if (strcmp(name, "apps.filter") == 0 || strcmp(name, "mods") == 0)
        ;                                                       /* nothing to do yet */
    else if (ui->pending_shortcut[0] != '\0' &&
             (strcmp(name, "key") == 0 || strcmp(name, "char") == 0 || strcmp(name, "search") == 0))
    {
        if (strcmp(name, "key") == 0 && value == (int)KEY_ESCAPE)
            close_shortcut_menu(ui);
    }
    else if (strcmp(name, "search") == 0)
    {
        if (!ui->overlay && (ui->page == PAGE_HOME || ui->page == PAGE_APPS))
        {
            ui->typing = true;
            show_typed(ui);
            if (ui->page == PAGE_APPS)
                kbd_open(ui);
        }
    }
    else if (strcmp(name, "char") == 0)
    {
        if (!ui->overlay && (ui->typing || ui->page == PAGE_APPS))
        {
            /* On a keyboard-equipped device, typing in the drawer starts a search. */
            ui->typing = true;
            type_char(ui, (uint32_t)ev->value);
        }
    }
    else if (strcmp(name, "key") == 0)
    {
        if (!ui->overlay && (ui->typing || (ui->page == PAGE_APPS && ui->typed[0] != '\0')))
            type_key(ui, value, message, sizeof(message));
        else if (value == (int)KEY_ESCAPE && ui->shortcut_picker_slot != 0)
            goto_page(ui, PAGE_HOME);
        else if (value == (int)KEY_ESCAPE && ui->page == PAGE_APP)
        {
            app_close(ui);                                          /* Escape leaves the application */
            goto_page(ui, PAGE_APPS);
        }
    }
    else
        phoneui_backend_request(ui->backend, name, message, sizeof(message));
    if (message[0] != '\0')
        toast(ui, message);
}

ui_t ui_new(uint32_t claim, phoneui_backend_t backend, const ui_keyboard_t* keyboard)
{
    ui_t ui = Dmod_Malloc(sizeof(*ui));
    if (ui == NULL)
        return NULL;
    memset(ui, 0, sizeof(*ui));
    ui->cache.claim = claim;
    ui->backend = backend;
    if (keyboard != NULL)
        ui->keyboard = *keyboard;
    int32_t count;
    ui->notification_panel = libdmview_prop_get_int(claim, "n.count", &count) == 0;
    ui->startup_view = libdmview_prop_get_int(claim, "splash.on", &count) == 0;
    ui->shortcuts_view = libdmview_prop_get_int(claim, "dock.menu", &count) == 0;
    ui->shortcut_picker_view = libdmview_prop_get_int(claim, "dock.pick", &count) == 0;
    if (ui->shortcuts_view)
        load_shortcuts(&ui->shortcuts);
    int32_t slots = 0;
    (void)libdmview_prop_get_int(claim, "apps.slots", &slots);
    ui->app_slot_limit = slots > 0 && slots <= (int32_t)PHONEUI_APPS ? (unsigned)slots : PHONEUI_APPS;
    return ui;
}

uint32_t ui_failures(ui_t ui)
{
    return ui->cache.failed;
}

void ui_free(ui_t ui)
{
    if (ui == NULL)
        return;
    app_close(ui);
    while (ui->jobs != NULL)
    {
        app_job_t* job = ui->jobs;
        ui->jobs = job->next;
        if (job->loader != NULL)
            app_join_loader(job);
        dmosi_process_t process = app_process(job);
        if (process != NULL && dmosi_process_wait(process, 500) != 0)
            (void)dmosi_process_kill(process, -ECANCELED);
        app_job_free(job);
    }
    Dmod_Free(ui);
}
