/* Home+ native service: unit tests for speech.{c,h}. */
#include "loop.h"
#include "luna_bus.h"
#include "speech.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL (line %d): ", __LINE__);         \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

typedef struct {
    Loop *loop;
    int sub_calls;
    LunaSubMsgCb sub_msg;
    LunaSubCancelCb sub_cancel;
    void *sub_ctx;

    int tts_calls;
    int tts_stop_calls;
    char last_tts_text[256];
    int tts_fail_first_n;    /* return 8101 for first N speak calls */
    int tts_always_fail;     /* always return 8101 */
    int tts_hard_fail;       /* return non-8101 error */
    int set_fail;            /* setSystemSettings returns false */

    char set_history[16][8];
    int set_count;

    int emit_prefs_count;
} MockBus;

static uint64_t next_id = 1;

static LunaCallId mock_call(const char *uri, const char *params_json, int timeout_ms,
                            LunaCallCb cb, void *ctx, void *hook_ctx)
{
    (void)timeout_ms;
    MockBus *b = hook_ctx;
    LunaCallId id = next_id++;
    cJSON *p = cJSON_Parse(params_json ? params_json : "{}");
    cJSON *resp = cJSON_CreateObject();

    if (strcmp(uri, "luna://com.webos.settingsservice/setSystemSettings") == 0) {
        const cJSON *st = cJSON_GetObjectItem(p, "settings");
        const cJSON *ag = st ? cJSON_GetObjectItem(st, "audioGuidance") : NULL;
        if (cJSON_IsString(ag) && b->set_count < 16) {
            snprintf(b->set_history[b->set_count++], sizeof b->set_history[0], "%s", ag->valuestring);
        }
        cJSON_AddBoolToObject(resp, "returnValue", !b->set_fail);
    } else if (strcmp(uri, "luna://com.webos.service.tts/speak") == 0) {
        b->tts_calls++;
        const cJSON *t = cJSON_GetObjectItem(p, "text");
        if (cJSON_IsString(t)) snprintf(b->last_tts_text, sizeof b->last_tts_text, "%s", t->valuestring);
        if (b->tts_hard_fail) {
            cJSON_AddBoolToObject(resp, "returnValue", 0);
            cJSON_AddStringToObject(resp, "errorText", "no answer from tts");
        } else if (b->tts_always_fail || b->tts_calls <= b->tts_fail_first_n) {
            cJSON_AddBoolToObject(resp, "returnValue", 0);
            cJSON_AddNumberToObject(resp, "errorCode", 8101);
            cJSON_AddStringToObject(resp, "errorText", "Audio Guidance is off");
        } else {
            cJSON_AddBoolToObject(resp, "returnValue", 1);
        }
    } else if (strcmp(uri, "luna://com.webos.service.tts/stop") == 0) {
        b->tts_stop_calls++;
        cJSON_AddBoolToObject(resp, "returnValue", 1);
    } else {
        cJSON_AddBoolToObject(resp, "returnValue", 1);
    }

    cJSON_Delete(p);
    if (cb) cb(resp, ctx);
    cJSON_Delete(resp);
    return id;
}

static LunaSubId mock_sub(const char *uri, const char *params_json,
                          LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel,
                          void *ctx, void *hook_ctx)
{
    (void)uri;
    (void)params_json;
    MockBus *b = hook_ctx;
    b->sub_calls++;
    b->sub_msg = on_msg;
    b->sub_cancel = on_cancel;
    b->sub_ctx = ctx;
    return next_id++;
}

static void mock_cancel(uint64_t handle, void *hook_ctx)
{
    (void)handle;
    (void)hook_ctx;
}

static void mock_emit(const char *ev, void *ctx)
{
    MockBus *b = ctx;
    if (strcmp(ev, "prefs") == 0) b->emit_prefs_count++;
}

static void push_ag(MockBus *b, const char *val)
{
    char buf[128];
    snprintf(buf, sizeof buf, "{\"returnValue\":true,\"settings\":{\"audioGuidance\":\"%s\"}}", val);
    cJSON *j = cJSON_Parse(buf);
    b->sub_msg(j, b->sub_ctx);
    cJSON_Delete(j);
}

