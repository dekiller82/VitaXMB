/* NoLiveArea, stage 1: a tracer. Loaded into SceShell (*main) by taiHEN.
 * It only OBSERVES: every event the shell receives from AppMgr and every
 * launch-by-URI the shell makes is written to ux0:data/NoLiveArea/log.txt.
 * Nothing is blocked or changed. Used to learn which event means
 * "an app closed" and "the PS button asked for LiveArea". */
#include <taihen.h>
#include <psp2/types.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/appmgr.h>
#include <psp2/kernel/clib.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/sharedfb.h>
#include <psp2/audioout.h>
#include <psp2/kernel/sysmem.h>
#include <stdarg.h>

/* NLA_DEBUG (cmake -DNLA_DEBUG=ON) adds the tracing hooks, the per-event log and the one-shot probes; the release build has none of them */
#ifdef NLA_DEBUG
#define DBG(x) x
#else
#define DBG(x)
#endif

#include "lockscreen_pattern.h"
static int hp_on; static volatile int hp_req, hp_open, hp_cancel; static unsigned hp_done_at; static int hp_busy(void); static void hp_press(const char *why);

#define LOGDIR "ux0:data/NoLiveArea"
#define LOGFILE LOGDIR "/log.txt"

static tai_hook_ref_t ev_ref;
static SceUID ev_hook = -1;

