/* Home+'s service: names and numbers more than one of its files use. */
#ifndef HOMEPLUS_SVC_SERVICE_H
#define HOMEPLUS_SVC_SERVICE_H

#define NATIVE_ID         "com.github.pbalazaar.homeplus"
#define PANEL_ID          "com.github.pbalazaar.homeplus.panel" /* the window of its Control Center over other apps, on webOS 26 (overlay.c) */
#define OLD_ID            "com.github.pmiraka.homeplus" /* its id up to 0.14.0 */
#define DEFAULT_SVC_ID    NATIVE_ID ".service"
#define LG_HOME_ID        "com.webos.app.home"
#define QUICK_SETTINGS_ID "com.webos.app.quicksettings"
#define INPUT_PICKER_ID   "com.webos.app.quickinputpicker"

#define LUNA_APPMGR       "luna://com.webos.applicationManager"
#define LUNA_SYSUI        "luna://com.webos.service.systemUIManager"

#define DEFAULT_HTTP_PORT 47823

#endif /* HOMEPLUS_SVC_SERVICE_H */
