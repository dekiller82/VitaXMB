/* ---- quit panel (optional, flag file QP_FLAG; VitaXMB's "Quit Game Panel") ----
 * The PS button in a game shows the PSP's "quit the game?" question over the paused game instead of the LiveArea.
 * No kernel plugin is needed: the shell's picture is a layer over the game's, and the shell hands every finished frame to the
 * display itself. Those calls are hooked here (this module runs inside the shell), and while the panel is open each frame is
 * replaced by ours just before it is shown: see-through black over the game, with the picture VitaXMB drew in the middle.
 *   No:  the game is started again by its URI, which resumes it, and the frames stay empty until it is in front.
 *   Yes: the game is closed and VitaXMB started; the frames are black in between.
 * The PS press is recognised by what the shell does then: 3 or more lookups of new app ids within a moment (see fresh_note).
 * Safety: if no frame could be drawn, or nobody answers for a minute, the panel goes and the LiveArea is there as always.
 * QP_PENDING exists while the hooks are new and while a panel's first frames are drawn; found at start, the shell did not
 * survive that, and the feature switches itself off.
 * The way the game is resumed and closed, the blocked shell buttons and the wait for the button's release follow Asaplecto's
 * Home panel (VitaXMB pull request 12), which draws through a kernel plugin instead. */
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/display.h>
#include <psp2/kernel/sysmem.h>
#include "quitpanel_format.h"

#define QP_FLAG LOGDIR "/quitpanel"
#define QP_IMAGE LOGDIR "/quitpanel.bin"
#define QP_PENDING LOGDIR "/quitpanel.pending"
#define QP_GUARD_MS 40000                /* the shell counts as started well after this long */
#define QP_NO_FRAME_MS 1000              /* no frame drawn in this time: give up */
#define QP_IDLE_MS 60000
#define QP_TAIL_MS 700                   /* the shell still moves its picture away for a moment after an app came to the front */

enum { QP_OFF, QP_ASK, QP_RESUME, QP_CLOSE };
static volatile int qp_phase;
static int qp_on;                        /* the hooks are in */
static int qp_broken;                    /* a panel stayed invisible: not tried again until the next start */
static volatile int qp_yes;              /* the cursor */
static volatile unsigned qp_painted, qp_rejected;
static volatile unsigned qp_front_at;    /* when the app we wait for came to the front, 0 = not yet */
static volatile unsigned qp_act_at;      /* the last time any app came to the front */
static volatile unsigned qp_game_at;     /* the last time a game was in front */
static SceUID qp_sema = -1;
static unsigned char *qp_file;           /* QP_FILE_SIZE bytes */
static int qp_loaded;
static uint32_t qp_lut[256];

static int qp_busy(void) { return qp_phase != QP_OFF; }

/* ---- drawing: called by the shell with a finished frame ---- */
static void qp_fill(uint32_t *p, int n, uint32_t c) { while (n--) *p++ = c; }
static void qp_paint(const SceDisplayFrameBuf *f) {
  int phase = qp_phase;
  if (phase == QP_OFF || !f || !f->base) return;
  if (f->pixelformat != SCE_DISPLAY_PIXELFORMAT_A8B8G8R8 || f->width != QP_W || f->height != QP_SCREEN_H || f->pitch < QP_W) { qp_rejected++; return; }
  uint32_t rest = phase == QP_ASK ? (uint32_t)QP_DIM_REST << 24 : phase == QP_CLOSE ? 0xFF000000u : 0;
  const unsigned char *src = qp_file + sizeof(QpHeader) + (qp_yes ? QP_W * QP_H : 0);
  for (int y = 0; y < QP_SCREEN_H; y++) {
    uint32_t *row = (uint32_t *)f->base + y * f->pitch;
    if (phase == QP_ASK && y >= QP_Y && y < QP_Y + QP_H) for (int x = 0; x < QP_W; x++) row[x] = qp_lut[*src++];
    else qp_fill(row, QP_W, rest);
  }
  qp_painted++;
}
/* the three ways to hand over a frame; which one this shell uses does not matter */
static tai_hook_ref_t qd_ref[3]; static SceUID qd_h[3] = { -1, -1, -1 };
static int qd0_p(const SceDisplayFrameBuf *f, int sync, void *opt) { qp_paint(f); return TAI_CONTINUE(int, qd_ref[0], f, sync, opt); }
static int qd1_p(const SceDisplayFrameBuf *f, int sync) { qp_paint(f); return TAI_CONTINUE(int, qd_ref[1], f, sync); }
static int qd2_p(int head, int index, const SceDisplayFrameBuf *f, void *opt) { qp_paint(f); return TAI_CONTINUE(int, qd_ref[2], head, index, f, opt); }