static void put(const char *s) {
  SceUID fd = sceIoOpen(LOGFILE, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
  if (fd < 0) return;
  int n = 0; while (s[n]) n++;
  sceIoWrite(fd, s, n);
  sceIoClose(fd);
}

static void hex8(char *o, unsigned v) {
  for (int i = 7; i >= 0; i--) { unsigned d = (v >> (i * 4)) & 15; *o++ = d < 10 ? '0' + d : 'a' + d - 10; }
  *o = 0;
}

/* ---- stage 2 state: which apps are active, when did something last happen ---- */
#define VX_URI "psgm:play?titleid=VXMB00001"
#define DISABLE_FILE LOGDIR "/disable"
static volatile unsigned act[16];
static volatile unsigned lastAct, lastLaunch;
static volatile int ready;
static volatile unsigned readyAt;
static volatile int vxSeen;  /* an app was activated since boot (VitaXMB, at boot) */
#define EARLY_FLAG LOGDIR "/earlylaunch"
#define EARLY_PENDING LOGDIR "/early.pending"
static volatile int early_done, early_dead;
static volatile unsigned boot12At;   /* shell event 0x12 (end of the shell's start-up), 15/12 */
static void early_ok(void) { if (!early_dead) sceIoRemove(EARLY_PENDING); }
static volatile unsigned vxId;

static unsigned now_ms(void) { return sceKernelGetProcessTimeLow() / 1000; }
/* Fail-safe: if VitaXMB was uninstalled while the plugin stayed, every launch/cover/hide below is skipped,
 * otherwise each closed app would try to start a title that no longer exists. Cached for 1.5 s. */
static int vx_installed(void) {
  static unsigned at; static int ok = 1;
  unsigned t = now_ms();
  if (at && t - at < 1500) return ok;
  at = t ? t : 1;
  SceUID f = sceIoOpen("ux0:app/VXMB00001/eboot.bin", SCE_O_RDONLY, 0);
  if (f >= 0) { sceIoClose(f); ok = 1; } else ok = 0;
  return ok;
}
static void act_add(unsigned id) {
  int i; for (i = 0; i < 16; i++) if (act[i] == id) return;
  for (i = 0; i < 16; i++) if (!act[i]) { act[i] = id; return; }
}
static void act_del(unsigned id) { for (int i = 0; i < 16; i++) if (act[i] == id) act[i] = 0; }
static int act_count(void) { int n = 0; for (int i = 0; i < 16; i++) if (act[i]) n++; return n; }
static int vx_active(void) { for (int i = 0; i < 16; i++) if (act[i] && act[i] == vxId) return 1; return 0; }

/* ---- boot cover: hide the shell's root widget (alpha 0) until VitaXMB is active ----
 * Offsets are from the 3.65 SceShell: global object at data+0x694cc, root widget at +0x64,
 * its vtable slot 0x94 sets the alpha, stub 0x8145d398 (nid 4588699E) applies it.
 * Armed only by the file HIDE_FLAG, which is deleted BEFORE use so a crash cannot repeat. */
#define HIDE_FLAG LOGDIR "/hideroot"
static unsigned text_base, data_base, text_size;
static SceUID shell_modid = -1;
static int hide_state;  /* 0 unarmed, 1 hiding, 2 done */
static unsigned hide_since;

static int shell_bases(void) {
  SceUID ids[96]; int n = 96;
  if (sceKernelGetModuleList(0xFF, ids, &n) < 0) return 0;
  for (int m = 0; m < n; m++) {
    SceKernelModuleInfo mi; mi.size = sizeof(mi);
    if (sceKernelGetModuleInfo(ids[m], &mi) < 0) continue;
    const char *a = mi.module_name, *b = "SceShell"; int i = 0;
    while (b[i] && a[i] == b[i]) i++;
    if (b[i] || a[i]) continue;
    text_base = (unsigned)mi.segments[0].vaddr; data_base = (unsigned)mi.segments[1].vaddr;
    text_size = (unsigned)mi.segments[0].memsz;
    shell_modid = ids[m];
    return text_base && data_base;
  }
  return 0;
}

/* Observe-only hook on the application launcher's dialog function (shell offset 0x214cc, six
 * arguments: four in registers, two on the stack). It logs its arguments and the caller's return
 * address (shell-relative) and passes straight through, so the real "close the running game
 * first?" prompt can be identified when it is triggered. Armed by DLG_FLAG; DLG_PENDING exists
 * while the hook is being installed, so a crash there disables the hook at the next boot. */
#define DLG_FLAG LOGDIR "/hookdlg"
#define DLG_PENDING LOGDIR "/dlg.pending"
static tai_hook_ref_t dlg_ref; static SceUID dlg_h = -1;
static int dlg_p(unsigned a, unsigned b, unsigned c, unsigned d, unsigned e, unsigned f) {
  char line[200], tmp[12]; int w = 0;
  const char *t = "DLG"; for (int i = 0; t[i]; i++) line[w++] = t[i];
  unsigned v[7] = { a, b, c, d, e, f, (unsigned)__builtin_return_address(0) - text_base };
  for (int k = 0; k < 7; k++) { line[w++] = ' '; hex8(tmp, v[k]); for (int z = 0; z < 8; z++) line[w++] = tmp[z]; }
  line[w++] = '\n'; line[w] = 0; put(line);
  return TAI_CONTINUE(int, dlg_ref, a, b, c, d, e, f);
}
static void dlg_install(void) {
  SceUID f = sceIoOpen(DLG_FLAG, SCE_O_RDONLY, 0);
  if (f < 0) return;
  sceIoClose(f);
  if (!text_base && !shell_bases()) { put("hookdlg: SceShell bases not found\n"); return; }
  SceUID pf = sceIoOpen(DLG_PENDING, SCE_O_WRONLY | SCE_O_CREAT, 0777);
  if (pf >= 0) sceIoClose(pf);
  dlg_h = taiHookFunctionOffset(&dlg_ref, shell_modid, 0, 0x214cc, 1, dlg_p);
  sceIoRemove(DLG_PENDING);
  put(dlg_h >= 0 ? "hookdlg: installed\n" : "hookdlg: install FAILED\n");
}

/* Observe-only hooks on the shell's launch-job machinery (what a bubble tap in LiveArea runs):
 *   job creators 0x29bd9c / 0x29bdfa (shell offsets): (out, target, x, y) -> build a "SpawnProcessJob"
 *   job completion 0x29dd5c: (job, result) -> picks the dialog from the launch result code
 * They log their arguments, a small dump of the target object (an argument the shell itself is
 * passing, so valid), and the caller, then pass straight through. Armed by JOB_FLAG; JOB_PENDING
 * exists while installing, so a crash there disables the hooks at the next boot. */
/* Observe-only hooks on the shell's launch decision path, with RETURN values: StartApp
 * (0x278a00: core, name, param, appId), NeedsConfirm (0x27895e: core, flag, name) and the confirm
 * dialog (0x271f72: core, flag, job, flag2). Each hook only stores args, return value and caller in a
 * memory queue (no file I/O, no memory reads); the watchdog thread writes it out. Armed by
 * HOOKLAUNCH_FLAG; covered by the general probe guard (a crash disables the flag next boot). */
#define HOOKLAUNCH_FLAG LOGDIR "/hooklaunch"
static tai_hook_ref_t hl1_ref, hl2_ref, hl3_ref; static SceUID hl1_h = -1, hl2_h = -1, hl3_h = -1;
static volatile unsigned hlq[64][8]; static volatile unsigned hl_w, hl_r;
static void hl_push(unsigned tag, unsigned a, unsigned b, unsigned c, unsigned d, unsigned ret, unsigned lr) {
  unsigned i = hl_w & 63;
  hlq[i][0] = tag; hlq[i][1] = a; hlq[i][2] = b; hlq[i][3] = c; hlq[i][4] = d; hlq[i][5] = ret; hlq[i][6] = lr;
  hl_w++;
}
static int hl1_p(unsigned a, unsigned b, unsigned c, unsigned d) {
  unsigned lr = (unsigned)__builtin_return_address(0);
  int r = TAI_CONTINUE(int, hl1_ref, a, b, c, d); hl_push(1, a, b, c, d, (unsigned)r, lr); return r;
}
static int hl2_p(unsigned a, unsigned b, unsigned c, unsigned d) {
  unsigned lr = (unsigned)__builtin_return_address(0);
  int r = TAI_CONTINUE(int, hl2_ref, a, b, c, d); hl_push(2, a, b, c, d, (unsigned)r, lr); return r;
}
static int hl3_p(unsigned a, unsigned b, unsigned c, unsigned d) {
  unsigned lr = (unsigned)__builtin_return_address(0);
  int r = TAI_CONTINUE(int, hl3_ref, a, b, c, d); hl_push(3, a, b, c, d, (unsigned)r, lr); return r;
}
static void hl_install(void) {
  SceUID f = sceIoOpen(HOOKLAUNCH_FLAG, SCE_O_RDONLY, 0);
  if (f < 0) return;
  sceIoClose(f);
  if (!text_base && !shell_bases()) { put("hooklaunch: SceShell bases not found\n"); return; }
  hl1_h = taiHookFunctionOffset(&hl1_ref, shell_modid, 0, 0x278a00, 1, hl1_p);
  hl2_h = taiHookFunctionOffset(&hl2_ref, shell_modid, 0, 0x27895e, 1, hl2_p);
  hl3_h = taiHookFunctionOffset(&hl3_ref, shell_modid, 0, 0x271f72, 1, hl3_p);
  put((hl1_h >= 0 && hl2_h >= 0 && hl3_h >= 0) ? "hooklaunch: installed\n" : "hooklaunch: install FAILED (some)\n");
}
static void hl_flush(void) {
  while (hl_r != hl_w) {
    unsigned i = hl_r & 63;
    const char *tag = hlq[i][0] == 1 ? "HL_START" : hlq[i][0] == 2 ? "HL_NEEDS" : "HL_CONFIRM";
    char line[240], tmp[12]; int w = 0;
    for (int k = 0; tag[k]; k++) line[w++] = tag[k];
    unsigned v[6] = { hlq[i][1], hlq[i][2], hlq[i][3], hlq[i][4], hlq[i][5], hlq[i][6] - text_base };
    for (int k = 0; k < 6; k++) { line[w++] = ' '; hex8(tmp, v[k]); for (int z = 0; z < 8; z++) line[w++] = tmp[z]; }
    line[w++] = '\n'; line[w] = 0; put(line);
    hl_r++;
  }
}

/* Native "close the running game?" prompt on a PS press. The shell's own method (static address
 * 0x81271f72, shell offset 0x271f72; this = the shell core object, args (core, 0, 0, 0) target the
 * app that is currently running) checks that an app is running and opens the shell's own Yes/No
 * dialog with its own callback (Yes closes the app, No dismisses). Armed by PSCONFIRM_FLAG; it is
 * only ever called from the top of the shell's event loop (a safe point), never from inside the
 * PS handling. PSCONFIRM_RUN exists from just before the call until 8 s later; if it is found at
 * start, the last call killed the shell and the flag is deleted. */
#define PSCONFIRM_FLAG LOGDIR "/psconfirm"
#define PSCONFIRM_RUN LOGDIR "/psconfirm.run"
static volatile int psconfirm_pending;
static volatile unsigned psconfirm_clear_at, psconfirm_last;
/* v2: the dialog method alone returns 0 at once for the app that is already current. The shell's
 * real launch path is core->StartApp (static 0x81278a00, shell offset 0x278a00):
 *   (core, const char *titleId, param, appId)
 * param must point at a two-word block whose first word is 0 (the job constructor dereferences it),
 * appId -1 means "no pre-allocated launch id". It builds a launch job for the title and, when another
 * app is running, hands it to the confirm dialog (Yes: close the running app and start the job;
 * No: cancel); with nothing running it starts the job directly. */
static unsigned psc_param[2];
static void psconfirm_run(void) {
  SceUID f = sceIoOpen(PSCONFIRM_FLAG, SCE_O_RDONLY, 0);
  if (f < 0) return;
  sceIoClose(f);
  if (psconfirm_last && now_ms() - psconfirm_last < 8000) return;  /* one PS press fires the detector several times */
  psconfirm_last = now_ms();
  if (!text_base && !shell_bases()) return;
  unsigned char *g = *(unsigned char **)(data_base + 0x694cc);
  if (!g) return;
  SceUID m = sceIoOpen(PSCONFIRM_RUN, SCE_O_WRONLY | SCE_O_CREAT, 0777);
  if (m >= 0) sceIoClose(m);
  psconfirm_clear_at = now_ms() + 8000;
  psc_param[0] = 0; psc_param[1] = 0;
  put("psconfirm: asking the shell to start VXMB00001 (its own confirm dialog if a game runs)\n");
  int r = ((int (*)(void *, const char *, void *, int))(text_base + 0x278a00 + 1))(g, "VXMB00001", psc_param, -1);
  char line[40], tmp[12]; int w = 0;
  const char *s = "psconfirm: returned "; for (int i = 0; s[i]; i++) line[w++] = s[i];
  hex8(tmp, (unsigned)r); for (int i = 0; i < 8; i++) line[w++] = tmp[i];
  line[w++] = '\n'; line[w] = 0; put(line);
}
#define PROBE_RUN LOGDIR "/probe.run"
static volatile int probe_marker;
#define JOB_FLAG LOGDIR "/hookjob"
#define JOB_PENDING LOGDIR "/job.pending"
static tai_hook_ref_t jobA_ref, jobB_ref, jobC_ref; static SceUID jobA_h = -1, jobB_h = -1, jobC_h = -1;
static void job_log(const char *tag, unsigned a, unsigned b, unsigned c, unsigned d, unsigned lr) {
  char line[260], tmp[12]; int w = 0;
  for (int i = 0; tag[i]; i++) line[w++] = tag[i];
  unsigned v[5] = { a, b, c, d, lr - text_base };
  for (int k = 0; k < 5; k++) { line[w++] = ' '; hex8(tmp, v[k]); for (int z = 0; z < 8; z++) line[w++] = tmp[z]; }
  line[w++] = '\n'; line[w] = 0; put(line);
}
static void log_words(const char *tag, const unsigned *p, int n);
static void job_dump(const char *tag, unsigned p) {
  if (p < 0x80000000u || (p & 3)) return;           /* only plausible user pointers, word aligned */
  log_words(tag, (const unsigned *)p, 16);
}
static int jobA_p(unsigned a, unsigned b, unsigned c, unsigned d) {
  job_log("JOBA", a, b, c, d, (unsigned)__builtin_return_address(0)); job_dump("JOBA_T", b);
  return TAI_CONTINUE(int, jobA_ref, a, b, c, d);
}
static int jobB_p(unsigned a, unsigned b, unsigned c, unsigned d) {
  job_log("JOBB", a, b, c, d, (unsigned)__builtin_return_address(0)); job_dump("JOBB_T", b);
  return TAI_CONTINUE(int, jobB_ref, a, b, c, d);
}
static int jobC_p(unsigned a, unsigned b, unsigned c, unsigned d) {
  job_log("JOBC", a, b, c, d, (unsigned)__builtin_return_address(0));
  return TAI_CONTINUE(int, jobC_ref, a, b, c, d);
}
static void job_install(void) {
  SceUID f = sceIoOpen(JOB_FLAG, SCE_O_RDONLY, 0);
  if (f < 0) return;
  sceIoClose(f);
  if (!text_base && !shell_bases()) { put("hookjob: SceShell bases not found\n"); return; }
  SceUID pf = sceIoOpen(JOB_PENDING, SCE_O_WRONLY | SCE_O_CREAT, 0777);
  if (pf >= 0) sceIoClose(pf);
  jobA_h = taiHookFunctionOffset(&jobA_ref, shell_modid, 0, 0x29bd9c, 1, jobA_p);
  jobB_h = taiHookFunctionOffset(&jobB_ref, shell_modid, 0, 0x29bdfa, 1, jobB_p);
  jobC_h = taiHookFunctionOffset(&jobC_ref, shell_modid, 0, 0x29dd5c, 1, jobC_p);
  sceIoRemove(JOB_PENDING);
  put((jobA_h >= 0 && jobB_h >= 0 && jobC_h >= 0) ? "hookjob: installed\n" : "hookjob: install FAILED (some)\n");
}

/* Observe-only import hook on the dialog library's open call (SceCommonGuiDialog, nid CCFCD9A6):
 * every dialog the shell opens goes through it with one argument, the parameter block. Logs the
 * caller (shell-relative) and the block's words, then passes through. Armed by CGD_FLAG. */
#define CGD_FLAG LOGDIR "/hookcgd"
static tai_hook_ref_t cgd_ref; static SceUID cgd_h = -1;
/* Bisect step A: NO file I/O and NO memory reads inside the hook. It only stores the pointer value
 * and the caller's address in a small in-memory queue; the watchdog thread writes the queue out. */
static volatile unsigned cgdq[32][2]; static volatile unsigned cgd_w, cgd_r;
static volatile int cgd_done;
static int cgd_p(unsigned P) {
  unsigned i = cgd_w & 31;
  cgdq[i][0] = P; cgdq[i][1] = (unsigned)__builtin_return_address(0);
  cgd_w++;
  return TAI_CONTINUE(int, cgd_ref, P);
}
static void cgd_flush(void) {
  while (cgd_r != cgd_w) {
    unsigned i = cgd_r & 31;
    job_log("CGD", cgdq[i][0], 0, 0, 0, cgdq[i][1]);
    cgd_r++;
  }
}
static void cgd_install(void) {
  SceUID f = sceIoOpen(CGD_FLAG, SCE_O_RDONLY, 0);
  if (f < 0) return;
  sceIoClose(f);
  if (!text_base) shell_bases();
  cgd_h = taiHookFunctionImport(&cgd_ref, "SceShell", 0x4B4AAE97, 0xCCFCD9A6, cgd_p);
  put(cgd_h >= 0 ? "hookcgd: installed\n" : "hookcgd: install FAILED\n");
}

/* Read-only map of the root widget: its own fields (a small range just past the ones already
 * touched safely by set_root_alpha) and its vtable (which lives in the shell's own fixed code
 * segment, not the heap, so reading it carries no risk of an unmapped-page fault). No pointer
 * found in either is ever followed -- this never touches memory whose validity isn't already
 * known. Logged once, gated by its own flag file. */
#define MAPROOT_FLAG LOGDIR "/maproot"
static void hexw(char *o, unsigned v) { hex8(o, v); }
static void log_words(const char *tag, const unsigned *p, int n) {
  for (int i = 0; i < n; i += 4) {
    char line[200], tmp[12]; int w = 0;
    for (int j = 0; tag[j]; j++) line[w++] = tag[j];
    line[w++] = ' '; hex8(tmp, (unsigned)i); for (int k = 0; k < 8; k++) line[w++] = tmp[k];
    for (int k = 0; k < 4 && i + k < n; k++) { line[w++] = ' '; hexw(tmp, p[i + k]); for (int z = 0; z < 8; z++) line[w++] = tmp[z]; }
    line[w++] = '\n'; line[w] = 0; put(line);
  }
}
static void maproot_once(void) {
  SceUID f = sceIoOpen(MAPROOT_FLAG, SCE_O_RDONLY, 0);
  if (f < 0) return;
  sceIoClose(f); sceIoRemove(MAPROOT_FLAG);
  if (!text_base && !shell_bases()) { put("maproot: SceShell bases not found\n"); return; }
  unsigned char *g = *(unsigned char **)(data_base + 0x694cc);
  if (!g) { put("maproot: global object is null\n"); return; }
  unsigned char *root = *(unsigned char **)(g + 0x64);
  if (!root) { put("maproot: root widget is null\n"); return; }
  char line[64], tmp[12]; int w = 0;
  const char *m = "maproot: root at (shell-relative data) "; for (int i = 0; m[i]; i++) line[w++] = m[i];
  hex8(tmp, (unsigned)((unsigned)root)); for (int i = 0; i < 8; i++) line[w++] = tmp[i];
  line[w++] = '\n'; line[w] = 0; put(line);
  log_words("ROOTFIELD", (unsigned *)root, 0x1b0 / 4);
  void **vt = *(void ***)root;
  /* vtable entries logged as shell-relative offsets (vt[i] - text_base), so they map straight
   * onto the static disassembly regardless of where the module actually loaded this boot */
  unsigned rel[64];
  for (int i = 0; i < 64; i++) rel[i] = (unsigned)((unsigned)vt[i] - text_base);
  log_words("ROOTVTBL", rel, 64);
  put("maproot: done\n");
}

/* Read-only module list: name, file path, text/data base + size of every module loaded in the shell
 * process, so a vtable address like 0xe02e1c5d can be mapped to the file that must be decrypted.
 * Uses only sceKernelGetModuleList/Info (already used safely above). One-shot, own flag file. */
#define MODMAP_FLAG LOGDIR "/modmap"
static void modmap_once(void) {
  SceUID f = sceIoOpen(MODMAP_FLAG, SCE_O_RDONLY, 0);
  if (f < 0) return;
  sceIoClose(f); sceIoRemove(MODMAP_FLAG);
  SceUID ids[96]; int n = 96;
  if (sceKernelGetModuleList(0xFF, ids, &n) < 0) { put("modmap: list failed\n"); return; }
  for (int m = 0; m < n; m++) {
    SceKernelModuleInfo mi; mi.size = sizeof(mi);
    if (sceKernelGetModuleInfo(ids[m], &mi) < 0) continue;
    char line[420], tmp[12]; int w = 0;
    const char *tag = "MOD "; for (int i = 0; tag[i]; i++) line[w++] = tag[i];
    for (int i = 0; mi.module_name[i] && i < 27; i++) line[w++] = mi.module_name[i];
    line[w++] = ' ';
    for (int i = 0; mi.path[i] && i < 200; i++) line[w++] = mi.path[i];
    for (int s = 0; s < 2; s++) {
      line[w++] = ' '; hex8(tmp, (unsigned)mi.segments[s].vaddr); for (int k = 0; k < 8; k++) line[w++] = tmp[k];
      line[w++] = '+'; hex8(tmp, (unsigned)mi.segments[s].memsz); for (int k = 0; k < 8; k++) line[w++] = tmp[k];
    }
    line[w++] = '\n'; line[w] = 0; put(line);
  }
  put("modmap: done\n");
}

static void set_root_alpha(float alpha) {
  unsigned char *g = *(unsigned char **)(data_base + 0x694cc);
  if (!g) return;
  unsigned char *root = *(unsigned char **)(g + 0x64);
  if (!root) return;
  root[0x196] &= 0x7f;
  root[0x184] = 0xff;
  void **vt = *(void ***)root;
  ((void (*)(void *, int, float))vt[0x94 / 4])(root, 1, alpha);
  ((void (*)(void *, int, int, int, float))(text_base + (0x8145d398 - 0x81000000)))(root, 0, 2, 0, alpha);
}

static void hide_tick(void) {
  if (hide_state == 2) return;
  if (hide_state == 0) {
    SceUID f = sceIoOpen(HIDE_FLAG, SCE_O_RDONLY, 0);
    if (f < 0) { hide_state = 2; return; }
    sceIoClose(f);
    sceIoRemove(HIDE_FLAG);
    if (!shell_bases()) { put("hide: SceShell bases not found\n"); hide_state = 2; return; }
    hide_state = 1; hide_since = now_ms();
    put("hide: root alpha 0\n");
  }
  if (now_ms() - hide_since > 25000) { set_root_alpha(1.0f); put("hide: timeout, restored\n"); hide_state = 2; return; }
  set_root_alpha(0.0f);
}
static void hide_release(void) {
  if (hide_state != 1) return;
  hide_state = 2;
  set_root_alpha(1.0f);
  put("hide: VitaXMB active, restored\n");
}

/* ---- screen cover: the display is switched off (black) instead of showing LiveArea ----
 * boot: from "shell ready" until VitaXMB activates; game launch: from VitaXMB being sent to the
 * background until the game activates; game exit: from the destroy until VitaXMB is back.
 * Needs the file COVER_FLAG. Every cover ends after at most 25 s. COVER_PENDING exists while the
 * screen is covered; if it is found at start the last run died covered, so the cover is disabled. */
#define COVER_FLAG LOGDIR "/cover"
#define COVER_PENDING LOGDIR "/cover.pending"
static volatile int cover_want, covering, cover_dead;
static volatile unsigned cover_until, release_at, vx_left_at;
static unsigned vxids[8]; static int nvx;
static int is_vx(unsigned id) { for (int i = 0; i < nvx; i++) if (vxids[i] == id) return 1; return 0; }
static void vx_learn(unsigned id) { if (!is_vx(id) && nvx < 8) vxids[nvx++] = id; }
/* v2 "hide" mode (file HIDE_MODE_FLAG): instead of switching the panel off, the shell's own root widget is kept at alpha 0
 * from the shell's per-frame task (see fr_p below) while no app is in front. Same request/release points as the cover. */
#define HIDE_MODE_FLAG LOGDIR "/hide"
static volatile int hv_mode;                       /* the flag existed at start */
static void hv_request(unsigned ms);
static void hv_release(void);
/* ---- paint mode (file PAINT_FLAG 15/12): instead of switching the panel off, the shell keeps the screen and every
 * frame it posts during the cover is filled with one colour before it is shown, and for PAINT_TAIL ms after the cover ends
 * (the system's launch picture plays a moment after a game activates). User mode only: hooks on the shell's display imports.
 * PAINT_PENDING exists during a painted window; found at start = the last one died, the mode switches itself off. */
#define PAINT_FLAG LOGDIR "/paint"
#define PAINT_PENDING LOGDIR "/paint.pending"
#define PAINT_TAIL 1500
#define PAINT_COLOR 0xFF803010u                     /* A B G R: a deep PSP blue */
static volatile int paint_mode, paint_on, paint_was;
static volatile unsigned paint_tail_until;
static volatile unsigned pc_calls[3], pc_win[3], pc_painted, pc_bad;
static volatile unsigned pl_w, pl_h, pl_pitch, pl_fmt, pl_base, pl_which;
static tai_hook_ref_t ds_ref[3]; static SceUID ds_h[3] = { -1, -1, -1 };
static int paint_active(void);
static void paint_fb(int which, const SceDisplayFrameBuf *f) {
  pc_calls[which]++;
  if ((unsigned)f < 0x80000000u || ((unsigned)f & 3)) return;
  pl_which = which; pl_w = f->width; pl_h = f->height; pl_pitch = f->pitch; pl_fmt = f->pixelformat; pl_base = (unsigned)f->base;
  if (!paint_active()) return;
  pc_win[which]++;
  if (f->size != sizeof(SceDisplayFrameBuf) || !f->base || f->pixelformat != 0 || f->width == 0 || f->width > 1920 ||
      f->height == 0 || f->height > 1088 || f->pitch < f->width) { pc_bad++; return; }
  unsigned *px = (unsigned *)f->base;
  for (unsigned y = 0; y < f->height; y++) { unsigned *row = px + y * f->pitch; for (unsigned x = 0; x < f->width; x++) row[x] = PAINT_COLOR; }
  pc_painted++;
}
static int ds0_p(const SceDisplayFrameBuf *f, int sync) { paint_fb(0, f); return TAI_CONTINUE(int, ds_ref[0], f, sync); }
static int ds1_p(const SceDisplayFrameBuf *f, int sync) { paint_fb(1, f); return TAI_CONTINUE(int, ds_ref[1], f, sync); }
static int ds2_p(int head, int index, const SceDisplayFrameBuf *f, int sync) { paint_fb(2, f); return TAI_CONTINUE(int, ds_ref[2], head, index, f, sync); }
/* the shell draws into the shared framebuffer (SceSharedFb, library 0x32A0442E): Begin gives the buffers, End hands the frame over */
static tai_hook_ref_t sf_ref[4]; static SceUID sf_h[4] = { -1, -1, -1, -1 };
static volatile unsigned sf_calls[4], sf_b0, sf_b1, sf_stride, sf_w, sf_h_, sf_idx, sf_size, sf_painted;
static void sf_fill(unsigned base) {
  if (base < 0x60000000u || (base & 3) || sf_w == 0 || sf_w > 1920 || sf_h_ == 0 || sf_h_ > 1088 || sf_stride < sf_w || sf_stride > 2048) { pc_bad++; return; }
  unsigned *px = (unsigned *)base;
  for (unsigned y = 0; y < sf_h_; y++) { unsigned *row = px + y * sf_stride; for (unsigned x = 0; x < sf_w; x++) row[x] = PAINT_COLOR; }
}
static int sfB_p(SceUID id, SceSharedFbInfo *info) {
  int r = TAI_CONTINUE(int, sf_ref[0], id, info); sf_calls[0]++;
  if (r >= 0 && info && (unsigned)info >= 0x80000000u) { sf_b0 = (unsigned)info->fb_base; sf_b1 = (unsigned)info->fb_base2; sf_stride = info->stride; sf_w = info->width; sf_h_ = info->height; sf_idx = info->index; sf_size = info->fb_size; }
  return r;
}
static int sfE_p(SceUID id) {
  sf_calls[1]++;
  if (paint_active()) { pc_win[0]++; if (sf_b0) sf_fill(sf_b0); if (sf_b1 && sf_b1 != sf_b0) sf_fill(sf_b1); sf_painted++; pc_painted++; }
  return TAI_CONTINUE(int, sf_ref[1], id);
}
static int sfUB_p(int a, int b, int c, int d) { sf_calls[2]++; return TAI_CONTINUE(int, sf_ref[2], a, b, c, d); }
static int sfUE_p(int a, int b, int c, int d) { sf_calls[3]++; return TAI_CONTINUE(int, sf_ref[3], a, b, c, d); }
static void cover_request(unsigned ms) {
  if (!vx_installed()) return;
  if (hv_mode) { hv_request(ms); return; }
  if (cover_dead && ms > 8000) ms = 8000; cover_until = now_ms() + ms; release_at = 0; cover_want = 1;
}
static volatile unsigned cover_delay = 300;           /* ms between the release request and the screen coming back (60 once VitaXMB has drawn something)
 */
static int paint_active(void) { return paint_mode && (paint_on || (paint_tail_until && now_ms() < paint_tail_until)); }
static void cover_release(void) { hv_release(); cover_want = 0; if (covering) release_at = now_ms() + cover_delay; cover_delay = 300; }
/* Keep the cover until VitaXMB has really drawn its first frame. VitaXMB creates VX_READY right after its first swap (when the
 * plugin is installed); do_launch removes it before every launch so an old one is never taken. The wait ends when the file
 * appears, when another app activates, or after VX_WAIT_MS at the latest (the cover is then released whatever happens). */
#define VX_READY LOGDIR "/vxready"
#define VX_WAIT_MS 10000
static volatile unsigned vx_wait_until, vx_wait_start;
static int vx_is(unsigned id) { return is_vx(id) || (vxId && id == vxId); }
static void vx_wait_end(int ready_seen) {
  unsigned dt = now_ms() - vx_wait_start;
  vx_wait_until = 0;
  if (!ready_seen) put("cover released: timeout (VitaXMB never signalled ready)\n");
  else {
    char line[64], dg[12]; int p = 0, n = 0;
    const char *a = "cover released: VitaXMB ready after "; for (int i = 0; a[i]; i++) line[p++] = a[i];
    do { dg[n++] = '0' + dt % 10; dt /= 10; } while (dt && n < 11);
    while (n) line[p++] = dg[--n];
    const char *b = " ms\n"; for (int i = 0; b[i]; i++) line[p++] = b[i];
    line[p] = 0; put(line);
  }
  if (ready_seen) cover_delay = 60;
  cover_release();
}

/* int sceAppMgrReceiveShellEvent(void *ev): the shell's event pump */
static void say(const char *a, unsigned v);
static int game_active(void);
static int file_exists(const char *p);
static unsigned kf_game_launch(void);
extern volatile unsigned psAt;
static int ev_patched(unsigned *ev) {
  int r = TAI_CONTINUE(int, ev_ref, ev);
  if (r >= 0 && ev) {
    unsigned ty = ev[0];
    if (ty == 0x11 && !ready) {
      ready = 1; readyAt = now_ms(); lastAct = readyAt; say("shell ready at ms ", readyAt); say("  = ms since power-on ", (unsigned)sceKernelGetSystemTimeWide() / 1000u); DBG(modmap_once();)
      if (hv_mode && !vxSeen) hv_request(30000);   /* boot: no LiveArea home between the shell being ready and VitaXMB */
    }
    DBG(if (psconfirm_pending && ready) { psconfirm_pending = 0; psconfirm_run(); })
    if (ty == 2 && vx_left_at && now_ms() - vx_left_at < 1500) { vx_left_at = 0; if (file_exists("ux0:data/kfreeze/active")) put("game launch: kfreeze shows its screen, no cover\n"); else cover_request(20000); }
    if (ready) hide_tick();
    { static int bev_n; unsigned dt = now_ms() - readyAt;          /* boot study (15/12): every shell event in the 6 s after "ready", as type<<16 | ms after ready */
      if (ready && bev_n < 48 && dt < 6000) { bev_n++; say("boot ev ", (ty << 16) | (dt & 0xffff)); }
      if (ty == 0x12 && ready && !boot12At) { boot12At = now_ms(); say("boot ev 0x12 at ms ", boot12At); }
      if (ty == 8 && hp_on && ready && game_active()) hp_press("event 8");
      if (ty == 8 && ready && dt >= 6000 && game_active() && !psAt) { psAt = now_ms() + 300; put("Home in a game (shell event 8)\n"); }   /* 15/12: seen on each Home press in MH3 */
      static int gev_n;                                              /* Home study (15/12): shell events while a game is in front, type<<16 | ev[1] low bits */
      if (ready && dt >= 6000 && gev_n < 80 && game_active()) { gev_n++; say("game ev ", (ty << 16) | (ev[1] & 0xffff)); } }
    if (ty == 2 || ty == 3 || ty == 4) lastAct = now_ms();
    if (ty == 4 && ev[2] == 0 && ev[8] == 0x424d5856 && ev[9] == 0x30303030) vxId = ev[5];
#ifdef NLA_DEBUG
    char line[160], tmp[12]; int p = 0;
    unsigned t = sceKernelGetProcessTimeLow();
    hex8(tmp, t); for (int i = 0; i < 8; i++) line[p++] = tmp[i];
    line[p++] = ' '; line[p++] = 'E'; line[p++] = 'V';
    for (int i = 0; i < 10; i++) { line[p++] = ' '; hex8(tmp, ev[i]); for (int j = 0; j < 8; j++) line[p++] = tmp[j]; }
    line[p++] = '\n'; line[p] = 0;
    put(line);
#endif
  }
  return r;
}

/* generic observers: log name + first four args, then call through */
static void hexn(char *o, unsigned v) { hex8(o, v); }
static void logcall(const char *name, unsigned a, unsigned b, unsigned c, unsigned d) {
#ifdef NLA_DEBUG
  char line[200], tmp[12]; int p = 0;
  hex8(tmp, sceKernelGetProcessTimeLow()); for (int i = 0; i < 8; i++) line[p++] = tmp[i];
  line[p++] = ' '; line[p++] = 'C'; line[p++] = ' ';
  for (int i = 0; name[i] && p < 120; i++) line[p++] = name[i];
  unsigned v[4] = { a, b, c, d };
  for (int k = 0; k < 4; k++) { line[p++] = ' '; hexn(tmp, v[k]); for (int j = 0; j < 8; j++) line[p++] = tmp[j]; }
  line[p++] = '\n'; line[p] = 0;
  put(line);
#else
  (void)name; (void)a; (void)b; (void)c; (void)d;
#endif
}
#define OBS(N, LIB, FNID)   static tai_hook_ref_t N##_ref; static SceUID N##_h = -1;   static int N##_p(unsigned a, unsigned b, unsigned c, unsigned d) {     logcall(#N, a, b, c, d); return TAI_CONTINUE(int, N##_ref, a, b, c, d); }
#define OBSA(N, STATE) \
  static tai_hook_ref_t N##_ref; static SceUID N##_h = -1; \
  static int N##_p(unsigned a, unsigned b, unsigned c, unsigned d) { \
    logcall(#N, a, b, c, d); STATE; lastAct = now_ms(); return TAI_CONTINUE(int, N##_ref, a, b, c, d); }
static volatile unsigned pendingAt;
/* PS button in another app: the shell asks for the foreground app (id 0xfffffffd). With the file
 * PSQUIT_FLAG present we then start VitaXMB ourselves so the system shows its own "close the
 * running game?" prompt (Yes closes the game and opens VitaXMB, No returns to the game). This
 * DESTROYS the suspended game via the app-launch path and is kept disabled; do not re-enable
 * without the user's confirmation. */
#define PSQUIT_FLAG LOGDIR "/psquit"

/* ---- proof of concept: draw into the buffer shell.self is already displaying, from inside its
 * own process, on PS press. No new GXM context, no app launch, no hook on shared code -- just a
 * CPU write into memory the shell already owns and is already showing. CONFIRMED UNSAFE: raw
 * sceDisplayGetFrameBuf crashed the whole shell process twice (it only works for whichever
 * process currently owns the display slot, which the shell cannot be assumed to hold here) --
 * replaced by the read-only widget map above (maproot_once) instead of guessing at writes. */
volatile unsigned psAt; static volatile unsigned lastPs, psLaunchedAt;
/* fresh app-id lookups: one = a launch (cover the loading screen), a burst of 3+ within a few
 * ms = the shell building LiveArea for a PS press (then, with a game running, start VitaXMB) */
static volatile unsigned fresh_t[8], fresh_n, decideAt;
static void fresh_note(void) { unsigned t = now_ms(); fresh_t[fresh_n++ & 7] = t ? t : 1; if (!decideAt) decideAt = t + 100; }
static int game_active(void) { for (int i = 0; i < 16; i++) if (act[i] && !is_vx(act[i])) return 1; return 0; }

/* ---- v2: a hook on the shell's per-frame task ----
 * The shell registers one task that runs every frame on its main thread (shell offset 0x27e7ba; it calls the Update function
 * 0x27def2 that pumps the AppMgr events, then returns). From there we (1) keep the shell's root widget at alpha 0 while a hide is
 * requested, the same two calls the shell itself makes to hide its UI when an app is in front (Update, 0x27dfd8..0x27e014), and
 * (2) start VitaXMB from the main thread, which is how the shell starts apps itself. Only installed when the module is the
 * known 3.65 SceShell (text size) and the first bytes of the task are what we expect. */
#define FRAME_OFF 0x27e7ba
#define SHELL_TEXT_SIZE 0x5420f4
#define HIDE_PENDING LOGDIR "/hide.pending"
static tai_hook_ref_t UriLaunch_ref;
static tai_hook_ref_t fr_ref; static SceUID fr_h = -1;
static volatile int hv_on, hv_dead, launch_req, launch_tries;
static volatile unsigned hv_until, launch_at;
static volatile unsigned verify_at; static volatile int verify_n;   /* after a launch: did VitaXMB really start? (poll_tick) */
static const char *launch_why = "";

static int file_exists(const char *p) { SceUID f = sceIoOpen(p, SCE_O_RDONLY, 0); if (f < 0) return 0; sceIoClose(f); return 1; }
static void say(const char *a, unsigned v) {
  char line[100], tmp[12]; int p = 0;
  for (int i = 0; a[i] && p < 80; i++) line[p++] = a[i];
  hex8(tmp, v); for (int i = 0; i < 8; i++) line[p++] = tmp[i];
  line[p++] = '\n'; line[p] = 0; put(line);
}
static void hv_request(unsigned ms) {
  if (file_exists(DISABLE_FILE) || !vx_installed()) return;
  if (hv_dead && ms > 8000) ms = 8000;
  hv_until = now_ms() + ms;
  if (!hv_on) {
    SceUID pf = sceIoOpen(HIDE_PENDING, SCE_O_WRONLY | SCE_O_CREAT, 0777);
    if (pf >= 0) sceIoClose(pf);
    hv_on = 1; put("hide on\n");
  }
}
static void hv_release(void) {
  if (!hv_on) return;
  hv_on = 0; sceIoRemove(HIDE_PENDING); put("hide off (an app is in front)\n");
}
#define VX_TID "VXMB00001"
static int app_running(const char *tid) { SceUID id = -1; return sceAppMgrGetIdByName(&id, tid) >= 0 && id > 0; }
/* Called just before every launch of VitaXMB that happens under the cover: hold the cover until VX_READY shows up.
 * Not when VitaXMB already runs (it would only be resumed and never signal) and not in hide mode. */
static void vx_wait_arm(void) {
  sceIoRemove(VX_READY);
  if (!hv_mode && !app_running(VX_TID)) {          /* (a launch without any cover just has nothing to hold) */
    vx_wait_start = now_ms(); vx_wait_until = vx_wait_start + VX_WAIT_MS;
  }
}
static void launch_schedule(const char *why, unsigned delay_ms) {
  if (!vx_installed()) { put("launch skipped: VitaXMB is not installed\n"); return; }
  launch_why = why; launch_tries = 0; launch_at = now_ms() + delay_ms; launch_req = 1;
}
static void do_launch(void) {
  if (now_ms() < launch_at) return;
  launch_req = 0;
  if (!vx_installed()) return;
  vx_wait_arm();
  int r = TAI_CONTINUE(int, UriLaunch_ref, 0x20000, VX_URI);
  put(launch_why); say(" launch result ", (unsigned)r);
  if (r < 0 && launch_tries >= 8) vx_wait_until = 0;                          /* every try failed: nothing to wait for */
  /* VitaXMB needs 2-5 s to start: the check comes late enough not to start it twice (cold boot used to launch it twice) */
  if (r >= 0 && verify_n < 2) { verify_at = now_ms() + 8000; verify_n++; }   /* the first launch can end on the LiveArea page only */
  /* the destroy of the old app can still be running; AppMgr then refuses for a moment, so try again shortly */
  if (r < 0 && launch_tries < 8) { launch_tries++; launch_at = now_ms() + 250; launch_req = 1; }
}
static void fr_p(void) {
  TAI_CONTINUE(void, fr_ref);
  if (hv_on) {
    if (now_ms() >= hv_until) {
      hv_on = 0; sceIoRemove(HIDE_PENDING);
      set_root_alpha(1.0f);   /* nothing came to the front in time: give the LiveArea back so the console is never stuck */
      put("hide: timeout, shell picture restored\n");
    } else set_root_alpha(0.0f);
  }
  if (launch_req) do_launch();
}
static void fr_install(void) {
  if (!shell_bases()) { put("frame hook: SceShell not found\n"); return; }
  if (text_size != SHELL_TEXT_SIZE) { say("frame hook: unknown SceShell build (text size ", text_size); return; }
  const unsigned char *s = (const unsigned char *)(text_base + FRAME_OFF);
  if (s[0] != 0x30 || s[1] != 0xb5 || s[2] != 0x83 || s[3] != 0xb0) { put("frame hook: code differs, not patched\n"); return; }
  fr_h = taiHookFunctionOffset(&fr_ref, shell_modid, 0, FRAME_OFF, 1, fr_p);
  put(fr_h >= 0 ? "frame hook ok\n" : "frame hook FAILED\n");
}
/* an app that is not VitaXMB went away: bring VitaXMB back (disable file and a 3 s gap between tries apply) */
static void relaunch_request(void) {
  if (now_ms() - lastLaunch < 3000) return;
  if (psLaunchedAt && now_ms() - psLaunchedAt < 30000) { put("exit after PS prompt: system opens VitaXMB itself\n"); return; }
  if (file_exists(DISABLE_FILE)) return;
  lastLaunch = now_ms(); verify_n = 0;
  put("app destroyed: relaunch scheduled\n");
  launch_schedule("relaunch", 120);
}

/* An app was activated. A game releases the cover as always. VitaXMB, when we launched it under the cover, does not: it needs
 * a few more seconds before its first frame, so the cover stays until VX_READY appears (watchdog) or VX_WAIT_MS passed. */
static void on_activate(unsigned id) {
  if (vx_wait_until && vx_is(id)) return;
  vx_wait_until = 0;
  if (!is_vx(id) && !vx_is(id)) cover_delay = 1000;
  /* VitaXMB may have switched the panel off itself just before the launch (layout.h launch_request): if our cover is not on,
   * take it over now so the normal release switches the panel back on */
  if (!is_vx(id) && !vx_is(id) && !covering) { covering = 1; cover_want = 0; cover_until = now_ms() + 2000; put("activate: panel taken over\n"); }   /* a game: the system shrink-to-game picture plays ~1 s after it activates; the game itself shows black then anyway (15/12 16 h 40) */
  cover_release();
}
OBSA(Activate, act_add(a); pendingAt = 0; vxSeen = 1; vx_left_at = 0; early_ok(); hide_release(); on_activate(a))

/* 16/12: the PSP start-game jingle stopped when VitaXMB was closed for the game. VitaXMB starts it on Cross and writes
 * its start time (system clock, us) in JINGLE_FILE; this thread holds the jingle (read from VitaXMB's own assets at start-up,
 * never during a launch) and, when VitaXMB goes away, plays the rest from where it is now, on its own port, then closes it. */
#define JINGLE_FILE LOGDIR "/jingle"
#define JINGLE_PCM "ux0:app/VXMB00001/assets/sounds/startgame.pcm"
#define JG 1024
static volatile unsigned long long jg_t0;   /* start time read from JINGLE_FILE, 0 = none */
static void jingle_poll(void) {                                /* from the watchdog: picks the start time up before VitaXMB goes */
  SceUID f = sceIoOpen(JINGLE_FILE, SCE_O_RDONLY, 0);
  if (f < 0) return;
  unsigned long long t = 0; int n = sceIoRead(f, &t, 8); sceIoClose(f); sceIoRemove(JINGLE_FILE);
  if (n == 8 && t) { jg_t0 = t; put("jingle start time taken\n"); }
}
static int jingle_thread(SceSize args, void *argp) {
  (void)args; (void)argp;
  sceKernelDelayThread(20 * 1000 * 1000);                     /* after start-up, so it never slows the boot */
  SceUID fd = sceIoOpen(JINGLE_PCM, SCE_O_RDONLY, 0);
  if (fd < 0) { put("jingle: no startgame.pcm\n"); return 0; }
  int size = sceIoLseek32(fd, 0, SCE_SEEK_END); sceIoLseek32(fd, 0, SCE_SEEK_SET);
  if (size <= 0 || size > 0x100000) { sceIoClose(fd); put("jingle: bad size\n"); return 0; }
  SceUID mb = sceKernelAllocMemBlock("nla_jingle", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (size + 0xFFFF) & ~0xFFFF, NULL);
  if (mb < 0) { sceIoClose(fd); say("jingle: no memory ", (unsigned)mb); return 0; }
  short *pcm = NULL; sceKernelGetMemBlockBase(mb, (void **)&pcm);
  int got = sceIoRead(fd, pcm, size); sceIoClose(fd);
  if (got != size) { say("jingle: read ", (unsigned)got); return 0; }
  int frames = size / 4;
  static short buf[JG * 2];
  say("jingle ready, frames ", (unsigned)frames);
  for (;;) {
    sceKernelDelayThread(20000);                              /* VitaXMB writes the file and stops its sound at once: no gap to wait for */
    jingle_poll();
    if (!jg_t0) continue;
    unsigned long long t0 = jg_t0; jg_t0 = 0;
    long long el = (long long)(sceKernelGetSystemTimeWide() - t0);
    int pos = el > 0 ? (int)(el * 48 / 1000) : 0;
    say("jingle taken over, ms since VitaXMB started it ", (unsigned)(el / 1000));
    if (pos >= frames - JG) continue;
    int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, JG, 48000, SCE_AUDIO_OUT_MODE_STEREO);
    if (port < 0) port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_VOICE, JG, 48000, SCE_AUDIO_OUT_MODE_STEREO);
    say("  jingle port ", (unsigned)port);
    if (port < 0) continue;
    int fade = 0;
    while (pos < frames) {
      int n = frames - pos < JG ? frames - pos : JG;
      for (int i = 0; i < JG; i++) {
        int l = 0, r = 0;
        if (i < n) { l = pcm[(pos + i) * 2]; r = pcm[(pos + i) * 2 + 1]; }
        if (fade < 240) { l = l * fade / 240; r = r * fade / 240; fade++; }   /* 5 ms fade-in: no click at the joint */
        buf[i * 2] = (short)l; buf[i * 2 + 1] = (short)r;
      }
      sceAudioOutOutput(port, buf);
      pos += n;
    }
    sceAudioOutOutput(port, NULL);
    sceAudioOutReleasePort(port);
    put("  jingle done\n");
  }
  return 0;
}
OBSA(Deactivate, act_del(a); if (is_vx(a)) vx_left_at = now_ms();)
/* VitaXMB writes ADR_FLAG just before it starts Adrenaline (PSPEMUCFW). Adrenaline 8.0.2 froze the Vita on
 * its second launch (kernel module loaded) after the display cover switched the screen off and on again, so
 * for 30 s after the flag no cover is started. LiveArea may show briefly instead of a black screen. */
