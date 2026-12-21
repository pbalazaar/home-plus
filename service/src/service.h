/* Home+ native service: shared identifiers, constants, and top-level service context.
 * Foundation modules (util, loop, work, callers, lang, luna_bus, http_server, http_client)
 * are standalone libraries and do NOT include this header. */
#ifndef HOMEPLUS_SVC_SERVICE_H
#define HOMEPLUS_SVC_SERVICE_H

#include "loop.h"
#include "work.h"

#define NATIVE_ID         "com.github.pbalazaar.homeplus"
#define OLD_ID            "com.github.pmiraka.homeplus"
#define DEFAULT_SVC_ID    NATIVE_ID ".service"
#define LG_HOME_ID        "com.webos.app.home"
#define QUICK_SETTINGS_ID "com.webos.app.quicksettings"
#define INPUT_PICKER_ID   "com.webos.app.quickinputpicker"

#define LUNA_APPMGR       "luna://com.webos.applicationManager"
#define LUNA_SYSUI        "luna://com.webos.service.systemUIManager"

#define DEFAULT_HTTP_PORT 47823
#define LOG_MAX_BYTES     (256 * 1024)

#ifndef HOMEPLUS_VERSION
#define HOMEPLUS_VERSION  "0.0.0"
#endif

/* Shared runtime handle passed to feature modules at initialization (Phase 2 wiring). */
typedef struct {
    Loop *loop;
    WorkPool *work;
    int port;
    int uninstalling;
    char app_dir[1024];
    char locales_dir[1024];
    char initd_path[1024];
    char api_token[64];
} ServiceCtx;

#endif /* HOMEPLUS_SVC_SERVICE_H */
