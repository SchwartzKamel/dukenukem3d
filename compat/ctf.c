/* ctf.c — Atomic Shell CTF flag emission implementation */

#include "ctf.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int   _captured[CTF_NUM_FLAGS]  = {0};
static char  _hud_msg[128]             = {0};
static int   _hud_pending              = 0;
static int   _completed                = 0;   /* ctf-complete: all-flags one-shot */

/* --- D1 telemetry state --------------------------------------------------- */
static long  _clk             = 0;     /* last totalclock from ctf_set_clock */
static int   _events_enabled  = -1;    /* lazy: 0 if DUKE3D_EVENTS=0, else 1 */
static int   _events_opened   = 0;     /* truncate the log on the first event */
#define CTF_MAX_EVENTS 32
static char  _ev_seen[CTF_MAX_EVENTS][24];
static int   _ev_seen_n       = 0;     /* (flag:stage) keys already emitted */

void ctf_set_clock(long clk)
{
    _clk = clk;
}

/* --- Flag 5 (CODE_EXEC): control-flow hijack ------------------------------ */
void (*ctf_tick_hook)(void) = NULL;   /* published, NULL by default */

void ctf_grant_codeexec(void)
{
    ctf_emit_flag(5, "ghvctf{c0d3_3x3c_h1j4ck}");
}

void ctf_run_tick_hook(void)
{
    /* Copy the slot to a local before the null-check so a concurrent write
       can't slip a NULL between the test and the call. */
    void (*h)(void) = ctf_tick_hook;
    if (h)
        h();
}

/* --- Flag 6 (POINTER_CHAIN): multi-level pointer / heap indirection -------- */
ctf_chain_t *ctf_keyholder = NULL;   /* published pointer; heap struct lives behind it */

void ctf_chain_init(void)
{
    /* Allocate the indirection on the heap once; its address is NOT published
       (only the pointer's is), so the player must follow the pointer to reach it. */
    if (!ctf_keyholder)
        ctf_keyholder = (ctf_chain_t *)calloc(1, sizeof(ctf_chain_t));
    if (ctf_keyholder) {
        ctf_keyholder->guard = 0x0BADF00D;   /* decoy value at offset 0 */
        ctf_keyholder->lock  = 0;            /* (re)locked for this level */
    }
}

void ctf_chain_check(void)
{
    /* The gate opens only when the player has walked the pointer chain and written
       the magic into ->lock — emit is idempotent, so this is safe to call per tick. */
    if (ctf_keyholder && ctf_keyholder->lock == CTF_CHAIN_MAGIC)
        ctf_emit_flag(6, "ghvctf{p01nt3r_ch41n_w4lk3r}");
}

static int _events_on(void)
{
    if (_events_enabled < 0) {
        const char *e = getenv("DUKE3D_EVENTS");
        _events_enabled = (e && e[0] == '0') ? 0 : 1;   /* default on, local-first */
    }
    return _events_enabled;
}

/* Event-log path: DUKE3D_EVENT_LOG override (so parallel tests can isolate their
 * funnel), else the default next to the exe. Cached for the process lifetime. */
static const char *_ev_path(void)
{
    static const char *path = NULL;
    if (!path) {
        const char *e = getenv("DUKE3D_EVENT_LOG");
        path = (e && e[0]) ? e : "atomic_shell_events.jsonl";
    }
    return path;
}

/* Return 1 if `key` was already emitted this session; otherwise record it and
 * return 0. Caps at CTF_MAX_EVENTS (the funnel has ~12 distinct events). */
static int _ev_already(const char *key)
{
    int i;
    for (i = 0; i < _ev_seen_n; i++)
        if (strcmp(_ev_seen[i], key) == 0)
            return 1;
    if (_ev_seen_n < CTF_MAX_EVENTS) {
        strncpy(_ev_seen[_ev_seen_n], key, sizeof(_ev_seen[0]) - 1);
        _ev_seen[_ev_seen_n][sizeof(_ev_seen[0]) - 1] = '\0';
        _ev_seen_n++;
    }
    return 0;
}