#define ADR_FLAG LOGDIR "/adrenaline"
static volatile unsigned adr_until;
OBSA(Destroy, act_del(a); if (a != vxId && !is_vx(a)) { if (hv_mode && fr_h >= 0) relaunch_request(); else pendingAt = now_ms() + 150; cover_request(15000); })
#ifdef NLA_DEBUG
OBS(LiveBoard, 0, 0)
OBS(LaunchShell, 0, 0) OBS(LaunchName2, 0, 0) OBS(Quit, 0, 0) OBS(SuspendBg, 0, 0)
OBS(ResumeBg, 0, 0) OBS(LaunchCancel, 0, 0) OBS(LaResult, 0, 0) OBS(OverwriteParam, 0, 0)
OBS(LaunchUri2, 0, 0) OBS(DestroyOther, 0, 0) OBS(Event, 0, 0)
#endif
OBS(UriLaunch, 0, 0)
#define HK(N, LIB, FNID) do { N##_h = taiHookFunctionImport(&N##_ref, "SceShell", LIB, FNID, N##_p);   put(N##_h >= 0 ? "hook " #N " ok\n" : "hook " #N " FAILED\n"); } while (0)


/* sceAppMgrGetStatusByAppId(appId, out): log the out buffer once per appId so IDs map to title ids */
static tai_hook_ref_t Stat_ref; static SceUID Stat_h = -1;
static unsigned seen[64]; static int nseen;
static int Stat_p(unsigned id, unsigned *out) {
  int r = TAI_CONTINUE(int, Stat_ref, id, out);
  if (r >= 0 && out && out[3] == 0x424d5856 && out[4] == 0x30303030) vx_learn(id);  /* title VXMB0000(1) */
  /* a status lookup of a brand-new app id (N0004 / N0006) with an empty title is the shell starting
   * a launch: the loading screen (what looks like LiveArea) follows until that app activates */
  if (r >= 0 && out && id == 0xfffffffd && out[3] != 0x424d5856 && out[3] != 0x5358504e && ready && now_ms() - lastPs > 3000) {
    lastPs = now_ms();
    put("PS press detected (foreground app status lookup, real game)\n");
    DBG(maproot_once();)
    psconfirm_pending = 1;  /* run at the next safe point (top of the event loop), not from here */
    if (!psAt) psAt = now_ms() + 400;   /* 15/12: with ux0:data/NoLiveArea/psquit, the watchdog starts VitaXMB: the system asks to close the game */
  }
  if (r >= 0 && out && out[3] == 0 && out[4] == 0 && id >= 0x10000 && (id & 0xffff) >= 4 && (id & 0xffff) <= 0x40 && !(id & 1)) fresh_note();
#ifdef NLA_DEBUG
  if (r >= 0 && out) {
    int k; for (k = 0; k < nseen; k++) if (seen[k] == id) break;
    if (k == nseen && nseen < 64) {
      seen[nseen++] = id;
      char line[400], tmp[12]; int p = 0;
      hex8(tmp, sceKernelGetProcessTimeLow()); for (int i = 0; i < 8; i++) line[p++] = tmp[i];
      const char *h = " STAT "; for (int i = 0; h[i]; i++) line[p++] = h[i];
      hex8(tmp, id); for (int i = 0; i < 8; i++) line[p++] = tmp[i];
      for (int w = 0; w < 36; w++) { line[p++] = ' '; hex8(tmp, out[w]); for (int j = 0; j < 8; j++) line[p++] = tmp[j]; }
      line[p++] = '\n'; line[p] = 0;
      put(line);
    }
  }
#endif
  return r;
}

