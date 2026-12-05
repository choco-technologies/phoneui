#include "dmod.h"
#include "dmdrvi_ioctl.h"
#include "phoneui_backend.h"
#include "notes.h"
#include "battery_line.h"
#include "clock_line.h"
#include "dmutc.h"
#include <string.h>
#include <errno.h>

/*
 * The stub backend: made-up data in the shape of the real one. Nothing is done: the quick settings tiles and the backlight keep what
 * they were set to, the store "installs" nothing. Except the Wi-Fi, which is real - its tile and the icon of the status bar are the node of
 * the Wi-Fi driver (wifi_* below) - the battery, when the board has a node of a battery gauge (battery_* below) - and the list of the
 * applications (phoneui_backend_apps). See phoneui_backend.h.
 */

/* A node that is not there (no driver on this board) is looked for again only after a pause: each try is an error in the log.
   *skip counts the polls to let by; the state is polled twice a second, so the pause is a minute. */
#define NODE_PROBE_PAUSE 120u

static void* open_node_polled(const char* path, const char* mode, unsigned* skip)
{
    if (*skip > 0u)
    {
        (*skip)--;
        return NULL;
    }
    void* node = Dmod_FileOpen(path, mode);
    if (node == NULL)
        *skip = NODE_PROBE_PAUSE;
    return node;
}

/* ---- The Wi-Fi: the node of the driver (the interface wlan0: /dev/wlan0, where the `wifi` tool looks for it) ---- */

#define WIFI_NODE       "/dev/wlan0"
#define WIFI_TILE       0                       /* the first tile of the quick settings */

/* The state of the radio; a negative errno when there is no such node (no Wi-Fi driver) or it does not answer */
static int wifi_status(dmdrvi_wifi_status_t* status)
{
    static unsigned skip = 0u;
    void* node = open_node_polled(WIFI_NODE, "r+", &skip);
    if (node == NULL)
        return -ENODEV;
    memset(status, 0, sizeof(*status));
    int ret = Dmod_Ioctl(node, DMDRVI_IOCTL_WIFI_GET_STATUS, status);
    Dmod_FileClose(node);
    return ret;
}

static int wifi_set_enabled(bool enabled)
{
    void* node = Dmod_FileOpen(WIFI_NODE, "r+");
    if (node == NULL)
        return -ENODEV;
    int value = enabled ? 1 : 0;
    int ret = Dmod_Ioctl(node, DMDRVI_IOCTL_WIFI_SET_ENABLED, &value);
    Dmod_FileClose(node);
    return ret;
}

/* ---- The battery: the node of a gauge (the battery interface of dmdrvi). Its name is the section of the board's ini: /dev/battery ---- */

#define BATTERY_NODE    "/dev/battery"          /* PHONEUI_BATTERY names another one */

/* The battery now; a negative errno when there is no such node (the board has no gauge) or it does not answer */
static int battery_status(dmdrvi_battery_status_t* status)
{
    static unsigned skip = 0u;
    const char* path = Dmod_GetEnv("PHONEUI_BATTERY");
    void* node = open_node_polled((path != NULL && path[0] != '\0') ? path : BATTERY_NODE, "r", &skip);
    if (node == NULL)
        return -ENODEV;
    memset(status, 0, sizeof(*status));
    int ret = Dmod_Ioctl(node, DMDRVI_IOCTL_BATTERY_GET_STATUS, status);
    Dmod_FileClose(node);
    return ret;
}

struct phoneui_backend
{
    int32_t  on[PHONEUI_QUICK];
    const char* display_node;
    bool external_power;
    int32_t  installed[PHONEUI_STORE_ROWS * 3];     /* by tab * rows + row */
};

/* The tables hold their texts in the arrays themselves: a table of pointers to texts would need the module's relocations */
typedef struct
{
    int32_t kind;
    char    initial[4];
    char    title[16];
    char    time[12];
    int32_t badge;
    char    sub[20];                                /* the conversation's second line of the header */
    char    last[40];                               /* the preview in the inbox */
} contact_t;

