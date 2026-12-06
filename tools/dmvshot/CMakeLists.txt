# dmvshot - the interface drawn on a PC (host only): the real view, src/ui.c and the stub backend (see main.c)
set(DMOD_MODULE_NAME        dmvshot)
set(DMOD_AUTHOR_NAME        "Patryk Kubiak")
set(DMOD_STACK_SIZE         8192)
set(DMOD_PRIORITY           0)
set(DMOD_DMR_PATH           ${CMAKE_CURRENT_SOURCE_DIR}/dmvshot.dmr)
set(DMOD_MAL_IMPLS          )

dmod_add_executable(${DMOD_MODULE_NAME} ${DMOD_MODULE_VERSION}
    main.c
    ../../src/ui.c
    ../../src/backend_stub.c
    ../../src/battery_line.c
    ../../src/clock_line.c
    ../../src/notes.c
)
target_include_directories(${DMOD_MODULE_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)

dmod_link_modules(${DMOD_MODULE_NAME}
    dmdrvi@>=2.15
    dmutc
    dmosi
    dmnotify
    libdmview@>=0.27
)

# The tour of the pages with the real view and the stub backend (ctest): every touch opens what it should, and every property the application
# sets exists in the view. The applications are the three icons of tests/icons; they cannot be started on a PC, so a touch on one goes to its
# page and back to the applications. The pictures go to the build directory (dmvshot-tour/).
find_program(DMF_GET_EXECUTABLE dmf-get HINTS ${DMOD_TOOLS_BIN_DIR} PATHS ENV PATH)
find_program(DMOD_LOADER_EXECUTABLE dmod_loader HINTS ${DMOD_TOOLS_BIN_DIR} PATHS ENV PATH)
# The tour is the touches of a screen that implements the contract of src/ui.c, at the places of its layout: only those screens take it
# (480x800, the ChocoPhone page, is not wired to the contract yet - it is converted and drawn, not toured).
set(PHONEUI_TOUR_SCREENS epaper-240x320 CACHE STRING "Screens the tour of dmvshot runs on (their layout is the one of the touches)")
if(DMF_GET_EXECUTABLE AND DMOD_LOADER_EXECUTABLE)
    foreach(SCREEN IN LISTS PHONEUI_TOUR_SCREENS)
        if(NOT SCREEN IN_LIST PHONEUI_SCREENS)
            continue()
        endif()
        add_test(
            NAME dmvshot_tour_${SCREEN}
            COMMAND ${CMAKE_COMMAND} -E env DMOD_DMF_DIR=${DMOD_DMF_DIR} PHONEUI_ICONS=${CMAKE_CURRENT_SOURCE_DIR}/../../tests/icons
                bash -c "${DMF_GET_EXECUTABLE} install -d ${DMOD_DMF_DIR}/dmvshot-local.dmd -y && mkdir -p ${CMAKE_BINARY_DIR}/dmvshot-tour/${SCREEN} && ${DMOD_LOADER_EXECUTABLE} ${DMOD_DMF_DIR}/dmvshot.dmf --args ${CMAKE_BINARY_DIR}/views/${SCREEN}/phoneui.dmv ${CMAKE_BINARY_DIR}/dmvshot-tour/${SCREEN} shot:home emit:char:88 click:120,235 expect:search emit:char:72 emit:char:105 emit:char:261 emit:char:35 emit:char:49 emit:char:40 emit:char:63 shot:typed emit:key:42 shot:erased emit:key:41 click:200,307 expect:page:1 wait:600 shot:apps key:5,66 'prop:search.text=B|' prop:a0.name=beta prop:a0.on=1 prop:a1.on=0 key:42 'prop:search.text=|' prop:a0.name=alpha prop:a1.on=1 click:120,35 expect:search key:10,103 key:40 prop:search.text=g prop:a0.name=gamma prop:a1.on=0 click:30,80 wait:600 prop:splash.on=0 shot:apps-launch-failed click:120,307 expect:page:0 wait:3000 click:201,43 expect:page:2 shot:inbox click:120,96 expect:page:3 shot:chat click:40,307 expect:page:2 click:20,9 expect:page:4 click:20,100 expect:quick:0 shot:quick click:160,307 expect:page:8 prop:recents.count=0 shot:empty-recents click:120,307 click:120,235 expect:search"
        )
    endforeach()
endif()

# Pin filtered results from the long-touch menu and an empty dock slot, then load them in a new PhoneUI instance.
if(DMF_GET_EXECUTABLE AND DMOD_LOADER_EXECUTABLE AND "epaper-240x320" IN_LIST PHONEUI_SCREENS)
    set(SHORTCUTS_TEST_DIR "${CMAKE_BINARY_DIR}/dmvshot-shortcuts")
    set(SHORTCUTS_TEST_VIEW "${CMAKE_BINARY_DIR}/views/epaper-240x320/phoneui.dmv")
    set(SHORTCUTS_TEST_RUN "${DMOD_LOADER_EXECUTABLE} ${DMOD_DMF_DIR}/dmvshot.dmf --args ${SHORTCUTS_TEST_VIEW} ${SHORTCUTS_TEST_DIR}")
    add_test(
        NAME dmvshot_home_shortcuts
        COMMAND ${CMAKE_COMMAND} -E env DMOD_DMF_DIR=${DMOD_DMF_DIR} PHONEUI_ICONS=${CMAKE_CURRENT_SOURCE_DIR}/../../tests/icons
            PHONEUI_SHORTCUTS=${SHORTCUTS_TEST_DIR}/shortcuts
            bash -c "${DMF_GET_EXECUTABLE} install -d ${DMOD_DMF_DIR}/dmvshot-local.dmd -y && mkdir -p ${SHORTCUTS_TEST_DIR} && rm -f ${SHORTCUTS_TEST_DIR}/shortcuts && ${SHORTCUTS_TEST_RUN} click:200,307 expect:page:1 prop:dock.pick=0 key:5,66 prop:a0.name=beta press:30,80 wait:800 release expect:dock.context:0 prop:dock.menu=1 prop:dock.app=beta click:4,30 expect:dock.cancel:0 prop:dock.menu=0 prop:d0.on=0 press:30,80 wait:800 release click:85,116 expect:dock.pin:0 prop:dock.menu=0 prop:d0.name=beta && ${SHORTCUTS_TEST_RUN} prop:d0.name=beta prop:d0.on=1 click:76,261 expect:page:1 prop:dock.pick=2 click:120,307 expect:page:0 prop:dock.pick=0 prop:d1.on=0 click:76,261 expect:page:1 prop:dock.pick=2 key:10,103 prop:a0.name=gamma click:30,80 expect:page:0 prop:dock.pick=0 prop:d1.name=gamma prop:splash.name=Application && ${SHORTCUTS_TEST_RUN} prop:d1.name=gamma click:76,261 expect:page:1 prop:splash.name=gamma"
    )
endif()
