#include "dmod.h"
#include "dmosi.h"
#include "libdmview.h"
#include "libsystemd.h"
#include "phoneui_backend.h"
#include "ui.h"
#include "notify_sink.h"
#include <string.h>
#include <errno.h>

/**
 * @brief phoneui - the graphical interface of the phone: the application that shows its view and runs what the view asks for.
 *
 * The screens are a view (phoneui_view, one bundle for each kind of display; docs/screens.md): pages, buttons and their looks are in it,
 * and run in libdmview. phoneui claims the display for the view (libdmview_claim()) and talks to it through the channel of the claim:
 * it sets the view's properties - the clock, the battery, the rows of the lists ... (docs/contract.md) - and takes the events - what
 * was touched. What the phone does comes from a backend (phoneui_backend.h): until the functions are there, the stub.
 * The notifications of the home screen are the ones of the system: phoneui subscribes to the node of dmnotify (notify_sink.c).
 *
 * It is started as a service (configs/phoneui.ini): the display is waited for.
 *
 *   phoneui [<view>] [<display>] [--display-node <path>] [--external-power] [--launch <application>] [--keyboard-module <module> --keyboard-node <device>]
 *
 * --launch starts an application of the launcher (a module with an icon) at once, as a touch on its icon would - a phone that is a kiosk of
 * one application, a test of the rent from a shell.
 */

#define DEFAULT_VIEW        "/eviews/phoneui_view/phoneui.dmv"      /* dmod-boot: the views of the flash modules */
#define DISPLAY_WAIT_MS     10000u
#define VIEW_WAIT_MS        10000u
#define WAIT_MS             100u
#define LAUNCH_POLL_MS       50u
#define EVENT_WAIT_MS       500u            /* The clock and the state of the phone are looked at this often */
static bool wait_for(const char* path, dmosi_semaphore_t wakeup, uint32_t timeout_ms)
{
    for (uint32_t waited = 0; !libsystemd_stop_requested(); waited += WAIT_MS)
    {
        if (Dmod_FileAvailable(path))
            return true;
        if (waited >= timeout_ms)
            break;
        (void)dmosi_semaphore_wait(wakeup, 1, (int32_t)WAIT_MS);
    }
    return false;
}

int main(int argc, char* argv[])
{
    const char* positional[2] = { NULL, NULL };
    const char* launch = NULL;
    const char* display_node = NULL;
    bool external_power = false;
    ui_keyboard_t keyboard = { 0 };
    for (int i = 1, n = 0; i < argc; i++)
    {
        if (strcmp(argv[i], "--launch") == 0 && i + 1 < argc)
            launch = argv[++i];
        else if (strcmp(argv[i], "--display-node") == 0 && i + 1 < argc)
            display_node = argv[++i];
        else if (strcmp(argv[i], "--external-power") == 0)
            external_power = true;
        else if (strcmp(argv[i], "--keyboard-module") == 0 && i + 1 < argc)
            keyboard.module = argv[++i];
        else if (strcmp(argv[i], "--keyboard-node") == 0 && i + 1 < argc)
            keyboard.node = argv[++i];
        else if (n < 2)
            positional[n++] = argv[i];
    }
    const char* view = (positional[0] != NULL && positional[0][0] != '\0') ? positional[0] : DEFAULT_VIEW;
    const char* display = (positional[1] != NULL && positional[1][0] != '\0') ? positional[1] : NULL;

    if ((keyboard.module == NULL) != (keyboard.node == NULL))
    {
        DMOD_LOG_ERROR("phoneui: --keyboard-module and --keyboard-node must be set together\n");
        return -EINVAL;
    }

    dmosi_semaphore_t wakeup = dmosi_semaphore_create(0, 1);
    if (wakeup == NULL)
        return -ENOMEM;
    libsystemd_set_stop_semaphore(wakeup);

    if (!wait_for(view, wakeup, VIEW_WAIT_MS))
    {
        DMOD_LOG_ERROR("phoneui: no view %s\n", view);
        Dmod_Printf("Usage: phoneui [<view>] [<display>] [--display-node <path>] [--external-power] [--launch <application>] [--keyboard-module <module> --keyboard-node <device>]\n");
        return -ENOENT;
    }

    uint32_t claim = 0;
    int ret = -ENODEV;
    for (uint32_t waited = 0; !libsystemd_stop_requested(); waited += WAIT_MS)
    {
        ret = libdmview_claim(display, view, &claim);
        if (ret != -ENODEV || waited >= DISPLAY_WAIT_MS)
            break;
        (void)dmosi_semaphore_wait(wakeup, 1, (int32_t)WAIT_MS);
    }
    if (ret != 0)
    {
        DMOD_LOG_ERROR("phoneui: cannot claim %s (%d)\n", display != NULL ? display : "a display", ret);
        return ret;
    }

    phoneui_backend_t backend = phoneui_backend_new(display_node, external_power);
    ui_t ui = ui_new(claim, backend, &keyboard);
    if (backend == NULL || ui == NULL)
    {
        phoneui_backend_free(backend);
        ui_free(ui);
        (void)libdmview_release(claim);
        return -ENOMEM;
    }
    DMOD_LOG_INFO("phoneui: showing %s\n", view);
    ui_show_all(ui);
    if (launch != NULL && !ui_launch(ui, launch))
        DMOD_LOG_ERROR("phoneui: no application %s (a module with an icon)\n", launch);
    while (!libsystemd_stop_requested())
    {
        libdmview_event_t ev;
        const int32_t wait = ui_app_starting(ui) ? LAUNCH_POLL_MS : EVENT_WAIT_MS;
        int got = libdmview_wait_event(claim, &ev, wait);
        if (got == -ENOENT)
            break;                                              /* the claim is gone - the display with it */
        if (got == 0)
            ui_handle(ui, &ev);
        ui_update_app(ui);
        ui_update_keyboard(ui);
        ui_show_status(ui);                                     /* the clock moves */
        (void)phoneui_notify_open();                            /* (the node of the notifications can come after the display) */
        ui_show_notifications(ui);
    }
    phoneui_notify_close();
    ui_free(ui);
    phoneui_backend_free(backend);
    (void)libdmview_release(claim);
    return 0;
}
