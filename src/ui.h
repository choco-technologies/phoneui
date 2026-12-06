#ifndef PHONEUI_UI_H
#define PHONEUI_UI_H

#include <stdint.h>
#include "libdmview.h"
#include "phoneui_backend.h"

/*
 * The logic of the application between the view and the backend: it sets the view's properties from what the backend says (only a
 * change is sent) and runs the events of the view. The service (phoneui.c) and the preview tool (tools/dmvshot) both use it.
 */

typedef struct ui* ui_t;

/** Optional on-screen keyboard for this display. The strings must outlive the UI. */
typedef struct
{
    const char* module;
    const char* node;
} ui_keyboard_t;

/** @param claim  the claim of the display the view is shown on (libdmview_claim) */
ui_t ui_new(uint32_t claim, phoneui_backend_t backend, const ui_keyboard_t* keyboard);
void ui_free(ui_t ui);
/** Properties the view did not take (it has none of that name): the contract is broken */
uint32_t ui_failures(ui_t ui);

/** Everything the view shows, from the backend */
void ui_show_all(ui_t ui);
/** The status bar and the home screen (the clock moves) */
void ui_show_status(ui_t ui);
/** The notifications of the home screen, when they changed since they were shown */
void ui_show_notifications(ui_t ui);
/** Collect the asynchronous launch and check its first-frame deadline. */
void ui_update_app(ui_t ui);
bool ui_app_starting(ui_t ui);
/** Advance the lifecycle of the on-screen keyboard. */
void ui_update_keyboard(ui_t ui);
/** What the view asked for */
void ui_handle(ui_t ui, const libdmview_event_t* event);

/** Start an application of the list (a module with an icon) as a touch on its cell would. false: there is no such application */
bool ui_launch(ui_t ui, const char* name);

#endif /* PHONEUI_UI_H */