void ctf_event(int flag, const char *stage, const char *detail, long clk)
{
    char key[24];
    FILE *fp;
    time_t now;
    char ts[32];

    if (!_events_on()) return;
    if (!stage) stage = "";

    snprintf(key, sizeof(key), "%d:%s", flag, stage);
    if (_ev_already(key)) return;   /* once per (flag,stage) per session */

    fp = fopen(_ev_path(), _events_opened ? "a" : "w");
    if (!fp) return;
    _events_opened = 1;

    now = time(NULL);
    strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", localtime(&now));
    /* detail is engine-controlled (no '"'/'\\'), so a plain %s is valid JSON. */
    fprintf(fp, "{\"ts\":\"%s\",\"clk\":%ld,\"flag\":%d,\"stage\":\"%s\",\"detail\":\"%s\"}\n",
            ts, clk, flag, stage, detail ? detail : "");
    fclose(fp);
}

void ctf_emit_flag(int n, const char *flag_text)
{
    FILE *fp;
    time_t now;
    char ts[32];
    int just_completed = 0;

    if (n < 0 || n >= CTF_NUM_FLAGS) return;
    if (_captured[n]) return;   /* idempotent */

    _captured[n] = 1;

    /* --- D1: funnel capture event FIRST, before the flags log --- *
     * The solve harness watches atomic_shell_flags.log and terminates the engine
     * the instant it sees a flag; writing the JSONL capture event before that
     * signal guarantees the event is flushed to disk before the process is killed
     * (otherwise the last-captured flag's event can be lost under load). */
    ctf_event(n, "capture", flag_text, _clk);

    /* --- ctf-complete (AA1): detect all-flags completion and emit the all_captured
     * funnel event HERE — before the flags.log write — for the SAME flush-before-kill
     * reason as the capture event above (the harness kills the engine on seeing the
     * 5th flag in flags.log, so an event emitted after that write can be lost). The
     * completion HUD banner is deferred to the end so it still wins the HUD slot over
     * this flag's per-flag line. flag -1 = the session-event convention; _clk is the
     * time-to-complete data point for analytics/leaderboard. */
    {
        int i, all = 1;
        for (i = 0; i < CTF_NUM_FLAGS; i++)
            if (!_captured[i]) { all = 0; break; }
        if (all && !_completed)
        {
            _completed = 1;
            just_completed = 1;
            ctf_event(-1, "all_captured", "all flags captured", _clk);
        }
    }

    /* --- write to flag log --- */
    fp = fopen("atomic_shell_flags.log", "a");
    if (fp)
    {
        now = time(NULL);
        strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", localtime(&now));
        fprintf(fp, "[%s] FLAG %d: %s\n", ts, n, flag_text ? flag_text : "");
        fclose(fp);
    }

    /* --- queue HUD message (caller polls ctf_pending_hud_message) --- */
    snprintf(_hud_msg, sizeof(_hud_msg),
             "FLAG CAPTURED: %s", flag_text ? flag_text : "???");
    _hud_pending = 1;

    /* --- also emit to stdout so it shows in the console window --- */
    printf("\n*** CTF FLAG %d CAPTURED: %s ***\n\n", n, flag_text ? flag_text : "");
    fflush(stdout);

    /* --- ctf-complete (AA1): the completion banner, set LAST so it wins the HUD slot
     * over this flag's per-flag line above. The all_captured funnel event was already
     * emitted before the flags.log write (see above). Font-safe copy: gametext is
     * uppercase-only and renders _/. as space-like glyphs. */
    if (just_completed)
    {
        snprintf(_hud_msg, sizeof(_hud_msg),
                 "ALL %d FLAGS CAPTURED - YOU OWNED ATOMIC SHELL", CTF_NUM_FLAGS);
        _hud_pending = 1;
        printf("\n*** CTF COMPLETE: ALL %d FLAGS CAPTURED ***\n\n", CTF_NUM_FLAGS);
        fflush(stdout);
    }
}

int ctf_flag_captured(int n)
{
    if (n < 0 || n >= CTF_NUM_FLAGS) return 0;
    return _captured[n];
}

void ctf_reset(void)
{
    memset(_captured, 0, sizeof(_captured));
    _hud_msg[0]  = '\0';
    _hud_pending = 0;
    _completed   = 0;   /* ctf-complete: re-arm the all-flags payoff for the new level */
    /* D1: start a fresh funnel for the new level (next event truncates the log) */
    _ev_seen_n     = 0;
    _events_opened = 0;
}

const char *ctf_pending_hud_message(void)
{
    return _hud_pending ? _hud_msg : (const char *)0;
}

void ctf_clear_hud_message(void)
{
    _hud_pending = 0;
}