/* ---- while the panel is open the shell gets no buttons and no touch: its LiveArea is still there underneath ---- */
#define QP_NPAD 10
#define QP_NTOUCH 4
static tai_hook_ref_t qc_ref[QP_NPAD], qt_ref[QP_NTOUCH]; static SceUID qc_h[QP_NPAD], qt_h[QP_NTOUCH];
static int qp_pad(SceCtrlData *d, int r, uint32_t none) {
  if (qp_busy() && d) for (int i = 0; i < r; i++) { d[i].buttons = none; d[i].lx = d[i].ly = d[i].rx = d[i].ry = 128; }
  return r;
}
static int qp_touch(SceTouchData *d, int r) {
  if (qp_busy() && d) for (int i = 0; i < r; i++) d[i].reportNum = 0;
  return r;
}
#define QC(I, NONE) static int qc##I##_p(int port, SceCtrlData *d, int n) { return qp_pad(d, TAI_CONTINUE(int, qc_ref[I], port, d, n), NONE); }
QC(0, 0) QC(1, 0) QC(2, 0) QC(3, 0) QC(4, 0) QC(5, 0) QC(6, 0) QC(7, 0) QC(8, 0xFFFFFFFFu) QC(9, 0xFFFFFFFFu)
#define QT(I) static int qt##I##_p(SceUInt32 port, SceTouchData *d, SceUInt32 n) { return qp_touch(d, TAI_CONTINUE(int, qt_ref[I], port, d, n)); }
QT(0) QT(1) QT(2) QT(3)

/* ---- events from the other hooks ---- */
static void qp_app_front(unsigned id) {
  unsigned t = now_ms();
  qp_act_at = t ? t : 1;
  int phase = qp_phase;
  if (phase == QP_ASK) qp_phase = QP_OFF;                       /* something else brought an app to the front */
  else if ((phase == QP_RESUME && !is_vx(id)) || (phase == QP_CLOSE && is_vx(id))) qp_front_at = qp_act_at;
}
static void qp_ps_press(void) {
  if (!qp_on || qp_broken || qp_busy()) return;
  if (!game_active() && !(qp_game_at && now_ms() - qp_game_at < 1000)) return;      /* the shell may have paused the game already */
  if (qp_act_at && now_ms() - qp_act_at < 2000) return;         /* the game has only just come to the front */
  sceKernelSignalSema(qp_sema, 1);
}