static const contact_t CONTACTS[] = {
    { phoneui_kind_sms,  "A", "Anna K.",  "09:12",     0, "SMS · 4G",       "Będę o 18, zostaw klucze u sąsiada" },
    { phoneui_kind_mesh, "#", "#general", "08:55",     3, "Mesh · 3 nodes", "Marek: kto na szlaku koło schroniska?" },
    { phoneui_kind_call, "T", "Tomek",    "08:30",     0, "Missed call",    "Missed call" },
    { phoneui_kind_sms,  "M", "Mama",     "yesterday", 1, "SMS · 4G",       "Zadzwoń jak będziesz mógł" },
    { phoneui_kind_chat, "P", "Piotr",    "yesterday", 0, "Chat · Wi-Fi",   "trasa.gpx (24 kB)" },
};
#define CONTACTS_COUNT  (sizeof(CONTACTS) / sizeof(CONTACTS[0]))

static void copy(char* to, size_t size, const char* from)
{
    Dmod_SnPrintf(to, size, "%s", from);
}

phoneui_backend_t phoneui_backend_new(const char* display_node, bool external_power)
{
    phoneui_backend_t backend = Dmod_Malloc(sizeof(*backend));
    if (backend == NULL)
        return NULL;
    memset(backend, 0, sizeof(*backend));
    static const int32_t on[PHONEUI_QUICK] = { 1, 1, 0, 1, 1, 0, 1, 1, 0 };
    memcpy(backend->on, on, sizeof(on));
    backend->display_node = display_node;
    backend->external_power = external_power;
    backend->installed[1] = 1;                      /* "Paper Reader" is OPEN */
    return backend;
}

void phoneui_backend_free(phoneui_backend_t backend)
{
    Dmod_Free(backend);
}

/* ---- The clock: the UTC of dmutc (the RTC, set from NTP) in the local time: PHONEUI_UTC_OFFSET (minutes, 60 = CET) and PHONEUI_DST (eu, off) ---- */

static int env_int(const char* name, int fallback)
{
    const char* text = Dmod_GetEnv(name);
    if (text == NULL || text[0] == '\0')
        return fallback;
    bool negative = text[0] == '-';
    int value = 0;
    for (const char* c = text + (negative ? 1 : 0); *c >= '0' && *c <= '9'; c++)
        value = value * 10 + (*c - '0');
    return negative ? -value : value;
}

static void clock_status(phoneui_status_t* status)
{
    dmutc_time_t now;
    if (dmutc_get(&now) != 0)
    {
        /* No RTC or its time is not set (yet: the network is not up) */
        copy(status->clock, sizeof(status->clock), "--:--");
        copy(status->date, sizeof(status->date), "Time not set");
        return;
    }
    const char* dst = Dmod_GetEnv("PHONEUI_DST");
    bool eu = dst == NULL || dst[0] == '\0' || dst[0] == 'e' || dst[0] == 'E';
    phoneui_clock_text(now.seconds, env_int("PHONEUI_UTC_OFFSET", 60), eu, status->clock, sizeof(status->clock), status->date, sizeof(status->date));
}

static void power_status(phoneui_backend_t backend, phoneui_status_t* status)
{
    status->battery = -1;
    status->external_power = backend->external_power;
    if (backend->external_power)
    {
        copy(status->battery_line, sizeof(status->battery_line), "External power");
        return;
    }

    dmdrvi_battery_status_t battery;
    if (battery_status(&battery) != 0)
        battery.valid = 0U;

    const bool state_valid = (battery.valid & DMDRVI_BATTERY_VALID_STATE) != 0U;
    const bool absent = state_valid && battery.state == DMDRVI_BATTERY_STATE_NOT_PRESENT;
    if (!absent && (battery.valid & DMDRVI_BATTERY_VALID_PERCENT) != 0U && battery.percent <= 100U)
        status->battery = battery.percent;
    else
        battery.valid &= ~DMDRVI_BATTERY_VALID_PERCENT;
    status->charging = state_valid && battery.state == DMDRVI_BATTERY_STATE_CHARGING;
    phoneui_battery_line(&battery, status->battery_line, sizeof(status->battery_line));
}

void phoneui_backend_status(phoneui_backend_t backend, phoneui_status_t* status)
{
    memset(status, 0, sizeof(*status));
    clock_status(status);
    copy(status->line, sizeof(status->line), "3 mesh nodes  ·  GPS fix");
    power_status(backend, status);
    status->signal = 4;
    dmdrvi_wifi_status_t wifi;
    if (wifi_status(&wifi) == 0)
    {
        status->wifi_enabled = wifi.state != DMDRVI_WIFI_STATE_OFF;
        status->wifi = wifi.state == DMDRVI_WIFI_STATE_CONNECTED;
    }
    status->bt = backend->on[2];
    status->gps = backend->on[4];
    status->lora = backend->on[3];
}

