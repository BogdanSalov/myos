# Toolkit foundations

The toolkit is layered over the existing GUI protocol and libsys. These APIs
are optional: no second connection, widget tree, renderer, or event thread is
created. Applications retain ownership of the data, window lifecycle and
application-specific commands.

## Commands

Use a borrowed `gui_actions_t` command catalogue (unique nonzero IDs, label,
shortcut, base flags). `gui_actions_items` resolves ID lists into menu tables;
zero represents a separator. `gui_action_invoke` is the common gate for any
control. `gui_action_flags` combines the base and dynamic flags, so a future
toolbar can obtain the same state. State is queried on demand, not broadcast.
`gui_menu_open_state` is an incremental migration path for existing menus and
rechecks disabled commands at activation. The menu bar and catalogue share
the shortcut parser. Text Editor flattens its existing menu descriptors with
`gui_actions_from_menus`, initializes the bar with `gui_actions_menubar_init`
and builds context menus from command IDs instead of duplicating descriptors. The legacy command/menu API remains supported.

## Models and selection

A `gui_model_t` borrows application records. IDs must be unique, nonzero and
stable across reorders. Call `gui_model_reset` after inserts/removes/reorders,
or `gui_model_rows_changed` for data-only updates. Observers are synchronous
on the GUI thread; they may not mutate the model or its observer list.
`gui_table_bind_model` connects a table and optionally a selection. Detaching
the table removes its subscription; explicit unbind is needed before freeing
the model, selection or unattached table. The selection owns its ID vector;
destroy it explicitly. A single selection is used by Music Player. With
multiple selection Ctrl+click toggles, Shift selects a range, Ctrl+A selects
all. The legacy `selected` member remains the current row; copying still copies
that row only. The first implementation uses linear ID lookup; very large
models should gain an indexed ID provider before widespread use.

## Application event loop

Initialize the renderer and widget tree as before, then:

    gui_app_t app;
    gui_app_window_t window = {0};
    gui_app_init(&app);
    if(gui_app_add_window(&app, &window, &widgets, &renderer, draw,
                         on_event, NULL, GUI_APP_AUTO_RESIZE) < 0)
        return -1;
    while(!done) {
        if(gui_app_step(&app, NULL, 0, -1) < 0) break;
    }
    gui_app_remove_window(&window);

The framework submits damage only when the window has a free buffer,
uses the native GUI wait, dispatches resize/layout and widget input, and
routes unconsumed events to the application. Use gui_menubar_attach and
gui_file_dialog_open_auto to avoid manual routing. For timers or worker
events pass borrowed mx_wait_item_t entries to gui_app_step and process
their pending bits afterwards. No thread or timer is created by the loop.
If repaint/resize/IPC fails the error is returned to the caller. Registration
storage must be removed before freeing windows. The application's callback
may unregister a window and destroy it; paint callbacks must not mutate
registrations. The library does not own the process lifetime.

Future work: live action bindings for toolbars and command icons, model
adapters for lists/trees/icon grids, indexed selection lookup, and generic
popup and task progress components.

## Existing clients

Settings uses Switch and the application event loop. File Manager uses Flex for its toolbar; the shared chooser uses Combo for file types. Process Monitor uses draggable Split Views and the application event loop. Music Player uses Tooltip for transport hints, and both media clients use automatic menus/choosers and native-duration waits. Shell and Greeter use Box for groups of power buttons. Terminal and Screenshot retain their specialized canvas paths until the reusable terminal and rectangle-selection widgets exist.