/* ---- the panel's own thread ---- */
static void qp_guard(int on) {
  if (!on) { sceIoRemove(QP_PENDING); return; }
  SceUID f = sceIoOpen(QP_PENDING, SCE_O_WRONLY | SCE_O_CREAT, 0777);
  if (f >= 0) sceIoClose(f);
}
static int qp_load(void) {
  SceUID f = sceIoOpen(QP_IMAGE, SCE_O_RDONLY, 0);
  if (f < 0) return 0;
  int n = sceIoRead(f, qp_file, QP_FILE_SIZE);
  sceIoClose(f);
  return n == (int)QP_FILE_SIZE && ((QpHeader *)qp_file)->magic == QP_MAGIC;
}
static unsigned qp_buttons(void) {
  SceCtrlData pd;
  sceClibMemset(&pd, 0, sizeof(pd));
  sceCtrlPeekBufferPositive(0, &pd, 1);
  return pd.buttons;
}
/* Asks. 1 = Yes, 0 = No, -1 = the panel was taken away. */
static int qp_ask(void) {
  unsigned confirm = SCE_CTRL_CROSS, back = SCE_CTRL_CIRCLE;
  if (((QpHeader *)qp_file)->confirm_circle) { confirm = SCE_CTRL_CIRCLE; back = SCE_CTRL_CROSS; }
  qp_yes = 0; qp_painted = 0; qp_rejected = 0;
  qp_guard(1);
  unsigned opened = now_ms(), touched = opened, prev = qp_buttons();
  int guarded = 1, answer = -1;
  qp_phase = QP_ASK;
  while (qp_phase == QP_ASK) {
    sceKernelDelayThread(16000);
    unsigned t = now_ms(), b = qp_buttons(), pressed = b & ~prev;
    prev = b;
    if (guarded && qp_painted >= 10) { guarded = 0; qp_guard(0); }
    if (!qp_painted) {
      if (t - opened < QP_NO_FRAME_MS) continue;
      qp_broken = 1;
      say("quit panel: no frame drawn, switched off until the next start; frames refused ", qp_rejected);
      break;
    }
    if (pressed) touched = t;
    if (t - touched > QP_IDLE_MS) { put("quit panel: no answer\n"); break; }
    if (pressed & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT)) qp_yes = !qp_yes;
    if (pressed & confirm) { answer = qp_yes; break; }
    if (pressed & back) { answer = 0; break; }
  }
  if (guarded) qp_guard(0);
  if (qp_phase != QP_ASK) return -1;
  /* a button still held would reach the game */
  for (int i = 0; answer >= 0 && i < 150 && (qp_buttons() & (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE)); i++) sceKernelDelayThread(10000);
  return answer;
}
/* Keeps the shell covered until the app that was asked for is in front, or for limit_ms. VitaXMB is in front seconds before it has drawn
 * anything: after a Yes the cover also stays until its first picture (vx_wait_until, which ends by itself). */
static void qp_wait_front(unsigned limit_ms) {
  unsigned t0 = now_ms();
  while (now_ms() - t0 < limit_ms &&
         !(qp_front_at && now_ms() - qp_front_at >= QP_TAIL_MS && !(qp_phase == QP_CLOSE && vx_wait_until))) sceKernelDelayThread(16000);
}
static void qp_resume(const char *tid) {
  char uri[48];
  sceClibSnprintf(uri, sizeof(uri), "psgm:play?titleid=%s", tid);
  qp_front_at = 0;
  qp_phase = QP_RESUME;
  int r = TAI_CONTINUE(int, UriLaunch_ref, 0x20000, uri);
  say("quit panel: no, game resumed ", (unsigned)r);
  qp_wait_front(1500);
  if (qp_front_at) return;
  r = TAI_CONTINUE(int, UriLaunch_ref, 0x20000, uri);
  say("quit panel: game not in front yet, asked again ", (unsigned)r);
  qp_wait_front(1500);
}
static void qp_close(const char *tid, SceUID pid) {
  qp_front_at = 0;
  qp_phase = QP_CLOSE;
  lastLaunch = now_ms();                                          /* the other ways back to VitaXMB must not start it a second time */
  int r = sceAppMgrDestroyOtherApp();
  say("quit panel: yes, game closed ", (unsigned)r);
  unsigned t0 = now_ms();
  while (still_alive(tid, pid)) {
    if (now_ms() - t0 > 6000) { put("quit panel: the game does not close\n"); return; }
    lastLaunch = now_ms();
    sceKernelDelayThread(20000);
  }
  lastLaunch = now_ms(); verify_n = 0;
  launch_schedule("quit panel", 0);
  qp_wait_front(15000);
}
static int qp_thread(SceSize args, void *argp) {
  (void)args; (void)argp;
  int guarded = 1, was_active = 0;
  for (;;) {
    SceUInt timeout = 200 * 1000;
    int asked = sceKernelWaitSema(qp_sema, 1, &timeout) >= 0;
    if (guarded && now_ms() >= QP_GUARD_MS) { guarded = 0; qp_guard(0); }
    int active = game_active();
    if (active) qp_game_at = now_ms();
    if (active && !was_active) qp_loaded = file_exists(QP_FLAG) && qp_load();     /* VitaXMB may have changed it since the last game */
    was_active = active;
    if (!asked) continue;
    char tid[16]; SceUID pid = -1; int home;
    if (qp_loaded && !file_exists(DISABLE_FILE) && vx_installed() && running_game(tid, &pid, &home) && !home &&
        sceClibStrncmp(tid, "PSPEMUCFW", 9)) {                    /* Adrenaline is left alone, its kernel module has frozen the Vita before (see ADR_FLAG) */
      put("quit panel: open for "); put(tid); put("\n");
      int answer = qp_ask();
      if (answer == 0) qp_resume(tid);
      else if (answer == 1) qp_close(tid, pid);
      qp_phase = QP_OFF;
      guarded = 0;
    }
    while (sceKernelPollSema(qp_sema, 1) >= 0) ;                  /* one press is noticed more than once */
  }
  return 0;
}