typedef struct {
    int done;
    int err;
    int superseded;
    char msg[128];
} OpRes;

static void on_set_cb(int err, const LangProblem *prob, int superseded, void *ctx)
{
    OpRes *r = ctx;
    r->done = 1;
    r->err = err;
    r->superseded = superseded;
    if (prob) {
        char *s = lang_shown(prob);
        snprintf(r->msg, sizeof r->msg, "%s", s ? s : "");
        free(s);
    }
}

static void on_speak_cb(int err, const LangProblem *prob, void *ctx)
{
    OpRes *r = ctx;
    r->done = 1;
    r->err = err;
    if (prob) {
        char *s = lang_shown(prob);
        snprintf(r->msg, sizeof r->msg, "%s", s ? s : "");
        free(s);
    }
}

static void pump_until(Loop *loop, int *flag, int max_ms)
{
    int elapsed = 0;
    while (!*flag && elapsed < max_ms) {
        loop_step(loop, 10);
        elapsed += 10;
    }
}

static void test_speech_opt_in_and_validation(void)
{
    puts("speech: opt-in sample, text validation (>512 / blank), hard failure leaves off");
    Loop *loop = loop_new();
    MockBus bus = { .loop = loop };
    LunaTestHooks hooks = { .call = mock_call, .subscribe = mock_sub, .cancel = mock_cancel, .hook_ctx = &bus };
    luna_set_test_hooks(&hooks);

    SpeechOpts opts = { .emit = mock_emit, .cb_ctx = &bus, .retry_delay_ms = 5, .sub_retry_ms = 20 };
    Speech *sp = speech_new(loop, &opts);
    speech_start(sp);
    CHECK(bus.sub_calls == 1, "subscribed to settingsservice");

    cJSON *cfg = cJSON_CreateObject();

    /* Spoken off -> speak rejected without calling TTS */
    OpRes r = { 0 };
    speech_speak(sp, "Text & Display", cfg, on_speak_cb, &r);
    CHECK(r.done && r.err == -1 && strcmp(r.msg, "Spoken guidance is unavailable.") == 0, "speak refused when off");
    CHECK(bus.tts_calls == 0, "no TTS call while off");

    /* Enable spoken -> plays sample "Spoken guidance is on." */
    memset(&r, 0, sizeof r);
    speech_set_spoken(sp, 1, cfg, on_set_cb, &r);
    CHECK(r.done && r.err == 0 && !r.superseded, "enable spoken ok");
    CHECK(bus.tts_calls == 1 && strcmp(bus.last_tts_text, "Spoken guidance is on.") == 0, "sample spoken");

    /* Persist spoken=true in cfg -> speak succeeds */
    cJSON *prefs = cJSON_AddObjectToObject(cfg, "prefs");
    cJSON_AddBoolToObject(prefs, "spoken", 1);

    memset(&r, 0, sizeof r);
    speech_speak(sp, "Text & Display", cfg, on_speak_cb, &r);
    CHECK(r.done && r.err == 0 && bus.tts_calls == 2 && strcmp(bus.last_tts_text, "Text & Display") == 0,
          "speak succeeded");

    /* > 512 bytes & blank text refused */
    char long_txt[601];
    memset(long_txt, 'x', 600);
    long_txt[600] = '\0';
    memset(&r, 0, sizeof r);
    speech_speak(sp, long_txt, cfg, on_speak_cb, &r);
    CHECK(r.done && r.err == -1 && bus.tts_calls == 2, ">512 refused");

    memset(&r, 0, sizeof r);
    speech_speak(sp, "   \t\n ", cfg, on_speak_cb, &r);
    CHECK(r.done && r.err == -1 && bus.tts_calls == 2, "blank refused");

    /* Hard TTS failure during enable fails cleanly */
    cJSON_DeleteItemFromObject(prefs, "spoken");
    bus.tts_hard_fail = 1;
    memset(&r, 0, sizeof r);
    speech_set_spoken(sp, 1, cfg, on_set_cb, &r);
    CHECK(r.done && r.err == -1 && strcmp(r.msg, "Spoken guidance is unavailable.") == 0, "hard failure rejected");

    cJSON_Delete(cfg);
    speech_free(sp);
    luna_set_test_hooks(NULL);
    loop_free(loop);
}

