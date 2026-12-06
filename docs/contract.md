# The contract between the view and the application

A view (`screens/<screen>/index.html`) and the application (`src/ui.c`) talk through the channel of the claim (`dmod.prop` / `dmod.get` /
`dmod.onchange` / `dmod.emit` in the page, `libdmview_prop_set_*` / `libdmview_wait_event` in the application). **Every screen has the same
properties and emits the same events** - what a screen does not show it ignores. The names are the contract; the application is written
against them once.

Only a change is sent (the application remembers what it set): on an e-paper every change of a property is a redraw, so a refresh.
Texts are at most 48 bytes (a property holds 64).

## Properties set by the application

| Property | Type | The view shows |
|----------|------|----------------|
| `clock` | text `"09:41"` | the status bar and the big clock of the home screen |
| `date` | text | the date under the clock |
| `home.line` | text | the line under the date (the mesh, the GPS) |
| `search.text`, `search.on` | text, 0/1 | query (with a cursor while editing) and whether the home or apps search field shows it instead of the hint |
| `battery` | -1 or 0..100 | the percentage on the status bar. -1 means unavailable |
| `charging` | 0/1 | the battery gauge reports charging |
| `externalPower` | 0/1 | the service is configured to run on external power without a battery |
| `signal` | 0..4 | the bars of the cellular network |
| `wifi`, `bt`, `gps`, `lora` | 0/1 | the indicator is shown (`wifi`: connected to a network) |
| `toast` | text | a line at the bottom for a moment. The text must change for the view to see it (the application alternates a trailing space) |
| `n<0..2>.kind` | 0 none, 1 sms, 2 mesh, 3 call, 4 chat | a row of the home screen's notifications (the newest three of dmnotify) and its icon (set last: the row appears with its texts) |
| `n<i>.title`, `.text`, `.time` | text | its texts |
| `n<i>.badge` | int | unread messages, 0: no badge |
| `n.count` | int | number of active notifications in the Elecrow panel |
| `ln<i>.kind`, `.title`, `.text` | int, text, text | lock-screen rows with fields allowed by notification privacy |
| `m<0..4>.kind` | as above | a row of the inbox and the tag (SMS, MESH, CALL, CHAT); 0: no row |
| `m<i>.initial`, `.title`, `.text`, `.time` | text | the avatar's letter and the texts |
| `m<i>.badge` | int | unread messages: the number, the row's avatar and name inverted / bold |
| `chat.title`, `chat.sub`, `chat.ini`, `chat.stamp`, `chat.state` | text | the header of the open conversation, the time line and the delivery of the last own message |
| `c<0..3>.side` | 0 none, 1 the other party, 2 own | a bubble of the conversation |
| `c<i>.l1`, `c<i>.l2` | text | its two lines (the application wraps) |
| `a<0..23>.on` | 0/1 | a cell of the grid of applications is shown (set last: the cell appears with its name and icon) |
| `a<i>.name` | text | its label: the module's name |
| `a<i>.icon` | text | its icon: the path of the icon without `.dmvi` (`/eviews/icons/hello`). The view draws the packaged icon at its native size through `data-dmod-src` (59 × 59 on the colour view, 48 × 48 in the e-paper grid) |
| `goto` | int | the application moves the view to a page: the value modulo 16 is the page, the rest counts (so that the same page can be asked for again) |
| `dock.pick` | 0 or 1..4 | the app drawer is browsing normally (0) or choosing an app for that dock position |
| `dock.menu` | 0/1 | the slot picker for a home shortcut is open |
| `dock.app` | text | the application being pinned |
| `d<0..3>.on`, `.name`, `.icon` | 0/1, text, text | whether a slot is assigned, its module name, and its icon path without the extension |
| `recents.count` | 0..3 | number of open sessions |
| `r<0..2>.id`, `.name`, `.icon` | int, text, text | open sessions, most recently used first. The rent ID identifies the session, 0 hides the card |
| `splash.on` | 0/1 | launcher fallback on the app page, cleared by dmview during the first application frame |
| `splash.name`, `splash.icon` | text | app name and launcher icon path for the fallback |
| `app.x`, `app.y`, `app.w`, `app.h` | int | the area of page 6 (an application) in the view's coordinates: the rent of the screen an application gets. The view declares it (the default of the property); the application reads it when it launches one (without, the e-paper's 0,19,240x275) |
| `apps.slots` | int | number of app cells in this view (default 24) |
| `search.keyboard` | 0/1 | the app drawer can shorten its scrollable results area while an on-screen keyboard is visible |
| `kbd.h` | int | the height of the strip of the on-screen keyboard at the bottom of the application's area (default 300). When the application of the rent asks for text (`libdmview_rent_request_text()`, event `rent.text.on`) its rent gets smaller by this much and the strip is rented to the configured keyboard module; `rent.text.off` (or the end of the application) gives the area back |
| `q0` .. `q8` | 0/1 | the quick settings tiles, in the order Wi-Fi radio enabled, 4G, Bluetooth, LoRa, GPS, airplane, backlight, vibrate, DND |
| `q.level` | -1 or 0..10 | backlight level reported by the display. -1 means unavailable |
| `q.battery` | text | the power status in quick settings |
| `store.kicker`, `store.title`, `store.text` | text | the banner of the store |
| `s<0..2>.kind` | 0/1 | a row of the store |
| `s<i>.title`, `.sub`, `.button` | text | its texts; the button says GET, OPEN or UPDATE |