/* ---- polling layer (after vitaos_ps, the PS-button plugin of VitaOS) ----
 * The event hooks above are the fast path: they hide the LiveArea the moment an app is destroyed. This layer asks the shell's public
 * app list every ~300 ms and covers what the hooks cannot know:
 *   - VitaXMB writes ux0:data/VitaXMB/launch.req just before it starts a game; a game that appears within 60 s of it is "armed";
 *   - an armed game that is gone (neither title id nor pid resolves, so a game suspended behind LiveArea counts as alive) with nothing
 *     running for ~1.8 s (7 s for Adrenaline and RetroFlow's PSP launcher) and no relaunch under way: hide and start VitaXMB.
 *     This is the safety net for a missed Destroy event;
 *   - after any launch of VitaXMB the plugin checks 2.5 s later that it is running, and launches once more if only LiveArea opened.
 * ux0:data/VitaXMB/return.off turns the safety net and the retry off (the hooks keep working). */
#define REQ_FILE "ux0:data/VitaXMB/launch.req"
#define RET_OFF "ux0:data/VitaXMB/return.off"
static int running_game(char *tid, SceUID *pid, int *home) {
  SceInt32 ids[8];
  int n = sceAppMgrGetRunningAppIdListForShell(ids, 8), found = 0;
  *home = 0;
  for (int i = 0; i < n && i < 8; ++i) {
    SceUID p = sceAppMgrGetProcessIdByAppIdForShell(ids[i]);
    char name[32];
    sceClibMemset(name, 0, sizeof(name));
    if (p <= 0 || sceAppMgrGetNameById(p, name) < 0 || !name[0]) continue;
    if (!sceClibStrncmp(name, "NPXS", 4)) continue;                 /* Settings, Music: not games */
    if (!sceClibStrncmp(name, VX_TID, 9)) { *home = 1; continue; }
    sceClibStrncpy(tid, name, 15); tid[15] = 0;
    *pid = p; found = 1;
  }
  return found;
}
static int still_alive(const char *tid, SceUID pid) {
  char name[32];
  if (app_running(tid)) return 1;
  return pid > 0 && sceAppMgrGetNameById(pid, name) >= 0;
}