static void contact_row(const contact_t* c, phoneui_row_t* row)
{
    memset(row, 0, sizeof(*row));
    row->kind = c->kind;
    copy(row->initial, sizeof(row->initial), c->initial);
    copy(row->title, sizeof(row->title), c->title);
    copy(row->text, sizeof(row->text), c->last);
    copy(row->time, sizeof(row->time), c->time);
    row->badge = c->badge;
}

size_t phoneui_backend_notifications(phoneui_backend_t backend, phoneui_row_t rows[PHONEUI_NOTIFICATIONS], bool locked)
{
    (void)backend;
    phoneui_status_t now;                               /* the notifications that came since the last look get this time */
    memset(&now, 0, sizeof(now));
    clock_status(&now);
    return phoneui_notes_rows(rows, now.clock, locked);
}

uint32_t phoneui_backend_notifications_serial(phoneui_backend_t backend)
{
    (void)backend;
    return phoneui_notes_serial();
}

bool phoneui_backend_notification_source(phoneui_backend_t backend, int row, char* source, size_t size, uint32_t* channel)
{
    (void)backend;
    return row >= 0 && phoneui_notes_source((unsigned)row, source, size, channel);
}

static bool in_tab(const contact_t* c, int tab)
{
    return tab == 0 || (tab == 1 && c->kind == phoneui_kind_sms) || (tab == 2 && c->kind == phoneui_kind_mesh) ||
           (tab == 3 && c->kind == phoneui_kind_chat);
}

void phoneui_backend_inbox(phoneui_backend_t backend, int tab, phoneui_row_t rows[PHONEUI_THREADS])
{
    (void)backend;
    memset(rows, 0, PHONEUI_THREADS * sizeof(rows[0]));
    unsigned n = 0;
    for (unsigned i = 0; i < CONTACTS_COUNT && n < PHONEUI_THREADS; i++)
    {
        if (in_tab(&CONTACTS[i], tab))
            contact_row(&CONTACTS[i], &rows[n++]);
    }
}

static const contact_t* contact_at(int tab, int row)
{
    int n = 0;
    for (unsigned i = 0; i < CONTACTS_COUNT; i++)
    {
        if (in_tab(&CONTACTS[i], tab) && n++ == row)
            return &CONTACTS[i];
    }
    return NULL;
}

static void bubble(phoneui_bubble_t* b, int side, const char* l1, const char* l2)
{
    b->side = side;
    copy(b->line1, sizeof(b->line1), l1);
    copy(b->line2, sizeof(b->line2), l2);
}

void phoneui_backend_thread(phoneui_backend_t backend, int tab, int row, phoneui_thread_t* thread)
{
    (void)backend;
    const contact_t* c = contact_at(tab, row);
    memset(thread, 0, sizeof(*thread));
    if (c == NULL)
        return;
    copy(thread->title, sizeof(thread->title), c->title);
    copy(thread->sub, sizeof(thread->sub), c->sub);
    copy(thread->initial, sizeof(thread->initial), c->initial);
    copy(thread->stamp, sizeof(thread->stamp), "Today 09:05");
    copy(thread->state, sizeof(thread->state), "✓ 09:12");
    bubble(&thread->bubbles[0], 1, "Hej, jesteś już w drodze?", "");
    bubble(&thread->bubbles[1], 2, "Tak, będę na miejscu", "za 20 min");
    bubble(&thread->bubbles[2], 1, "Super. Zostawić klucze", "u sąsiada?");
    bubble(&thread->bubbles[3], 2, "Tak, proszę. Dzięki!", "");
}

/* The app receives the node of the display it owns from the device rule. */
static int brightness_ioctl(phoneui_backend_t backend, int command, uint8_t* brightness)
{
    if (backend->display_node == NULL)
        return -ENODEV;
    void* display = Dmod_FileOpen(backend->display_node, command == DMDRVI_IOCTL_GFX_GET_BRIGHTNESS ? "r" : "r+");
    if (display == NULL)
        return -ENODEV;
    int ret = Dmod_Ioctl(display, command, brightness);
    Dmod_FileClose(display);
    return ret;
}