static void qp_install(void) {
  if (file_exists(QP_PENDING)) {
    sceIoRemove(QP_PENDING); sceIoRemove(QP_FLAG);
    put("quitpanel.pending found: the shell did not survive the quit panel, switched off\n");
    return;
  }
  if (!file_exists(QP_FLAG) || file_exists(DISABLE_FILE) || UriLaunch_h < 0) return;
  SceUID mem = sceKernelAllocMemBlock("NoLiveAreaQuit", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (QP_FILE_SIZE + 0xFFF) & ~0xFFF, NULL);
  if (mem < 0 || sceKernelGetMemBlockBase(mem, (void **)&qp_file) < 0) { say("quit panel: no memory ", (unsigned)mem); return; }
  for (int i = 0; i < 256; i++) qp_lut[i] = qp_pixel(i);
  qp_sema = sceKernelCreateSema("NoLiveAreaQuit", 0, 0, 16, NULL);
  SceUID th = sceKernelCreateThread("NoLiveAreaQuit", qp_thread, 0x10000100, 0x4000, 0, 0, NULL);
  if (qp_sema < 0 || th < 0) { put("quit panel: no thread\n"); sceKernelFreeMemBlock(mem); return; }
  qp_guard(1);
  static const unsigned dn[3] = { 0xF51523CB, 0x7A410B64, 0x7A8CB78E };          /* _sceDisplaySetFrameBuf, sceDisplaySetFrameBuf, _sceDisplaySetFrameBufInternal */
  const void *df[3] = { qd0_p, qd1_p, qd2_p };
  /* sceCtrl Peek/ReadBufferPositive, ...Positive2, ...PositiveExt, ...PositiveExt2, Peek/ReadBufferNegative */
  static const unsigned cn[QP_NPAD] = { 0xA9C3CED6, 0x67E7AB83, 0x15F81E8C, 0xC4226A3E, 0xA59454D3, 0xE2D99296, 0x860BF292, 0xA7178860, 0x104ED1A7, 0x15F96FB0 };
  const void *cf[QP_NPAD] = { qc0_p, qc1_p, qc2_p, qc3_p, qc4_p, qc5_p, qc6_p, qc7_p, qc8_p, qc9_p };
  static const unsigned tn[QP_NTOUCH] = { 0xFF082DF0, 0x169A1D58, 0x3AD3D0A1, 0x39401BEA };       /* sceTouchPeek, Read, Peek2, Read2 */
  const void *tf[QP_NTOUCH] = { qt0_p, qt1_p, qt2_p, qt3_p };
  unsigned got = 0;                                               /* a function this shell does not import is no error: its hook just fails */
  for (int i = 0; i < 3; i++) if ((qd_h[i] = taiHookFunctionImport(&qd_ref[i], "SceShell", TAI_ANY_LIBRARY, dn[i], df[i])) >= 0) got |= 1u << i;
  if (got) {
    for (int i = 0; i < QP_NPAD; i++) if ((qc_h[i] = taiHookFunctionImport(&qc_ref[i], "SceShell", TAI_ANY_LIBRARY, cn[i], cf[i])) >= 0) got |= 1u << (4 + i);
    for (int i = 0; i < QP_NTOUCH; i++) if ((qt_h[i] = taiHookFunctionImport(&qt_ref[i], "SceShell", TAI_ANY_LIBRARY, tn[i], tf[i])) >= 0) got |= 1u << (16 + i);
  }
  say("quit panel: hooks (display 0-2, buttons 4-13, touch 16-19) ", got);
  if (!(got & 7)) { qp_guard(0); sceKernelDeleteThread(th); sceKernelFreeMemBlock(mem); return; }
  qp_on = 1;
  sceKernelStartThread(th, 0, NULL);
}