static void test_speech_audio_guidance_sync_and_retry(void)
{
    puts("speech: TV Audio Guidance mirror, 12x retry probe, revert on 8101 failure, sub cancel retry");
    Loop *loop = loop_new();
    MockBus bus = { .loop = loop };
    LunaTestHooks hooks = { .call = mock_call, .subscribe = mock_sub, .cancel = mock_cancel, .hook_ctx = &bus };
    luna_set_test_hooks(&hooks);

    SpeechOpts opts = { .emit = mock_emit, .cb_ctx = &bus, .retry_delay_ms = 5, .sub_retry_ms = 20 };
    Speech *sp = speech_new(loop, &opts);
    speech_start(sp);

    cJSON *cfg = cJSON_CreateObject();

    /* TV reports audioGuidance='on' -> emits prefs, effectivePrefs has spoken:true */
    push_ag(&bus, "on");
    CHECK(speech_tv_audio_guidance(sp) == 1 && bus.emit_prefs_count == 1, "mirrored on + emitted prefs");
    cJSON *eff = speech_effective_prefs(sp, cfg);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(eff, "spoken")), "effectivePrefs.spoken == true");
    cJSON_Delete(eff);

    /* Duplicate 'on' does not re-emit */
    push_ag(&bus, "on");
    CHECK(bus.emit_prefs_count == 1, "no duplicate emit");

    /* Turning off flips TV option.audioGuidance='off' and calls tts/stop */
    OpRes r = { 0 };
    speech_set_spoken(sp, 0, cfg, on_set_cb, &r);
    CHECK(r.done && r.err == 0 && speech_tv_audio_guidance(sp) == 0, "turned off");
    CHECK(bus.set_count == 1 && strcmp(bus.set_history[0], "off") == 0, "setSystemSettings off");
    CHECK(bus.tts_stop_calls == 1, "called tts/stop");

    /* Turning on when TV audioGuidance is off: sets 'on' then retries 3x 8101 before succeeding */
    bus.set_count = 0;
    bus.tts_calls = 0;
    bus.tts_fail_first_n = 3;
    memset(&r, 0, sizeof r);
    speech_set_spoken(sp, 1, cfg, on_set_cb, &r);
    pump_until(loop, &r.done, 1000);
    CHECK(r.done && r.err == 0 && speech_tv_audio_guidance(sp) == 1, "succeeded after 3 retries");
    CHECK(bus.tts_calls == 4, "called tts/speak 4 times (got %d)", bus.tts_calls);
    CHECK(bus.set_count == 1 && strcmp(bus.set_history[0], "on") == 0, "setSystemSettings on");

    /* Turning on when TTS stays 8101 for all 12 tries -> reverts option.audioGuidance to 'off' */
    push_ag(&bus, "off");
    bus.set_count = 0;
    bus.tts_calls = 0;
    bus.tts_always_fail = 1;
    memset(&r, 0, sizeof r);
    speech_set_spoken(sp, 1, cfg, on_set_cb, &r);
    pump_until(loop, &r.done, 2000);
    CHECK(r.done && r.err == -1 && speech_tv_audio_guidance(sp) == 0, "failed and reverted");
    CHECK(bus.tts_calls == 12, "tried 12 times (got %d)", bus.tts_calls);
    CHECK(bus.set_count == 2 && strcmp(bus.set_history[0], "on") == 0 &&
          strcmp(bus.set_history[1], "off") == 0,
          "setSystemSettings sequence ['on','off'] (count=%d)", bus.set_count);

    /* Subscription cancel triggers retry timer */
    int subs_before = bus.sub_calls;
    bus.sub_cancel(bus.sub_ctx);
    for (int i = 0; i < 20 && bus.sub_calls == subs_before; i++) loop_step(loop, 10);
    CHECK(bus.sub_calls == subs_before + 1, "resubscribed after cancel");

    cJSON_Delete(cfg);
    speech_free(sp);
    luna_set_test_hooks(NULL);
    loop_free(loop);
}