void phoneui_backend_quick(phoneui_backend_t backend, phoneui_quick_t* quick)
{
    memcpy(quick->on, backend->on, sizeof(quick->on));
    dmdrvi_wifi_status_t wifi;
    quick->on[WIFI_TILE] = (wifi_status(&wifi) == 0 && wifi.state != DMDRVI_WIFI_STATE_OFF) ? 1 : 0;
    uint8_t brightness;
    int ret = brightness_ioctl(backend, DMDRVI_IOCTL_GFX_GET_BRIGHTNESS, &brightness);
    quick->level = ret == 0 ? (int32_t)((brightness * PHONEUI_LEVELS + UINT8_MAX / 2u) / UINT8_MAX) : -1;
}

void phoneui_backend_quick_toggle(phoneui_backend_t backend, int tile, char* message, size_t size)
{
    if (tile < 0 || tile >= (int)PHONEUI_QUICK)
        return;
    if (tile == WIFI_TILE)
    {
        dmdrvi_wifi_status_t wifi;
        int ret = wifi_status(&wifi);
        if (ret == 0)
            ret = wifi_set_enabled(wifi.state == DMDRVI_WIFI_STATE_OFF);        /* off: on, anything else: off */
        if (ret == -ENODEV)
            copy(message, size, "Wi-Fi: not available");
        else if (ret == -EBUSY)
            copy(message, size, "Wi-Fi: starting, try again");
        else if (ret != 0)
            Dmod_SnPrintf(message, size, "Wi-Fi: cannot switch (%d)", ret);
        return;
    }
    backend->on[tile] = !backend->on[tile];
}

void phoneui_backend_quick_level(phoneui_backend_t backend, int level, char* message, size_t size)
{
    if (level < 1 || level > (int)PHONEUI_LEVELS)
        return;
    uint8_t brightness = (uint8_t)((level * UINT8_MAX + PHONEUI_LEVELS / 2u) / PHONEUI_LEVELS);
    int ret = brightness_ioctl(backend, DMDRVI_IOCTL_GFX_SET_BRIGHTNESS, &brightness);
    if (ret == -ENODEV || ret == -ENOTSUP || ret == -ENOTTY)
        copy(message, size, "Brightness unavailable");
    else if (ret != 0)
        Dmod_SnPrintf(message, size, "Cannot change brightness (%d)", ret);
}

void phoneui_backend_store(phoneui_backend_t backend, int tab, phoneui_store_t* store)
{
    static const struct { char title[16]; char sub[32]; } ITEMS[3][3] = {
        { { "Mailbox", "IMAP, offline queue · 84 kB" }, { "Paper Reader", "EPUB, TXT · 212 kB" }, { "Journal", "Markdown notes · 66 kB" } },
        { { "Terminal+", "Tabs, scrollback · 48 kB" }, { "Chess", "Offline, engine · 120 kB" }, { "Weather", "Forecast over 4G · 38 kB" } },
        { { "Journal", "Markdown notes · 66 kB" }, { "", "" }, { "", "" } },
    };
    memset(store, 0, sizeof(*store));
    tab = tab < 0 ? 0 : tab > 2 ? 2 : tab;
    copy(store->kicker, sizeof(store->kicker), "FEATURED");
    copy(store->title, sizeof(store->title), "LoRa Mesh Maps");
    copy(store->text, sizeof(store->text), "Offline maps shared over the mesh");
    for (unsigned i = 0; i < PHONEUI_STORE_ROWS; i++)
    {
        if (ITEMS[tab][i].title[0] == '\0')
            continue;
        store->rows[i].kind = 1;
        copy(store->rows[i].title, sizeof(store->rows[i].title), ITEMS[tab][i].title);
        copy(store->rows[i].sub, sizeof(store->rows[i].sub), ITEMS[tab][i].sub);
        copy(store->rows[i].button, sizeof(store->rows[i].button),
             tab == 2 ? "UPDATE" : backend->installed[tab * PHONEUI_STORE_ROWS + i] ? "OPEN" : "GET");
    }
}

void phoneui_backend_store_action(phoneui_backend_t backend, int tab, int row, char* message, size_t size)
{
    if (tab < 0 || tab > 2 || row < 0 || row >= (int)PHONEUI_STORE_ROWS)
        return;
    int32_t* installed = &backend->installed[tab * PHONEUI_STORE_ROWS + row];
    copy(message, size, *installed ? "Opening: not available yet" : "Installed (a stub: nothing was)");
    *installed = 1;
}

