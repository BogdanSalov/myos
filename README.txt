MyOS appd — basic extensible implementation

Files:
  apps/appd/appd.c       system service implementation
  include/lib/app.h     public wire protocol and client API
  lib/app.c             client-side API (compiled automatically by lib/*.c wildcard)
  integration.patch     two required Makefile/config/init.cfg changes

Integration (from the repository root):
  1. Copy apps/appd/appd.c to apps/appd/appd.c.
  2. Copy include/lib/app.h to include/lib/app.h.
  3. Copy lib/app.c to lib/app.c.
  4. Apply integration.patch to Makefile and config/init.cfg.
  5. Run: make -j$(nproc)
  6. Boot and check: /apps/core/appd should register the service named "app".

The service name is "app". A client obtains its registry handle (usually
mx_startup_handle(0), or the startup registry supplied to the process), then:

  app_client_t client;
  app_connect(registry, &client);
  app_entry_t entries[APP_MAX_APPS];
  uint32_t count;
  app_list(&client, entries, APP_MAX_APPS, &count);
  app_launch(&client, entries[0].id, 0);
  app_disconnect(&client);

Implemented operations:
  LIST, GET, LAUNCH, LIST_RUNNING, TERMINATE, REFRESH.

Declared for forward compatibility but currently return MX_ERR_NOT_SUPPORTED:
  OPEN (MIME associations), SUBSCRIBE (catalog/process events).

Catalog path is /config/applications, matching the current repository's
Makefile comments, desktop files and shell implementation. Application IDs
are the .desktop filenames without the suffix. Only Type=Application entries
with an executable /apps/... Exec path are accepted. Desktop field codes
(%f, %u, etc.) are intentionally rejected for now. Terminal, X-MyOS-Windowed,
Hidden, NoDisplay, Icon and Categories are retained in the catalog record.

Each launched child receives a cloned init service-registry channel as startup
handle 0. This preserves the existing service-discovery model. appd tracks up
to 64 process handles and reports currently running instances.

This is a source drop, not a commit to GitHub. The connected GitHub integration
refused branch creation (HTTP 403), so the repository itself was not modified.
The source has not been compiled or boot-tested in this environment.

Optional shell migration:
  Apply shell.patch as well. It removes the shell's local .desktop parser,
  connects to appd, filters the same GUI-visible entries, and launches by ID.
  The compositor's shell child inherits the init registry handle, which is
  already used by the compositor to connect to seatd.