## Events emitted by the view

| Event | Value | When |
|-------|-------|------|
| `page` | 0 home, 1 apps, 2 inbox, 3 chat, 4 quick settings, 5 store, 6 an application, 8 open apps | a page opened. Leaving page 6 hides the app view and retains the process |
| `overlay` | 1: the shade or the lock screen was opened over the page, 0: nothing is over it now | an application in a rent is put aside while something is over the page (the rent is hidden: not drawn, no input, no timers) and comes back when nothing is. A rent has no place below what the owner draws: it is not a window |
| `launch` | the cell of the grid (0..23, the order of `a<i>`) | an application's icon was touched: pin it to the active dock position, or open its session during normal browsing |
| `recent.open` | rent ID | resume the selected session |
| `recent.close` | rent ID | close the session and release its screen rent |
| `dock` | the slot 0..3 | launch a pinned app, or open the app drawer to choose an app for an empty slot |
| `dock.context` | the visible grid cell | open the slot picker for the app held in the drawer |
| `dock.pin` | the slot 0..3 | assign the selected app to the slot |
| `dock.cancel` | 0 | dismiss the slot picker |
| `notification` | the row | a notification of the home screen was touched: the application of its source is started |
| `char` | Unicode | a key that gives a character went down (from libdmview_key): the application writes it in the focused search field; in the apps drawer a physical key can also start a search |
| `key` | USB HID usage | a key that gives none went down: Backspace erases, Escape clears, Enter takes the text (a toast) |
| `mods` | bits | the modifiers changed (shift 1, ctrl 2, alt 4, sym 8, caps 16) - not used yet |
| `inbox.tab` | 0 all, 1 sms, 2 mesh, 3 chats | a tab of the inbox: the application sets the rows of the filtered list |
| `thread` | the row of the filtered list | a conversation was opened (the view opens its page) |
| `compose`, `call`, `send`, `search`, `banner` | 0 | the buttons of that name |
| `quick` | the tile 0..8 | a tile of the quick settings: the application does it and sets `q<i>` (tile 0 switches the Wi-Fi radio; when it cannot, the `toast` says so) |
| `level` | 1..10 | a segment of the backlight bar |
| `store.tab` | 0 featured, 1 apps, 2 updates | a tab of the store: the application sets the rows |
| `store.action` | the row | the button of a row of the store |

## What the view does by itself

Moving between its pages, the look of the tabs and chips, hiding and showing what a property says. Nothing that needs the phone.

The apps search filters launcher module names as text arrives. Visible slots carry the filtered names and icons; `launch` still uses the visible slot number. Backspace removes one UTF-8 character, Enter retains the results and closes editing, and Escape clears the query. A display can use just a physical keyboard, or opt into an additional on-screen module with `--keyboard-module NAME --keyboard-node PATH` in its PhoneUI service. The module receives `--display RENT --node PATH`, claims the strip after initialization, and exits when its claim is released. The display's normal input pipeline sends both sources to the same keyboard focus.


Home shortcuts store module names in `/ext/phoneui-shortcuts` (`PHONEUI_SHORTCUTS` can set another persistent path). A shortcut remains assigned when its application is temporarily unavailable. The launcher resolves the icon and the application through the current app catalog.

PhoneUI retains up to three application sessions. Opening a fourth asks the least recently used session to exit and waits
for it to release its resources. Opening an app by its icon resumes the existing session. A hidden app receives
`rent.visible=0` and keeps running. Its view does not draw, receive input or run view timers. Closing a card releases
the claim and gives the process time to exit before terminating it. Notification links continue to pass `--open` at launch.