/* ---- The applications: the icons ---- */

#define ICONS_DIR       "/eviews/icons"             /* dmod-boot: the icons of the flash modules (dmf-get --icons-dir) */
#define EXT_ICONS_DIR   "/ext/icons"                /* the icons of the modules on the external flash */
#define MEDIA_DIR       "/mnt"                      /* the root of volumes mounted by automount */
#define ICON_SUFFIX     ".dmvi"

/* The icons of one directory, added to the list (by name) */
static size_t scan_icons(const char* dir, phoneui_app_t apps[PHONEUI_APPS], size_t count)
{
    size_t dir_length = strlen(dir);
    while (dir_length > 1 && dir[dir_length - 1U] == '/')
        dir_length--;

    /* The directory without the slashes at its end (Dmod's printf has no "%.*s") */
    char base[PHONEUI_ICON_PATH];
    if (dir_length >= sizeof(base))
        return count;
    memcpy(base, dir, dir_length);
    base[dir_length] = '\0';

    void* handle = Dmod_OpenDir(dir);
    if (handle == NULL)
        return count;
    const size_t suffix = sizeof(ICON_SUFFIX) - 1U;
    const char* entry;
    while ((entry = Dmod_ReadDir(handle)) != NULL)
    {
        size_t length = strlen(entry);
        /* An icon is <module>.dmvi: a directory (the variants are in subdirectories) and anything else is not */
        if (length <= suffix || strcmp(entry + length - suffix, ICON_SUFFIX) != 0 || length - suffix >= PHONEUI_TEXT ||
            dir_length + 1U + length - suffix >= PHONEUI_ICON_PATH)
            continue;
        char name[PHONEUI_TEXT];
        memcpy(name, entry, length - suffix);
        name[length - suffix] = '\0';

        /* By name: inserted where it belongs */
        size_t at = 0;
        while (at < count && strcmp(apps[at].name, name) < 0)
            at++;
        if (at < count && strcmp(apps[at].name, name) == 0)
            continue;
        if (count == PHONEUI_APPS && at == count)
            continue;                                       /* (past the last of the 24 that fit) */
        size_t last = (count == PHONEUI_APPS) ? count - 1U : count;
        for (size_t i = last; i > at; i--)
            apps[i] = apps[i - 1U];
        memset(&apps[at], 0, sizeof(apps[at]));
        copy(apps[at].name, sizeof(apps[at].name), name);
        Dmod_SnPrintf(apps[at].icon, sizeof(apps[at].icon), "%s/%s", base, name);
        if (count < PHONEUI_APPS)
            count++;
    }
    Dmod_CloseDir(handle);
    return count;
}

size_t phoneui_backend_apps(phoneui_backend_t backend, phoneui_app_t apps[PHONEUI_APPS])
{
    (void)backend;
    const char* dir = Dmod_GetEnv("PHONEUI_ICONS");
    if (dir != NULL && dir[0] != '\0')
        return scan_icons(dir, apps, 0);
    size_t count = scan_icons(EXT_ICONS_DIR, apps, scan_icons(ICONS_DIR, apps, 0));
    void* media = Dmod_OpenDir(MEDIA_DIR);
    if (media == NULL)
        return count;
    const char* entry;
    while ((entry = Dmod_ReadDir(media)) != NULL)
    {
        if (strcmp(entry, ".") == 0 || strcmp(entry, "..") == 0)
            continue;
        char icons[PHONEUI_ICON_PATH];
        int length = Dmod_SnPrintf(icons, sizeof(icons), "%s/%s/icons", MEDIA_DIR, entry);
        if (length > 0 && (size_t)length < sizeof(icons))
            count = scan_icons(icons, apps, count);
    }
    Dmod_CloseDir(media);
    return count;
}

void phoneui_backend_request(phoneui_backend_t backend, const char* what, char* message, size_t size)
{
    (void)backend;
    if (strcmp(what, "search") == 0)
        copy(message, size, "Search: the keyboard comes next");
    else if (strcmp(what, "compose") == 0)
        copy(message, size, "New message: not available yet");
    else if (strcmp(what, "call") == 0)
        copy(message, size, "Call: not available yet");
    else if (strcmp(what, "send") == 0)
        copy(message, size, "Send: the keyboard comes next");
    else
        Dmod_SnPrintf(message, size, "%s: not available yet", what);
}
