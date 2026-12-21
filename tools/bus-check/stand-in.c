/* A stand-in for webOS's application manager on the bus: the calls Home+'s service makes first, answered as webOS
 * answers them. Two apps take turns in front, two seconds each. */
#include <glib.h>
#include <luna-service2/lunaservice.h>
#include <stdio.h>

static const char *const FRONT[] = { "netflix", "youtube.leanback.v4" };
static LSHandle *bus;
static int turn;

static bool answer(LSMessage *m, const char *json)
{
    LSError e;
    LSErrorInit(&e);
    if (!LSMessageReply(bus, m, json, &e)) {
        fprintf(stderr, "stand-in: %s\n", e.message);
        LSErrorFree(&e);
    }
    return true;
}

static bool list_apps(LSHandle *sh, LSMessage *m, void *ctx)
{
    return answer(m, "{\"returnValue\":true,\"apps\":[{\"id\":\"netflix\",\"title\":\"Netflix\",\"icon\":\"/x.png\","
                     "\"folderPath\":\"/tmp\",\"visible\":true,\"removable\":true}]}");
}

static const char *in_front(char *out, size_t cap)
{
    snprintf(out, cap, "{\"returnValue\":true,\"subscribed\":true,\"appId\":\"%s\",\"windowId\":\"\",\"processId\":\"\"}",
             FRONT[turn % 2]);
    return out;
}

static bool foreground(LSHandle *sh, LSMessage *m, void *ctx)
{
    char json[200];
    LSError e;
    LSErrorInit(&e);
    if (LSMessageIsSubscription(m) && !LSSubscriptionAdd(sh, "front", m, &e)) LSErrorFree(&e);
    return answer(m, in_front(json, sizeof json));
}

static bool not_here(LSHandle *sh, LSMessage *m, void *ctx)
{
    return answer(m, "{\"returnValue\":false,\"errorCode\":1,\"errorText\":\"not here\"}");
}

static LSMethod METHODS[] = {
    { "listApps", list_apps, 0 },
    { "getForegroundAppInfo", foreground, 0 },
    { "listLaunchPoints", not_here, 0 },
    { "getAppLifeEvents", not_here, 0 },
    { "running", not_here, 0 },
    { "launch", not_here, 0 },
    { 0 }
};

static gboolean next(gpointer ctx)
{
    char json[200];
    LSError e;
    LSErrorInit(&e);
    turn++;
    if (!LSSubscriptionReply(bus, "front", in_front(json, sizeof json), &e)) LSErrorFree(&e);
    return TRUE;
}

int main(void)
{
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    LSError e;
    LSErrorInit(&e);
    if (!LSRegister("com.webos.applicationManager", &bus, &e) ||
        !LSRegisterCategory(bus, "/", METHODS, NULL, NULL, &e) || !LSGmainAttach(bus, loop, &e)) {
        fprintf(stderr, "stand-in: %s\n", e.message);
        return 1;
    }
    g_timeout_add(2000, next, NULL);
    g_main_loop_run(loop);
    return 0;
}