/* ---- Home panel (16/12): Home in a game = a PSP-like "Quit the game?" panel (kfreeze draws it).
 * On only if ux0:data/kfreeze/home exists at start. While it is open the shell gets no buttons and no touch
 * (its hidden LiveArea must not react); this module reads the pad itself. Cross confirms, Circle or Home = No,
 * the cursor starts on No. No: the game is resumed (same as tapping it). Yes: the game is closed, then VitaXMB. */
#include <psp2/touch.h>
#define HOME_FLAG "ux0:data/kfreeze/home"
int kfreezeHome(int state, const char *tid);           /* kfreeze syscall (weak import: absent = error, nothing breaks) */
static int hp_sel; static unsigned hp_yes_at; static char hp_tid[16]; static SceUID hp_pid; static unsigned hp_t0, hp_prev;
static int hp_after_yes; static unsigned hp_adopt_off; static char hp_last_tid[16]; static SceUID hp_last_pid;
static int hp_busy(void) { return hp_open || (hp_done_at && now_ms() - hp_done_at < (hp_after_yes ? 6000 : 300)); }   /* 17/12: after No, Home works again at once */
static tai_hook_ref_t hc_ref[10], ht_ref[4]; static SceUID hc_h[10], ht_h[4];
static void hc_clear(SceCtrlData *d, int r, int neg) { for (int i = 0; i < r; i++) { d[i].buttons = neg ? 0xFFFFFFFFu : 0; d[i].lx = d[i].ly = d[i].rx = d[i].ry = 128; } }
/* the shell reads the PS (Home) button in its pad buffer (it has the rights): its rising edge is the Home press.
 * Shell event 8 never came on 16/12 night, so this is the main detector; it only raises a flag (no card write here). */
