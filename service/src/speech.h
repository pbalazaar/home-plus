/* Home+ native service: Spoken guidance & webOS Audio Guidance sync (service/service.js).
 * Mirrors LG's settingsservice option.audioGuidance setting and drives com.webos.service.tts. */
#ifndef HOMEPLUS_SVC_SPEECH_H
#define HOMEPLUS_SVC_SPEECH_H

#include "cJSON.h"
#include "lang.h"
#include "loop.h"

typedef struct Speech Speech;

typedef void (*SpeechEmitFn)(const char *event_name, void *ctx);
typedef int (*SpeechUninstallingFn)(void *ctx);

/* err == 0 on success, -1 on failure (prob is non-NULL and owned by callee during cb;
 * caller must NOT free prob). */
typedef void (*SpeechCb)(int err, const LangProblem *prob, void *ctx);
/* For speech_set_spoken: superseded == 1 if another toggle arrived mid-flight (do not save prefs). */
typedef void (*SpeechSetCb)(int err, const LangProblem *prob, int superseded, void *ctx);

typedef struct {
    SpeechEmitFn emit;
    SpeechUninstallingFn is_uninstalling;
    void *cb_ctx;
    int retry_delay_ms;    /* <= 0 -> default 150 ms (12x150ms TTS reload probe) */
    int sub_retry_ms;      /* <= 0 -> default 3000 ms (subscription cancel retry) */
} SpeechOpts;

Speech *speech_new(Loop *loop, const SpeechOpts *opts);
void speech_free(Speech *sp);

/* Starts watching com.webos.settingsservice/getSystemSettings (option.audioGuidance). */
void speech_start(Speech *sp);
void speech_stop(Speech *sp);

/* -1 if TV has not reported option.audioGuidance, 0 if "off", 1 if "on". */
int speech_tv_audio_guidance(const Speech *sp);

/* Effective spoken guidance state: mirrors TV option.audioGuidance when reported,
 * else falls back to cfg->prefs.spoken (or prefs.spoken). */
int speech_enabled(const Speech *sp, const cJSON *cfg);
int speech_enabled_for_prefs(const Speech *sp, const cJSON *prefs);

/* Returns a newly allocated cJSON object with effective prefs (cfg->prefs with spoken
 * overridden by TV option.audioGuidance when reported). Caller frees with cJSON_Delete. */
cJSON *speech_effective_prefs(const Speech *sp, const cJSON *cfg);

/* Toggles spoken guidance on/off, synchronizing option.audioGuidance on webOS and running
 * the 12x150ms TTS sample probe (reverting option.audioGuidance if TTS still fails). */
void speech_set_spoken(Speech *sp, int enabled, const cJSON *cfg,
                       SpeechSetCb cb, void *ctx);

/* Validates spoken_enabled && non-blank text (<= 512 UTF-16 units, as the screen counts) and calls
 * tts/speak {text, clear:true}. */
void speech_speak(Speech *sp, const char *text, const cJSON *cfg,
                  SpeechCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_SPEECH_H */