static void test_speech_turned_off_meanwhile(void)
{
    puts("speech: turned off again while the sample starts, and what counts as words");
    Loop *loop = loop_new();
    MockBus bus = { .loop = loop };
    LunaTestHooks hooks = { .call = mock_call, .subscribe = mock_sub, .cancel = mock_cancel, .hook_ctx = &bus };
    luna_set_test_hooks(&hooks);
    SpeechOpts opts = { .emit = mock_emit, .cb_ctx = &bus, .retry_delay_ms = 20, .sub_retry_ms = 20 };
    Speech *sp = speech_new(loop, &opts);
    speech_start(sp);
    cJSON *cfg = cJSON_CreateObject();

    /* the TV's switch is flipped for it, and it's turned off before the sample comes: refused, and flipped back */
    push_ag(&bus, "off");
    bus.tts_fail_first_n = 1;
    OpRes on = { 0 }, off = { 0 };
    speech_set_spoken(sp, 1, cfg, on_set_cb, &on);
    CHECK(!on.done, "waiting to try again");
    speech_set_spoken(sp, 0, cfg, on_set_cb, &off);
    CHECK(off.done && off.err == 0, "off saves at once");
    pump_until(loop, &on.done, 1000);
    CHECK(on.done && on.err == -1 && !strcmp(on.msg, "Spoken guidance is unavailable."), "no sample: refused");
    CHECK(bus.set_count == 2 && !strcmp(bus.set_history[1], "off") && speech_tv_audio_guidance(sp) == 0, "switch back");
    CHECK(bus.tts_calls == 1, "no more tries (got %d)", bus.tts_calls);

    /* the sample comes after all, but it's off again: nothing saved */
    bus.set_count = bus.tts_calls = 0;
    bus.tts_fail_first_n = 1;
    memset(&on, 0, sizeof on);
    speech_set_spoken(sp, 1, cfg, on_set_cb, &on);
    pump_until(loop, &on.done, 1000);
    CHECK(on.done && on.err == 0 && !on.superseded, "on");
    speech_set_spoken(sp, 0, cfg, on_set_cb, &off);

    /* 512 is counted in UTF-16 units, and a space of any script is no words */
    push_ag(&bus, "on");
    bus.tts_calls = 0;
    bus.tts_fail_first_n = 0;
    char emoji[256 * 4 + 2] = "";
    for (int i = 0; i < 256; i++) strcat(emoji, "\xF0\x9F\x98\x80");
    OpRes r = { 0 };
    speech_speak(sp, emoji, cfg, on_speak_cb, &r);
    CHECK(r.done && r.err == 0 && bus.tts_calls == 1, "512 units in 1024 bytes are spoken");
    strcat(emoji, "x");
    memset(&r, 0, sizeof r);
    speech_speak(sp, emoji, cfg, on_speak_cb, &r);
    CHECK(r.done && r.err == -1 && bus.tts_calls == 1, "513 are not");
    memset(&r, 0, sizeof r);
    speech_speak(sp, "\xE3\x80\x80\xC2\xA0\r\n", cfg, on_speak_cb, &r);
    CHECK(r.done && r.err == -1 && bus.tts_calls == 1, "ideographic and no-break spaces are blank");

    cJSON_Delete(cfg);
    speech_free(sp);
    luna_set_test_hooks(NULL);
    loop_free(loop);
}

int main(void)
{
    test_speech_opt_in_and_validation();
    test_speech_turned_off_meanwhile();
    test_speech_audio_guidance_sync_and_retry();
    printf(failures ? "speech_test: %d failed\n" : "speech_test: all passed\n", failures);
    return failures ? 1 : 0;
}