static volatile int hp_pad_ps, hp_ps_down; static volatile unsigned hp_ps_seen;
static void hc_ps(const SceCtrlData *d, int r, int neg) {
  if (neg || r <= 0) return;
  int down = (d[r - 1].buttons & SCE_CTRL_PSBUTTON) != 0;
  if (down && !hp_ps_down) { hp_ps_seen++; hp_pad_ps = 1; }
  hp_ps_down = down;
}
#define HC(I, NEG) static int hc##I##_p(int port, SceCtrlData *d, int n) { int r = TAI_CONTINUE(int, hc_ref[I], port, d, n); if (r > 0 && d) { hc_ps(d, r, NEG); if (hp_open) hc_clear(d, r, NEG); } return r; }
HC(0,0) HC(1,0) HC(2,0) HC(3,0) HC(4,0) HC(5,0) HC(6,0) HC(7,0) HC(8,1) HC(9,1)
#define HT(I) static int ht##I##_p(SceUInt32 port, SceTouchData *d, SceUInt32 n) { int r = TAI_CONTINUE(int, ht_ref[I], port, d, n); if (hp_open && r > 0 && d) for (int i = 0; i < r; i++) d[i].reportNum = 0; return r; }
HT(0) HT(1) HT(2) HT(3)
static void hp_hooks(void) {
  static const unsigned cn[10] = { 0xA9C3CED6, 0x67E7AB83, 0x15F81E8C, 0xC4226A3E, 0xA59454D3, 0xE2D99296, 0x860BF292, 0xA7178860, 0x104ED1A7, 0x15F96FB0 };
  void *cf[10] = { hc0_p, hc1_p, hc2_p, hc3_p, hc4_p, hc5_p, hc6_p, hc7_p, hc8_p, hc9_p };
  static const unsigned tn[4] = { 0xFF082DF0, 0x169A1D58, 0x3AD3D0A1, 0x39401BEA };
  void *tf[4] = { ht0_p, ht1_p, ht2_p, ht3_p };
  unsigned okc = 0, okt = 0;
  for (int i = 0; i < 10; i++) { hc_h[i] = taiHookFunctionImport(&hc_ref[i], "SceShell", TAI_ANY_LIBRARY, cn[i], cf[i]); if (hc_h[i] >= 0) okc |= 1u << i; }
  for (int i = 0; i < 4; i++) { ht_h[i] = taiHookFunctionImport(&ht_ref[i], "SceShell", TAI_ANY_LIBRARY, tn[i], tf[i]); if (ht_h[i] >= 0) okt |= 1u << i; }
  say("home panel on; shell pad hooks (bits) ", okc); say("  shell touch hooks (bits) ", okt);
}
static void hp_unhook(void) {
  for (int i = 0; i < 10; i++) if (hc_h[i] >= 0) taiHookRelease(hc_h[i], hc_ref[i]);
  for (int i = 0; i < 4; i++) if (ht_h[i] >= 0) taiHookRelease(ht_h[i], ht_ref[i]);
}
static int running_game(char *tid, SceUID *pid, int *home);
static int still_alive(const char *tid, SceUID pid);
/* one Home press fires both detectors (event 8, then the PS burst ~0.1 s later): a second press counts after 1 s only */
static void hp_press(const char *why) {
  if (hp_open) { if (now_ms() - hp_t0 > 1000) hp_cancel = 1; return; }
  if (hp_busy() || hp_req) return;
  hp_req = 1; put("home: "); put(why); put("\n");
}
static unsigned hp_game_at, hp_no_at; static int hp_no_retry;   /* 17/12: the panel opens at the release of Home, the shell has paused the game at the press: a game in front up to 1 s ago counts */
static int hp_game_recent(void) { return game_active() || (hp_game_at && now_ms() - hp_game_at < 1000); }
static void hp_tick(void) {
  if (!hp_on) return;
  if (game_active()) hp_game_at = now_ms();
  { static int ga_prev; int ga = game_active();                /* a game comes to the front: kfreeze composes its panel ahead */
    if (ga && !ga_prev) { char t[16]; SceUID pp; int hh; if (running_game(t, &pp, &hh)) { sceClibStrncpy(hp_last_tid, t, 15); hp_last_tid[15] = 0; hp_last_pid = pp; kfreezeHome(6, t); } }
    ga_prev = ga; }
  { static unsigned plast; int pc = kfreezeHome(10, 0); if (pc >= 0 && ((unsigned)pc >> 16) != plast) { plast = (unsigned)pc >> 16; say("PS release, ms held ", (unsigned)pc & 0xffff); } }
  { static int kinit; static unsigned klast; int c = kfreezeHome(9, 0);       /* Home presses counted by the kernel */
    if (c >= 0) { if (!kinit) { kinit = 1; klast = (unsigned)c; } else if ((unsigned)c != klast) { klast = (unsigned)c; say("kernel PS press, count ", klast); say("  presses<<16 | last press ms ", (unsigned)kfreezeHome(10, 0)); say("  game in front / ms since ", (game_active() << 31) | (hp_game_at ? (now_ms() - hp_game_at) & 0xffffff : 0xffffff)); if (hp_open || hp_game_recent()) hp_press("kernel PS"); } } }
  if (hp_pad_ps) { hp_pad_ps = 0; say("pad PS press, count ", hp_ps_seen); if (game_active()) hp_press("pad PS"); }
  if (!hp_open && !hp_req && now_ms() - hp_adopt_off > 1000) { int ks = kfreezeHome(12, 0); if (ks == 1 || ks == 2) { hp_req = 1; put("home: kernel panel adopted\n"); } }   /* never leave a kernel-opened panel without its answer reader */
  if (hp_req && !hp_open) {
    hp_req = 0; int home = 0;
    if (!running_game(hp_tid, &hp_pid, &home)) {
      if (!hp_last_tid[0]) { char kt[16]; if (kfreezeHome(13, kt) == 0) { kt[15] = 0; sceClibStrncpy(hp_last_tid, kt, 15); hp_last_tid[15] = 0; hp_last_pid = 0; put("home: game told by kfreeze: "); put(kt); put("\n"); } }
      if (hp_last_tid[0] && still_alive(hp_last_tid, hp_last_pid)) { sceClibStrncpy(hp_tid, hp_last_tid, 15); hp_tid[15] = 0; hp_pid = hp_last_pid; put("home: game from memory\n"); }
      else { int kp = kfreezeHome(16, 0); char nm[32]; sceClibMemset(nm, 0, sizeof(nm));   /* 17/12: the kernel knows the game's pid */
        if (kp > 0 && sceAppMgrGetNameById(kp, nm) >= 0 && nm[0]) { sceClibStrncpy(hp_tid, nm, 15); hp_tid[15] = 0; hp_pid = kp; put("home: game from the kernel pid: "); put(hp_tid); put("\n"); }
        else { put("home: no game found, kernel panel closed\n"); if (kfreezeHome(12, 0) >= 1) kfreezeHome(5, 0); hp_adopt_off = now_ms(); return; } } }
    hp_open = 1;                                              /* the shell is blind from now on */
    int kst = kfreezeHome(12, 0); int r = kst >= 1 ? 0 : kfreezeHome(1, hp_tid);   /* 17/12: the kernel may have opened it itself at the press */
    if (kst >= 1) put("home: opened by the kernel\n");
    if (r < 0) { hp_open = 0; say("home: kfreeze refused ", (unsigned)r); return; }
    hp_sel = 0; hp_cancel = 0; hp_t0 = now_ms();
    SceCtrlData pd; sceClibMemset(&pd, 0, sizeof(pd)); sceCtrlPeekBufferPositive(0, &pd, 1); hp_prev = pd.buttons;
    put("home: panel open for "); put(hp_tid); put("\n");
    return;
  }
  if (hp_yes_at && (file_exists(VX_READY) || now_ms() - hp_yes_at > 8000)) {
    say(file_exists(VX_READY) ? "home: VitaXMB ready after ms " : "home: no VitaXMB ready in ms ", now_ms() - hp_yes_at);
    hp_yes_at = 0; kfreezeHome(4, 0);
  }
  if (hp_no_at && !game_active() && !hp_no_retry && now_ms() - hp_no_at > 1000) {
    hp_no_retry = 1; char uri[48]; const char *pre = "psgm:play?titleid="; int k = 0; while (pre[k]) { uri[k] = pre[k]; k++; } for (int i = 0; hp_tid[i] && k < 47; i++) uri[k++] = hp_tid[i]; uri[k] = 0;
    say("home: no, game still away after 1 s, asked again ", (unsigned)TAI_CONTINUE(int, UriLaunch_ref, 0x20000, uri)); }
  if (hp_no_at && game_active()) { say("home: no, game in front after ms ", now_ms() - hp_no_at); hp_no_at = 0; kfreezeHome(7, 0); }
  { static int linit; static unsigned llast; int lc = kfreezeHome(11, 0);   /* a long Home press: the panel goes, the shell shows its quick menu */
    if (lc >= 0) { if (!linit) { linit = 1; llast = (unsigned)lc; } else if ((unsigned)lc != llast) { llast = (unsigned)lc; put("home: long press\n");
      if (hp_open) { hp_open = 0; hp_done_at = 0; kfreezeHome(5, 0); put("home: panel closed for the quick menu\n"); } } } }
  if (!hp_open) return;
  SceCtrlData pd; sceClibMemset(&pd, 0, sizeof(pd)); sceCtrlPeekBufferPositive(0, &pd, 1);
  unsigned nw = pd.buttons & ~hp_prev; hp_prev = pd.buttons;
  int choice = -1;
  if (nw & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT | SCE_CTRL_UP | SCE_CTRL_DOWN)) { hp_sel = !hp_sel; kfreezeHome(hp_sel ? 2 : 1, 0); }
  if (nw & SCE_CTRL_CROSS) choice = hp_sel;
  if ((nw & SCE_CTRL_CIRCLE) || hp_cancel) choice = 0;
  if (choice < 0 && now_ms() - hp_t0 > 55000) { choice = 0; put("home: no answer in 55 s\n"); }
  if (choice < 0) return;
  { unsigned tw = now_ms(), tr0 = now_ms();               /* 17/12: Cross still held reached the game when it resumed (a cut-scene started): wait for the release */
    do { sceClibMemset(&pd, 0, sizeof(pd)); sceCtrlPeekBufferPositive(0, &pd, 1); if (!(pd.buttons & (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE))) break; sceKernelDelayThread(10000); } while (now_ms() - tw < 1500);
    if (hp_cancel) {                                         /* 17/12: answered with Home: wait for its release too (the shell acts on it), then 150 ms */
      unsigned th = now_ms();
      while (kfreezeHome(14, 0) == 1 && now_ms() - th < 800) sceKernelDelayThread(10000);   /* Home still down (kernel) */
      sceKernelDelayThread(150000);
      say("home: answered with Home, ms to its release + 150 ", now_ms() - th); }
    say("home: answer, ms to button release ", now_ms() - tr0); }
  if (choice == 0) {
    hp_after_yes = 0;
    char uri[48]; const char *pre = "psgm:play?titleid="; int k = 0; while (pre[k]) { uri[k] = pre[k]; k++; } for (int i = 0; hp_tid[i] && k < 47; i++) uri[k++] = hp_tid[i]; uri[k] = 0;
    int r = TAI_CONTINUE(int, UriLaunch_ref, 0x20000, uri);
    kfreezeHome(0, 0);
    say("home: no, game resumed ", (unsigned)r); hp_no_at = now_ms(); hp_no_retry = 0;
  } else {
    kfreezeHome(3, 0); hp_after_yes = 1;
    lastLaunch = now_ms();                                    /* the "app destroyed" path must not launch VitaXMB a second time */
    int r = sceAppMgrDestroyOtherApp(); say("home: yes, close the game ", (unsigned)r);
    unsigned t = now_ms();
    while (still_alive(hp_tid, hp_pid) && now_ms() - t < 6000) sceKernelDelayThread(20000);
    say("home: game gone after ms ", now_ms() - t);
    lastLaunch = now_ms();
    r = TAI_CONTINUE(int, UriLaunch_ref, 0x20000, VX_URI);
    if (r < 0) { sceKernelDelayThread(250000); r = TAI_CONTINUE(int, UriLaunch_ref, 0x20000, VX_URI); }
    say("home: VitaXMB launch ", (unsigned)r);
    sceIoRemove(VX_READY); hp_yes_at = now_ms();             /* VitaXMB writes VX_READY with its first frame: then the panel goes */
  }
  hp_open = 0; hp_done_at = now_ms();
}
static char p_armed[16]; static SceUID p_pid; static int p_from_vx, p_gone; static unsigned p_req_at;
/* a game launch from VitaXMB is under way and the kfreeze kernel module is active (it shows its own screen until the game draws) */
static unsigned kf_game_launch(void) {
  if (!file_exists("ux0:data/kfreeze/active")) return 0;
  return file_exists(REQ_FILE) || (p_req_at && now_ms() - p_req_at < 20000);
}
static void poll_tick(void) {
  if (!ready || file_exists(DISABLE_FILE) || !vx_installed()) return;
  char tid[16]; SceUID pid = -1; int home;
  if (file_exists(REQ_FILE)) { p_req_at = now_ms() ? now_ms() : 1; sceIoRemove(REQ_FILE); put("poll: launch.req taken\n"); }
  int game = running_game(tid, &pid, &home);
  if (home) verify_at = 0;                                          /* VitaXMB is up: the launch worked */
  if (verify_at && now_ms() >= verify_at) {
    verify_at = 0;
    /* safety net only: VitaXMB counts as started when it is in the app list, under that name (still starting) or signalled ready */
    if (!home && !game && !launch_req && !app_running(VX_TID) && !file_exists(VX_READY) && !file_exists(RET_OFF)) { put("poll: VitaXMB not running after the launch, launching again\n"); cover_request(8000); launch_schedule("verify", 0); }
  }
  if (game) {
    if (sceClibStrncmp(p_armed, tid, 16)) {
      sceClibMemcpy(p_armed, tid, sizeof(p_armed));
      p_from_vx = p_req_at && now_ms() - p_req_at < 60000;
      put("poll: game appeared, from VitaXMB: "); put(p_from_vx ? "yes\n" : "no\n");
    }
    p_pid = pid; p_gone = 0; return;
  }
  if (home) { p_armed[0] = 0; p_gone = 0; return; }
  if (!p_armed[0]) return;
  if (still_alive(p_armed, p_pid)) { p_gone = 0; return; }
  int settle = (!sceClibStrncmp(p_armed, "RETROLNCR", 9) || !sceClibStrncmp(p_armed, "PSPEMUCFW", 9)) ? 24 : 6;
  if (++p_gone < settle) return;
  p_armed[0] = 0; p_gone = 0;
  if (!p_from_vx || file_exists(RET_OFF)) return;
  if (launch_req || now_ms() - lastLaunch < 6000) return;           /* the Destroy hook already is on it */
  lastLaunch = now_ms(); verify_n = 0;
  put("poll: armed game ended and no relaunch yet: hide and launch\n");
  cover_request(15000);
  launch_schedule("poll relaunch", 0);
}

/* An app (not VitaXMB) was destroyed: the shell would now show LiveArea. Start VitaXMB instead.
 * The disable file stops it; at most one launch per 3 s. */

/* ---- skip the lock screen (optional, flag file LOCK_FLAG; VitaXMB's "Skip Lock Screen") ----
 * The same patch as NoLockScreen: two calls in SceShell are made to answer "true", at boot and after standby. The sites are
 * found by their byte pattern and nothing is patched unless both are found exactly once. LOCK_PENDING exists for the first
 * 40 s: if it is still there at the next start the shell did not survive, and the feature switches itself off. */
#define LOCK_FLAG LOGDIR "/nolockscreen"
#define LOCK_PENDING LOGDIR "/nolockscreen.pending"
#define LOCK_STRIKE LOGDIR "/nolockscreen.strike"
static SceUID lock_h[NOLOCKSCREEN_PATCH_COUNT] = { -1, -1 };
static volatile int lock_pending;
static void lock_release(void) {
  for (int i = 0; i < NOLOCKSCREEN_PATCH_COUNT; i++)
    if (lock_h[i] >= 0) { taiInjectRelease(lock_h[i]); lock_h[i] = -1; }
}
static void lock_install(void) {
  if (file_exists(LOCK_PENDING)) {
    sceIoRemove(LOCK_PENDING);
    sceIoRemove(LOCK_STRIKE);
    put("nolockscreen.pending found (cut start?): kept on (18/12: holding L at power-on is the way out)\n");
  }
  if (!file_exists(LOCK_FLAG) || file_exists(DISABLE_FILE)) return;
  if (!text_base && !shell_bases()) { put("lock screen: SceShell not found\n"); return; }
  SceKernelModuleInfo mi; mi.size = sizeof(mi);
  uint32_t off[NOLOCKSCREEN_PATCH_COUNT];
  if (sceKernelGetModuleInfo(shell_modid, &mi) < 0 ||
      nolockscreen_find_patch_offsets(mi.segments[0].vaddr, mi.segments[0].filesz, off) < 0) {
    put("lock screen: pattern not found, not patched\n");
    return;
  }
  { SceUID pf = sceIoOpen(LOCK_PENDING, SCE_O_WRONLY | SCE_O_CREAT, 0777); if (pf >= 0) sceIoClose(pf); lock_pending = 1; }
  static const unsigned char force_true[4] = { 0x01, 0x20, 0x00, 0xBF };      /* movs r0, #1; nop */
  for (int i = 0; i < NOLOCKSCREEN_PATCH_COUNT; i++) {
    lock_h[i] = taiInjectData(shell_modid, 0, off[i], force_true, sizeof(force_true));
    if (lock_h[i] < 0) { lock_release(); put("lock screen: patch refused (another plugin?)\n"); return; }
  }
  put("lock screen: skipped\n");
}

static int watchdog(SceSize args, void *argp) {
  (void)args; (void)argp;
  for (;;) {
    sceKernelDelayThread((vx_wait_until || pendingAt || launch_req) ? 20 * 1000 : 100 * 1000);      /* 20 ms while the cover waits for VitaXMB or a launch is due */
    { static unsigned pt_at; if (now_ms() - pt_at >= 300) { pt_at = now_ms(); poll_tick(); } }   /* about every 300 ms */
    if (lock_pending && (now_ms() >= 40000 || vxSeen)) {   /* 18/12: the start counts as good once VitaXMB is up, not after 40 s (restarts quickly) */ lock_pending = 0; sceIoRemove(LOCK_PENDING); sceIoRemove(LOCK_STRIKE); }
    DBG(if (ready && !cgd_done && now_ms() - readyAt > 1500) { cgd_done = 1; cgd_install(); })
    DBG(cgd_flush(); hl_flush();)
    if (launch_req && fr_h < 0) do_launch();
    { SceUID af = sceIoOpen(ADR_FLAG, SCE_O_RDONLY, 0);
      if (af >= 0) { sceIoClose(af); sceIoRemove(ADR_FLAG); adr_until = now_ms() + 30000; put("adrenaline launch flagged: no cover for 30 s\n"); } }
    if (psconfirm_clear_at && now_ms() >= psconfirm_clear_at) { psconfirm_clear_at = 0; sceIoRemove(PSCONFIRM_RUN); put("psconfirm: shell survived 8 s, guard cleared\n"); }
    if (probe_marker && now_ms() >= 40000) { probe_marker = 0; sceIoRemove(PROBE_RUN); put("probes survived 40 s, guard cleared\n"); }
    /* Early boot launch (optional, file EARLY_FLAG holds the time in ms, default 8000). Launching at
     * 5 s crashed the system 4 times, AutoBoot's 10.6 s is fine. EARLY_PENDING is written before the
     * launch and removed when an app activates; if it is found at start the last try died, so the
     * feature switches itself off. */
    if (!early_done && !early_dead && ready && !vxSeen && vx_installed()) {
      SceUID ef = sceIoOpen(EARLY_FLAG, SCE_O_RDONLY, 0);
      if (ef < 0) early_done = 1;
      else {
        char nb[16]; int n = sceIoRead(ef, nb, 15); sceIoClose(ef);
        int rel = n > 0 && nb[0] == 'r';                       /* "r1500": that long after the shell's ready event, whatever the clock says */
        int evm = n > 0 && nb[0] == 'e';                       /* "e300": that long after shell event 0x12 (start-up finished); 8 s after ready if it never comes */
        unsigned at = 0; for (int i = rel || evm; i < n && nb[i] >= '0' && nb[i] <= '9'; i++) at = at * 10 + (nb[i] - '0');
        if (!rel && !evm && !at) at = 8000;
        int go = evm ? ((boot12At && now_ms() >= boot12At + at) || now_ms() >= readyAt + 8000)
                     : (rel ? now_ms() >= readyAt + at : now_ms() >= at);
        if (go) {
          if (evm) say(boot12At ? "early launch after 0x12, ms " : "early launch: no 0x12 in 8 s, ms ", now_ms());
          early_done = 1;
          SceUID pf = sceIoOpen(EARLY_PENDING, SCE_O_WRONLY | SCE_O_CREAT, 0777);
          if (pf >= 0) sceIoClose(pf);
          put("early launch\n");
          cover_request(15000);                 /* black until VitaXMB has drawn its first frame (vx_wait_arm in do_launch) */
          launch_schedule("early", 0);          /* started from the shell's main thread by the frame hook */
          if (fr_h < 0) do_launch();            /* no frame hook: this thread starts it, as before */
        }
      }
    }
    if (cover_want && !covering) {
      cover_want = 0;
      if (adr_until && now_ms() < adr_until) { put("cover skipped (adrenaline)\n"); goto nocover; }
      if (kf_game_launch() || hp_busy()) { put("cover skipped (kfreeze shows its screen during the game launch)\n"); goto nocover; }
      SceUID cf = sceIoOpen(COVER_FLAG, SCE_O_RDONLY, 0), df = sceIoOpen(DISABLE_FILE, SCE_O_RDONLY, 0);
      if (cf >= 0) sceIoClose(cf);
      if (df >= 0) sceIoClose(df);
      if (cf >= 0 && df < 0 && vx_installed()) {
        SceUID pf = sceIoOpen(COVER_PENDING, SCE_O_WRONLY | SCE_O_CREAT, 0777);
        if (pf >= 0) sceIoClose(pf);
        if (paint_mode) { paint_on = 1; covering = 1; put("cover on (paint)\n"); }
        else { scePowerRequestDisplayOff(); covering = 1; put("cover on\n"); }
      }
    }
    nocover:
    { int act = paint_active();
      if (act && !paint_was) { paint_was = 1; pc_win[0] = pc_win[1] = pc_win[2] = 0; pc_painted = pc_bad = 0;
        SceUID f = sceIoOpen(PAINT_PENDING, SCE_O_WRONLY | SCE_O_CREAT, 0777); if (f >= 0) sceIoClose(f); }
      if (!act && paint_was) { paint_was = 0; sceIoRemove(PAINT_PENDING);
        say("paint window: painted ", pc_painted); say("  calls in window ds0/ds1/ds2 ", (pc_win[0] << 20) | (pc_win[1] << 10) | pc_win[2]);
        say("  rejected ", pc_bad); say("  calls since start ds0 ", pc_calls[0]); say("  ds1 ", pc_calls[1]); say("  ds2 ", pc_calls[2]);
        say("  last fb which ", pl_which); say("  w ", pl_w); say("  h ", pl_h); say("  pitch ", pl_pitch); say("  fmt ", pl_fmt); say("  base ", pl_base);
        say("  sf calls B ", sf_calls[0]); say("  sf calls E ", sf_calls[1]); say("  sf calls UB ", sf_calls[2]); say("  sf calls UE ", sf_calls[3]);
        say("  sf b0 ", sf_b0); say("  sf b1 ", sf_b1); say("  sf stride ", sf_stride); say("  sf w ", sf_w); say("  sf h ", sf_h_); say("  sf idx ", sf_idx); say("  sf size ", sf_size); } }
    if (vx_wait_until) {                                   /* VitaXMB was started under the cover: wait for its first frame */
      if (file_exists(VX_READY)) vx_wait_end(1);
      else if (now_ms() >= vx_wait_until) vx_wait_end(0);
    }
    if (covering && ((release_at && now_ms() >= release_at) || now_ms() >= cover_until)) {
      if (paint_mode) { paint_tail_until = now_ms() + PAINT_TAIL; paint_on = 0; } else scePowerRequestDisplayOn();
      covering = 0; release_at = 0; sceIoRemove(COVER_PENDING); put("cover off\n");
    }
    if (decideAt && now_ms() >= decideAt) {
      unsigned t = now_ms(); int c = 0;
      for (int i = 0; i < 8; i++) { if (fresh_t[i] && t - fresh_t[i] < 400) c++; fresh_t[i] = 0; }
      decideAt = 0;
      /* 3+ fresh-id lookups within ~40 ms is the shell building LiveArea for a PS press (a launch makes
       * exactly one). With a game running, ask the shell's own "close the game?" dialog instead. */
      if (c >= 3) {
        if (game_active() && hp_on) hp_press("PS burst"); if (game_active()) { put("PS burst with a game running\n"); psconfirm_pending = 1; if (!psAt) psAt = now_ms() + 300; }   /* 15/12: this detector is the one that fires on his console */
        else put("PS burst, no game running\n");
      }
      else cover_request(25000);
    }
    hp_tick();
    if (psAt && now_ms() >= psAt) {
      psAt = 0;
      SceUID qf = sceIoOpen(PSQUIT_FLAG, SCE_O_RDONLY, 0), df2 = sceIoOpen(DISABLE_FILE, SCE_O_RDONLY, 0);
      if (qf >= 0) sceIoClose(qf);
      if (df2 >= 0) sceIoClose(df2);
      if (qf >= 0 && df2 < 0 && vx_installed()) {
        put("PS press in an app: launching VitaXMB (system asks to close the game)\n");
        psLaunchedAt = now_ms();
        int r = TAI_CONTINUE(int, UriLaunch_ref, 0x20000, VX_URI);
        char line[40], tmp[12]; int p = 0;
        const char *m = "ps launch result "; for (int i = 0; m[i]; i++) line[p++] = m[i];
        hex8(tmp, (unsigned)r); for (int i = 0; i < 8; i++) line[p++] = tmp[i];
        line[p++] = '\n'; line[p] = 0; put(line);
      }
    }
    unsigned pa = pendingAt;
    if (!pa || now_ms() < pa) continue;
    pendingAt = 0;
    if (now_ms() - lastLaunch < 3000) continue;
    if (psLaunchedAt && now_ms() - psLaunchedAt < 30000) { put("exit after PS prompt: system opens VitaXMB itself\n"); continue; }
    SceUID d = sceIoOpen(DISABLE_FILE, SCE_O_RDONLY, 0);
    if (d >= 0) { sceIoClose(d); continue; }
    if (!vx_installed()) { put("app destroyed: VitaXMB not installed, no launch\n"); continue; }
    lastLaunch = now_ms();
    put("app destroyed: launching VitaXMB\n");
    vx_wait_arm();
    int r = TAI_CONTINUE(int, UriLaunch_ref, 0x20000, VX_URI);
    if (r < 0) { vx_wait_until = 0; launch_tries = 0; launch_schedule("retry after destroy", 200); }      /* AppMgr can still be busy with the old app */
    char line[40], tmp[12]; int p = 0;
    const char *m = "launch result "; for (int i = 0; m[i]; i++) line[p++] = m[i];
    hex8(tmp, (unsigned)r); for (int i = 0; i < 8; i++) line[p++] = tmp[i];
    line[p++] = '\n'; line[p] = 0; put(line);
  }
  return 0;
}

int module_start(SceSize args, const void *argp) {
  (void)args; (void)argp;
  sceIoMkdir(LOGDIR, 0777);
  put("-- NoLiveArea tracer started\n");
  /* Rescue (15/12): L and R held while the console starts = the plugin does nothing this boot, the stock Vita menu comes up
   * (no early launch, no black cover, no lock-screen patch). Read a few times: the buttons are sampled once the shell loads us. */
  { SceCtrlData pd; int held = 0;
    for (int i = 0; i < 5 && !held; i++) {
      sceClibMemset(&pd, 0, sizeof(pd));
      if (sceCtrlPeekBufferPositive(0, &pd, 1) >= 0 && (pd.buttons & (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER)) == (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER)) held = 1;
      else sceKernelDelayThread(20 * 1000);
    }
    if (held) { put("rescue: L+R held at start, plugin off for this boot\n"); return SCE_KERNEL_START_SUCCESS; } }
  sceIoRemove(VX_READY);                      /* never take a signal left by an earlier session */
  { SceUID cp = sceIoOpen(PSCONFIRM_RUN, SCE_O_RDONLY, 0);
    if (cp >= 0) { sceIoClose(cp); sceIoRemove(PSCONFIRM_RUN); sceIoRemove(PSCONFIRM_FLAG);
      put("psconfirm.run found: the last confirm-dialog call killed the shell, psconfirm disabled\n"); } }
  /* general probe guard: PROBE_RUN exists from boot until the shell has survived 40 s. If it is
   * still there now, the last boot died with probes armed, so every probe flag is deleted. */
  { SceUID rp = sceIoOpen(PROBE_RUN, SCE_O_RDONLY, 0);
    if (rp >= 0) { sceIoClose(rp); sceIoRemove(PROBE_RUN);
      sceIoRemove(CGD_FLAG); sceIoRemove(HOOKLAUNCH_FLAG); sceIoRemove(JOB_FLAG); sceIoRemove(DLG_FLAG); sceIoRemove(MAPROOT_FLAG); sceIoRemove(MODMAP_FLAG);
      put("probe.run found: last boot died with probes armed, ALL probe flags deleted\n"); } }
  { const char *flags[6] = { CGD_FLAG, JOB_FLAG, DLG_FLAG, MAPROOT_FLAG, MODMAP_FLAG, HOOKLAUNCH_FLAG }; int any = 0;
    for (int i = 0; i < 6; i++) { SceUID q = sceIoOpen(flags[i], SCE_O_RDONLY, 0); if (q >= 0) { sceIoClose(q); any = 1; } }
    if (any) { SceUID m = sceIoOpen(PROBE_RUN, SCE_O_WRONLY | SCE_O_CREAT, 0777); if (m >= 0) { sceIoClose(m); probe_marker = 1; } } }
  { SceUID jp = sceIoOpen(JOB_PENDING, SCE_O_RDONLY, 0);
    if (jp >= 0) { sceIoClose(jp); sceIoRemove(JOB_PENDING); sceIoRemove(JOB_FLAG);
      put("job.pending found: last hookjob install died, hooks disabled\n"); } }
  { SceUID dp = sceIoOpen(DLG_PENDING, SCE_O_RDONLY, 0);
    if (dp >= 0) { sceIoClose(dp); sceIoRemove(DLG_PENDING); sceIoRemove(DLG_FLAG);
      put("dlg.pending found: last hookdlg install died, hook disabled\n"); } }
  { SceUID ep = sceIoOpen(EARLY_PENDING, SCE_O_RDONLY, 0);
    if (ep >= 0) { sceIoClose(ep); sceIoRemove(EARLY_PENDING);
      /* the last early launch died. A time below 8 s was an experiment: fall back to the proven 8000 ms once; otherwise switch it off */
      char nb[16]; int n = 0; SceUID ef = sceIoOpen(EARLY_FLAG, SCE_O_RDONLY, 0);
      if (ef >= 0) { n = sceIoRead(ef, nb, 15); sceIoClose(ef); }
      int rel = n > 0 && nb[0] == 'r';
      unsigned at = 0; for (int i = rel; i < n && nb[i] >= '0' && nb[i] <= '9'; i++) at = at * 10 + (nb[i] - '0');
      if (rel || (at && at < 8000)) {
        SceUID wf = sceIoOpen(EARLY_FLAG, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
        if (wf >= 0) { sceIoWrite(wf, "8000", 4); sceIoClose(wf); }
        put("early.pending found: an early launch before 8 s died, back to 8000 ms\n");
      } else put("early.pending found: kept on at 8000 ms (18/12: holding L at power-on is the way out)\n"); } }
  { SceUID hp = sceIoOpen(HIDE_PENDING, SCE_O_RDONLY, 0);
    if (hp >= 0) { sceIoClose(hp); sceIoRemove(HIDE_PENDING); hv_dead = 1;
      put("hide.pending found: last run ended hidden, hides limited to 8 s this boot\n"); } }
  { SceUID pf = sceIoOpen(COVER_PENDING, SCE_O_RDONLY, 0);
    if (pf >= 0) { sceIoClose(pf); sceIoRemove(COVER_PENDING); cover_dead = 1;
      put("cover pending found: last run ended covered, covers limited to 8 s this boot\n"); } }
  ev_hook = taiHookFunctionImport(&ev_ref, "SceShell", 0xA6605D6F, 0x15AC8C52, ev_patched);
  { SceUID hf = sceIoOpen(HOME_FLAG, SCE_O_RDONLY, 0); if (hf >= 0) { sceIoClose(hf); hp_on = 1; hp_hooks(); } }
  HK(Activate, 0x8AF17416, 0x43631508); HK(Deactivate, 0x8AF17416, 0xFFA093D9);
  HK(Destroy, 0x8AF17416, 0x54368A0B);
#ifdef NLA_DEBUG
  HK(LiveBoard, 0x8AF17416, 0x389F048D);
  HK(LaunchShell, 0xA6605D6F, 0xA1D43805); HK(LaunchName2, 0xA6605D6F, 0x42945D67);
  HK(Quit, 0x8AF17416, 0x0DD747FB); HK(SuspendBg, 0x8AF17416, 0x5BCF6927);
  HK(ResumeBg, 0x8AF17416, 0x64DD4321); HK(LaunchCancel, 0x8AF17416, 0x5369BC0A);
  HK(LaResult, 0x8AF17416, 0x5CF3BA39); HK(OverwriteParam, 0xA6605D6F, 0xEC1FDACE);
  HK(LaunchUri2, 0xA6605D6F, 0x0ED6AF54); HK(DestroyOther, 0x8AF17416, 0x5420D23C);
  HK(Event, 0xA6605D6F, 0xCFAD5A3A);
#endif
  Stat_h = taiHookFunctionImport(&Stat_ref, "SceShell", 0xA6605D6F, 0x47958DE5, Stat_p);
  put(Stat_h >= 0 ? "hook Stat ok\n" : "hook Stat FAILED\n");
  HK(UriLaunch, 0xA6605D6F, 0x003C634F);
#ifdef NLA_DEBUG
  dlg_install();
  job_install();
  hl_install();
#endif
  fr_install();
  lock_install();
  { SceUID pp = sceIoOpen(PAINT_PENDING, SCE_O_RDONLY, 0);
    if (pp >= 0) { sceIoClose(pp); sceIoRemove(PAINT_PENDING); sceIoRemove(PAINT_FLAG); put("paint.pending found: last painted window died, paint mode switched off\n"); } }
  if (file_exists(PAINT_FLAG)) {
    ds_h[0] = taiHookFunctionImport(&ds_ref[0], "SceShell", TAI_ANY_LIBRARY, 0xF51523CB, ds0_p);   /* _sceDisplaySetFrameBuf */
    ds_h[1] = taiHookFunctionImport(&ds_ref[1], "SceShell", TAI_ANY_LIBRARY, 0x7A410B64, ds1_p);   /* sceDisplaySetFrameBuf */
    ds_h[2] = taiHookFunctionImport(&ds_ref[2], "SceShell", TAI_ANY_LIBRARY, 0x7A8CB78E, ds2_p);   /* _sceDisplaySetFrameBufInternal */
    say("paint hooks ds0 ", (unsigned)ds_h[0]); say("paint hooks ds1 ", (unsigned)ds_h[1]); say("paint hooks ds2 ", (unsigned)ds_h[2]);
    sf_h[0] = taiHookFunctionImport(&sf_ref[0], "SceShell", 0x32A0442E, 0x72067C6B, sfB_p);   /* sceSharedFbBegin */
    sf_h[1] = taiHookFunctionImport(&sf_ref[1], "SceShell", 0x32A0442E, 0xFC5A62B6, sfE_p);   /* sceSharedFbEnd */
    sf_h[2] = taiHookFunctionImport(&sf_ref[2], "SceShell", 0x32A0442E, 0xF9754AD9, sfUB_p);  /* sceSharedFbUpdateProcessBegin */
    sf_h[3] = taiHookFunctionImport(&sf_ref[3], "SceShell", 0x32A0442E, 0x565A9AB6, sfUE_p);  /* sceSharedFbUpdateProcessEnd */
    for (int i = 0; i < 4; i++) say("paint hooks sf ", ((unsigned)i << 28) | ((unsigned)sf_h[i] & 0x0fffffff));
    paint_mode = ds_h[0] >= 0 || ds_h[1] >= 0 || ds_h[2] >= 0 || (sf_h[0] >= 0 && sf_h[1] >= 0);
    put(paint_mode ? "mode: paint\n" : "paint: no display import hooked, black cover kept\n");
  }
  hv_mode = (fr_h >= 0 && file_exists(HIDE_MODE_FLAG));
  put(hv_mode ? "mode: hide the shell picture\n" : "mode: black screen cover (display off)\n");
  /* cgd_install() is deferred to the watchdog thread (after the shell is ready): the shell loads
   * common_gui_dialog itself, so its imports are not resolved yet while this module starts. */
  { SceUID jt = sceKernelCreateThread("NoLiveAreaJingle", jingle_thread, 0x10000100, 0x4000, 0, 0, NULL); if (jt >= 0) sceKernelStartThread(jt, 0, NULL); }
  SceUID th = sceKernelCreateThread("NoLiveAreaWD", watchdog, 0x10000100, 0x4000, 0, 0, NULL);
  if (th >= 0) sceKernelStartThread(th, 0, NULL);
  put(th >= 0 ? "watchdog started\n" : "watchdog FAILED\n");
  return SCE_KERNEL_START_SUCCESS;
}
int module_stop(SceSize args, const void *argp) {
  if (hp_on) hp_unhook();
  (void)args; (void)argp;
  if (ev_hook >= 0) taiHookRelease(ev_hook, ev_ref);
  lock_release();
  return SCE_KERNEL_STOP_SUCCESS;
}
